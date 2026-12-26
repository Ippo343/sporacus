#pragma once

// The real Control (climate controller and OutputGuard) against the box model on a virtual clock,
// the scenarios, and what happened on the relay outputs.

#include <cstdint>
#include <memory>

#include "box-model.h"
#include "control.h"
#include "mem-store.h"
#include "persistence.h"
#include "sim-sensor.h"

namespace Sim
{
constexpr uint32_t kStepMs = 500;
constexpr uint64_t kMinute = 60000;
constexpr uint64_t kHour = 60 * kMinute;
constexpr uint64_t kDay = 24 * kHour;
constexpr uint64_t kNone = UINT64_MAX;

constexpr uint32_t kUnix = 1800000000;  // at the start of a simulation, for those with a clock
constexpr uint64_t kSaveMs = 5000;      // between the quiet moments in which flash is written

// What survives a power cut.
struct Saved
{
    MemStore store;
};

// Everything a power cut loses.
struct Board
{
    SimDht11 sensor;
    Control control;
    Persistence persistence;
    Board(SensorElement& element, Store& store)
        : sensor(element), control(sensor, Dht11Decoder::kTrustedRange), persistence(store)
    {
        persistence.restore(control);
    }
};

// Measured on the relay outputs; averages and shares count only while a grow is on.
struct Stats
{
    uint64_t growMs = 0;
    uint64_t humidMs85 = 0;  // true humidity at or above
    uint64_t humidMs90 = 0;
    double humiditySum = 0;  // one per step
    double minHumidity = 100;
    double minTemperature = 100;
    double maxTemperature = -100;
    uint64_t mistMs = 0;
    uint64_t dryMistMs = 0;  // with an empty tank
    uint64_t fanMs = 0;
    uint32_t freshRuns = 0;     // fans unbroken for a whole run
    uint64_t longestGapMs = 0;  // without one, during a grow
    uint64_t suspectedMs = 0;   // "tank probably empty"
    uint64_t goneMs = 0;        // sensor failed
    uint64_t holdingMs = 0;     // sensor briefly unreadable

    // The safety properties.
    uint64_t longestRunMs = 0;
    uint64_t shortestRestMs = kNone;  // boot counts as a switch-off
    uint64_t blindMistMs = 0;         // automatic runs begun while the sensor is failed
    uint64_t longestBlindRunMs = 0;
    uint64_t closestBlindStartsMs = kNone;
    uint64_t mistInFreshMs = 0;  // mister on during a fresh-air run of the controller's

    // With every message delivered as soon as it is owed.
    uint32_t alertStarts[kFaultCount] = {};
    uint32_t messages[kFaultCount][5] = {};  // by AlertMessage::Kind

    double averageHumidity() const { return growMs ? humiditySum * kStepMs / growMs : 0; }
    double share(uint64_t ms) const { return growMs ? 100.0 * ms / growMs : 0; }
    double perDaySeconds(uint64_t ms) const { return growMs ? ms / 1000.0 * kDay / growMs : 0; }
};

class Simulation
{
   public:
    explicit Simulation(uint32_t seed = 1, uint32_t startMs = 0) : element(seed), mStartMs(startMs)
    {
        box.refill();
        boot();
        board->control.grow = true;  // somebody starts a grow
    }

    BoxModel box;
    SensorElement element;
    Saved saved;
    std::unique_ptr<Board> board;
    Stats stats;
    uint64_t timeMs = 0;        // since the simulation began
    uint64_t clockAfterMs = 0;  // from a start until the clock is known; kNone: never

    uint32_t clockMs() const { return static_cast<uint32_t>(mStartMs + timeMs - mBootMs); }
    uint32_t unixS() const
    {
        return clockAfterMs != kNone && timeMs - mBootMs >= clockAfterMs
                   ? kUnix + static_cast<uint32_t>(timeMs / 1000)
                   : 0;
    }

    // The power goes now, for `offMs`, and the board starts again from what was saved.
    void powerCut(uint64_t offMs)
    {
        board.reset();
        for (uint64_t off = 0; off < offMs; off += kStepMs) world(false, false);
        saved.store.powerOn();
        mBootMs = timeMs;
        boot();
    }

    void boot()
    {
        board = std::make_unique<Board>(element, saved.store);
        mMister = mFans = false;
        mMisterSinceMs = mFansSinceMs = mFreshMs = timeMs;
        mBlindStartMs = kNone;
    }

    void step()
    {
        Control& control = board->control;
        const GuardResult out = control.update(clockMs());
        board->persistence.update(
            control, {static_cast<uint32_t>((timeMs - mBootMs) / 1000), unixS(), 0, 0});
        if (timeMs % kSaveMs == 0) board->persistence.save(control);
        record(out);
        deliver();
        world(out.fans, out.mister);
    }

   private:
    void world(bool fans, bool mister)
    {
        const double seconds = kStepMs / 1000.0;
        box.step(seconds, fans, mister);
        element.step(seconds, box.air);
        timeMs += kStepMs;
    }

    void deliver()
    {
        Alerts& alerts = board->control.alerts;
        for (uint32_t i = 0; i < kFaultCount; ++i)
        {
            const bool active = alerts.active(static_cast<Fault>(i));
            if (active && !mAlerting[i]) ++stats.alertStarts[i];
            mAlerting[i] = active;
        }
        AlertMessage m;
        while (alerts.next(m))
        {
            ++stats.messages[static_cast<uint8_t>(m.fault)][static_cast<uint8_t>(m.kind)];
            alerts.sent(m);
        }
    }

    // As the controller reads it.
    int32_t freshRunSeconds() const
    {
        return Climate::sanitized(board->control.settings, board->control.sensorTopTenths).freshRun;
    }

    void record(const GuardResult& out)
    {
        const ClimateDecision& d = board->control.decision();
        const bool gone = d.sensor == SensorPhase::Gone;
        if (out.mister != mMister)
        {
            const uint64_t lasted = timeMs - mMisterSinceMs;
            if (out.mister)
            {
                if (lasted < stats.shortestRestMs) stats.shortestRestMs = lasted;
                // Forced misting is not blind: someone is looking.
                mBlind = gone && d.misterReason != MisterReason::Override &&
                         !board->control.mister.running();
                if (mBlind)
                {
                    if (mBlindStartMs != kNone &&
                        timeMs - mBlindStartMs < stats.closestBlindStartsMs)
                        stats.closestBlindStartsMs = timeMs - mBlindStartMs;
                    mBlindStartMs = timeMs;
                }
            }
            mMister = out.mister;
            mMisterSinceMs = timeMs;
        }
        if (mMister)
        {
            const uint64_t run = timeMs + kStepMs - mMisterSinceMs;
            if (run > stats.longestRunMs) stats.longestRunMs = run;
            stats.mistMs += kStepMs;
            if (box.tankLeftSeconds <= 0) stats.dryMistMs += kStepMs;
            if (d.freshLeftMs > 0) stats.mistInFreshMs += kStepMs;
            if (mBlind)
            {
                stats.blindMistMs += kStepMs;
                if (run > stats.longestBlindRunMs) stats.longestBlindRunMs = run;
            }
        }

        if (out.fans != mFans)
        {
            mFans = out.fans;
            mFansSinceMs = timeMs;
            mRunCounted = false;
        }
        if (mFans)
        {
            stats.fanMs += kStepMs;
            if (timeMs + kStepMs - mFansSinceMs >= static_cast<uint64_t>(freshRunSeconds()) * 1000)
            {
                if (!mRunCounted) ++stats.freshRuns;
                mRunCounted = true;
                mFreshMs = timeMs;
            }
        }

        if (gone) stats.goneMs += kStepMs;
        if (d.sensor == SensorPhase::Holding) stats.holdingMs += kStepMs;
        if (d.tankSuspected) stats.suspectedMs += kStepMs;
        if (!board->control.grow)
        {
            mFreshMs = timeMs;
            return;
        }
        if (timeMs - mFreshMs > stats.longestGapMs) stats.longestGapMs = timeMs - mFreshMs;
        stats.growMs += kStepMs;
        const AirState& air = box.air;
        stats.humiditySum += air.humidity;
        if (air.humidity >= 85) stats.humidMs85 += kStepMs;
        if (air.humidity >= 90) stats.humidMs90 += kStepMs;
        // After the first hour, so that the start from room conditions does not count.
        if (timeMs >= kHour && air.humidity < stats.minHumidity) stats.minHumidity = air.humidity;
        if (air.temperature < stats.minTemperature) stats.minTemperature = air.temperature;
        if (air.temperature > stats.maxTemperature) stats.maxTemperature = air.temperature;
    }

    const uint32_t mStartMs;
    uint64_t mBootMs = 0;
    bool mAlerting[kFaultCount] = {};
    bool mMister = false;
    bool mFans = false;
    bool mBlind = false;
    bool mRunCounted = false;
    uint64_t mMisterSinceMs = 0;
    uint64_t mFansSinceMs = 0;
    uint64_t mBlindStartMs = kNone;
    uint64_t mFreshMs = 0;
};

struct Scenario
{
    const char* name;
    const char* about;
    uint32_t days;            // for the tool
    uint32_t startMs;         // millis() at the start
    void (*at)(Simulation&);  // called before every step; sets the world by sim.timeMs
};

inline void setRoom(Simulation& sim, double humidity, double temperature)
{
    sim.box.room = {humidity, temperature};
    if (sim.timeMs == 0) sim.box.air = sim.element.felt = sim.box.room;
}

inline constexpr Scenario kScenarios[] = {
    {"normal", "room at 55 % and 21 C", 7, 0, [](Simulation& sim) { setRoom(sim, 55, 21); }},
    {"dry", "very dry room, 30 %", 7, 0, [](Simulation& sim) { setRoom(sim, 30, 21); }},
    {"hot", "37 C in the room from hour 12 to 20 of each day", 3, 0,
     [](Simulation& sim)
     {
         const uint64_t hour = sim.timeMs % kDay / kHour;
         setRoom(sim, 45, hour >= 12 && hour < 20 ? 37 : 22);
     }},
    {"tank", "the tank holds 30 min of misting and is refilled after 36 h", 3, 0,
     [](Simulation& sim)
     {
         setRoom(sim, 55, 21);
         if (sim.timeMs == 0) sim.box.tankLeftSeconds = 1800;
         if (sim.timeMs == 36 * kHour) sim.box.refill();  // no "I refilled it" button
     }},
    {"sensor-dies", "the sensor is dead from day 2 to day 4", 5, 0,
     [](Simulation& sim)
     {
         setRoom(sim, 55, 21);
         sim.element.dead = sim.timeMs >= kDay && sim.timeMs < 3 * kDay;
     }},
    {"dropouts", "1 read in 10 fails, and 40 s of silence every 5 min", 3, 0,
     [](Simulation& sim)
     {
         setRoom(sim, 55, 21);
         sim.element.dropoutChance = 0.1;
         sim.element.dead = sim.timeMs % (5 * kMinute) >= 5 * kMinute - 40000;
     }},
    {"wrap", "millis() wraps after 2 h", 1, UINT32_MAX - 2 * 3600000 + 1,
     [](Simulation& sim) { setRoom(sim, 55, 21); }},
    {"no-grow", "no grow for a day, then one is started", 2, 0,
     [](Simulation& sim)
     {
         setRoom(sim, 55, 21);
         sim.board->control.grow = sim.timeMs >= kDay;
     }},
    {"hover", "a weak mister, so that the box stays just under the target", 2, 0,
     [](Simulation& sim)
     {
         setRoom(sim, 60, 21);
         sim.box.constants.mistRhPerSecond = 0.22;
         if (sim.timeMs == 0) sim.box.air.humidity = sim.element.felt.humidity = 88;
     }},
    {"settings", "settings changed at 12 h, 24 h and 36 h, the last to nonsense", 2, 0,
     [](Simulation& sim)
     {
         setRoom(sim, 55, 21);
         ClimateSettings& s = sim.board->control.settings;
         if (sim.timeMs == 12 * kHour)
         {
             s.target = 850;
             s.dryBelow = 800;
             s.veryDryBelow = 700;
             s.freshRun = 120;
             s.freshInterval = 900;
         }
         if (sim.timeMs == 24 * kHour) s = ClimateSettings();
         if (sim.timeMs == 36 * kHour)
         {
             s.topUpPulse = s.dryPulse = s.emergencyPulse = 100000;
             s.settle = 0;
             s.fallbackInterval = 1;
             s.freshMaxGap = 0;
             s.target = -5;
         }
     }},
    {"manual", "the mister forced on by hand for an hour, then asked for from the console", 1, 0,
     [](Simulation& sim)
     {
         setRoom(sim, 55, 21);
         Control& control = sim.board->control;
         if (sim.timeMs == 6 * kHour) control.misterOverride.start(sim.clockMs(), true, 3600000);
         if (sim.timeMs == 12 * kHour) control.mister.start(sim.clockMs(), 120000);
     }},
};

// Runs a scenario until `untilMs`; may be called again to go further.
inline void run(Simulation& sim, const Scenario& scenario, uint64_t untilMs)
{
    while (sim.timeMs < untilMs)
    {
        scenario.at(sim);
        sim.step();
    }
}
}  // namespace Sim
