#pragma once

// What the loop decides: the sensor the firmware believes, who is asking for an output, and the
// OutputGuard every request goes through.

#include <cstdint>
#include <cstdio>
#include <cstring>

#include "alerts.h"
#include "climate-controller.h"
#include "event-record.h"
#include "fake-sensor.h"
#include "fast-clock.h"
#include "mist-learner.h"
#include "output-guard.h"
#include "sensor.h"

constexpr uint32_t kGrowNameSize = 33;  // 32 bytes and the end

struct GrowInfo
{
    char name[kGrowNameSize] = {};
    uint32_t id = 0;         // 0: not yet recorded
    uint32_t startUnix = 0;  // 0 while unknown
    uint32_t startBoot = 0;
    uint32_t startUptimeS = 0;
    bool startApprox = false;  // the real start was earlier
    // For what the app shows; not saved.
    uint32_t day = 1;
    bool dayExact = false;  // false: this day or a later one
};

// What the status light shows, topmost first.
enum class Light : uint8_t
{
    Fault,
    Attention,
    AccessPoint,
    Misting,
    Fans,
    NoGrow,
    Good,
};

// Faults the climate controller knows nothing about.
namespace Condition
{
constexpr uint8_t kCrashLoop = 1;
constexpr uint8_t kSettingsDamaged = 2;
constexpr uint8_t kGrowDamaged = 4;
constexpr uint8_t kDamaged = kSettingsDamaged | kGrowDamaged;  // saved with the grow
constexpr uint8_t kWiringDamaged = 8;  // read from its own record at every start
constexpr uint8_t kAnyDamaged = kDamaged | kWiringDamaged;
}  // namespace Condition

enum class OutageState : uint8_t
{
    None,
    Unknown,  // the power was lost, and there is no clock yet to say for how long
    Known,
};

// The latest loss of power, for the alert and the console.
struct Outage
{
    OutageState state = OutageState::None;
    uint32_t seconds = 0;    // if Known
    bool undatable = false;  // Unknown, and nothing will ever say
};

// The latest change of a setting made by somebody else than the console, for the event log.
struct Author
{
    uint32_t seq = 0;  // goes up with each
    SettingSource source = SettingSource::Telegram;
    bool all = false;  // every change of this pass is theirs
    uint8_t setting = 0;
    int32_t value = 0;
    char who[kWhoSize] = {};

    // One setting's change, or with `everything` all of this pass.
    void note(SettingSource by, bool everything, uint8_t index, int32_t to, const char* name)
    {
        ++seq;
        source = by;
        all = everything;
        setting = index;
        value = to;
        std::memset(who, 0, sizeof(who));
        snprintf(who, sizeof(who), "%s", name);
    }
};

// Runs for a set time and then stops for good: latched, so a wrapping millis() can't revive it.
class Countdown
{
   public:
    void start(uint32_t nowMs, uint32_t durationMs)
    {
        mRunning = true;
        mStartMs = nowMs;
        mDurationMs = durationMs;
    }
    void stop() { mRunning = false; }
    void update(uint32_t nowMs)
    {
        if (mRunning && nowMs - mStartMs >= mDurationMs) mRunning = false;
    }
    bool running() const { return mRunning; }
    uint32_t leftMs(uint32_t nowMs) const
    {
        const uint32_t elapsed = nowMs - mStartMs;
        return mRunning && elapsed < mDurationMs ? mDurationMs - elapsed : 0;
    }

   private:
    bool mRunning = false;
    uint32_t mStartMs = 0;
    uint32_t mDurationMs = 0;
};

// The real sensor, unless a fake reading or failure is injected for a while.
class InjectedSensor : public SensorSource
{
   public:
    InjectedSensor(SensorSource& real, const TrustedRange& trusted) : mReal(real), mFake(trusted) {}

    void injectReading(uint32_t nowMs, uint32_t durationMs, int16_t temperatureTenths,
                       uint16_t humidityTenths)
    {
        mFake.set(temperatureTenths, humidityTenths);
        mFake.update(nowMs);
        mCountdown.start(nowMs, durationMs);
    }
    void injectFailure(uint32_t nowMs, uint32_t durationMs)
    {
        mFake.fail();
        mCountdown.start(nowMs, durationMs);
    }
    void clear() { mCountdown.stop(); }
    void trust(const TrustedRange& trusted) { mFake.trust(trusted); }
    // For the fast clock: what is injected stays, and update() no longer gets the real time, so the
    // real sensor gets it by updateReal().
    void pin(uint32_t nowMs)
    {
        mPinned = true;
        mCountdown.start(nowMs, UINT32_MAX);
    }
    void updateReal(uint32_t nowMs) { mReal.update(nowMs); }

    void update(uint32_t nowMs) override
    {
        if (!mPinned) mReal.update(nowMs);  // always, so its health stays current
        mCountdown.update(nowMs);
        mFake.update(nowMs);
    }
    const SensorReading& reading() const override
    {
        return injected() ? mFake.reading() : mReal.reading();
    }

    bool injected() const { return mCountdown.running(); }
    uint32_t leftMs(uint32_t nowMs) const { return mCountdown.leftMs(nowMs); }

   private:
    SensorSource& mReal;
    FakeSensor mFake;
    Countdown mCountdown;
    bool mPinned = false;
};

// A manual override, for a set time and then back to automatic.
class OverrideTimer
{
   public:
    void start(uint32_t nowMs, bool on, uint32_t durationMs)
    {
        mOn = on;
        mDurationMs = durationMs;
        mServed = false;
        mCountdown.start(nowMs, durationMs);
    }
    // For an "on" the output guard may hold back: its time counts from when it is first let
    // through.
    void served(uint32_t nowMs, bool through)
    {
        if (!mCountdown.running() || !mOn || mServed) return;
        mCountdown.start(nowMs, mDurationMs);
        mServed = through;
    }
    void stop() { mCountdown.stop(); }
    void update(uint32_t nowMs) { mCountdown.update(nowMs); }
    ManualOverride state(uint32_t nowMs) const
    {
        if (!mCountdown.running()) return {};
        return {mOn ? Override::On : Override::Off, mCountdown.leftMs(nowMs)};
    }

   private:
    Countdown mCountdown;
    uint32_t mDurationMs = 0;
    bool mOn = false;
    bool mServed = false;
};

constexpr const char* kNotWired = "the wiring is not set";

// The one place where requests meet. The climate controller's join the console's here.
inline OutputRequest joinRequests(const OutputRequest& automatic, const OutputRequest& console)
{
    return {automatic.fans || console.fans, automatic.mister || console.mister};
}

class Control
{
   public:
    Control(SensorSource& real, const TrustedRange& trusted)
        : sensor(real, trusted), trusted(trusted), sensorTopTenths(trusted.maxTenths)
    {
    }

    // Before the first update: whether there are pins to drive, and the sensor's range.
    void useWiring(bool set, const TrustedRange& range)
    {
        wired = set;
        trusted = range;
        sensorTopTenths = range.maxTenths;
        sensor.trust(range);
    }

    // The damage to report: a grow whose wiring is gone counts as wiring damaged.
    uint8_t damage() const
    {
        const bool lost = grow && !wired;
        return static_cast<uint8_t>((faults | (lost ? Condition::kWiringDamaged : 0)) &
                                    Condition::kAnyDamaged);
    }

    // Call every loop with millis(); what it returns is what the relays get.
    GuardResult update(uint32_t nowMs)
    {
        if (!fast.on()) return mRelays = step(nowMs, mGuard);
        // The logic runs on the fast clock against a guard of its own; the real one stays on real
        // time and is asked for nothing.
        sensor.updateReal(nowMs);
        fast.run(nowMs,
                 [this](uint32_t ms)
                 {
                     step(ms, mFastGuard);
                     fast.count(mOutputs.mister, mOutputs.fans, mDecision.freshLeftMs > 0);
                 });
        return mRelays = mGuard.update(nowMs, {false, false});
    }

    // There is no way back but a restart.
    void startFast(uint32_t nowMs, uint32_t factor)
    {
        sensor.pin(nowMs);
        fast.start(nowMs, factor);
    }
    // The time the logic runs on: what its countdowns are started with.
    uint32_t timeMs(uint32_t nowMs) const { return fast.on() ? fast.timeMs() : nowMs; }

    // As of the last update().
    const OutputRequest& requested() const { return mRequested; }
    const GuardResult& outputs() const { return mOutputs; }  // simulated on the fast clock
    const GuardResult& relays() const { return mRelays; }    // what the relays get

   private:
    GuardResult step(uint32_t nowMs, OutputGuard& guard)
    {
        sensor.update(nowMs);
        fans.update(nowMs);
        mister.update(nowMs);
        fansOverride.update(nowMs);
        misterOverride.update(nowMs);
        lightPreview.update(nowMs);

        const ClimateSettings limits = Climate::sanitized(settings, sensorTopTenths);
        ClimateInput in;
        in.fallbackIntervalMs = learner.intervalMs(limits.fallbackPulse * 1000U);
        in.nowMs = nowMs;
        in.reading = sensor.reading();
        in.readingAgeMs = nowMs - in.reading.timeMs;
        in.settings = settings;
        in.sensorTopTenths = sensorTopTenths;
        in.growActive = grow;
        if (finishing || !wired) in.growActive = false;
        if (fast.on()) in.growActive = true;  // for the logic only: `grow` stays as saved
        in.fans = fansOverride.state(nowMs);
        in.mister = misterOverride.state(nowMs);
        in.misterOn = mOutputs.mister;  // since the last update
        in.refilled = mRefilled;
        mRefilled = false;
        mDecision = mClimate.update(in);
        // Fake readings say nothing about the real tank, nor does what was counted on them.
        mTankFake =
            sensor.injected() || (mTankFake && (mDecision.streakPulses > 0 || tankSuspected()));
        guard.setMisterLimits(limits.misterMaxRun * 1000U, limits.misterRest * 1000U);

        mRequested =
            joinRequests({mDecision.fans, mDecision.mister}, {fans.running(), mister.running()});
        if (!wired && !fast.on()) mRequested = {false, false};
        mOutputs = guard.update(nowMs, mRequested);
        if (mDecision.mister) misterOverride.served(nowMs, mOutputs.mister);
        learn(nowMs, in, limits.settle * 1000U);
        updateAlerts(nowMs, limits);
        return mOutputs;
    }

   public:
    // The one way anyone changes a setting. Returns why not, or nullptr.
    const char* change(const SettingDef& def, int32_t value)
    {
        if (value < def.min || value > def.max) return "out of range, see settings <name>";
        if (value % def.step != 0) return "not a multiple of the step, see settings <name>";
        ClimateSettings changed = settings;
        changed.*def.field = value;
        const char* error = Climate::conflict(changed, sensorTopTenths);
        if (error != nullptr) return error;
        settings = changed;
        faults &= static_cast<uint8_t>(~Condition::kSettingsDamaged);  // somebody has said
        return nullptr;
    }

    // All of them to their defaults.
    void resetSettings()
    {
        settings = ClimateSettings();
        faults &= static_cast<uint8_t>(~Condition::kSettingsDamaged);
    }
    // An output forced by hand. Returns why not, or nullptr.
    const char* startOverride(OverrideTimer& timer, uint32_t nowMs, bool on, uint32_t seconds)
    {
        if (!wired) return kNotWired;
        const int32_t max = Climate::sanitized(settings, sensorTopTenths).overrideMax;
        if (seconds < 1 || seconds > static_cast<uint32_t>(max))
            return "seconds must be 1 to the override_max setting";
        timer.start(nowMs, on, seconds * 1000);
        return nullptr;
    }

    // Returns why not, or nullptr.
    const char* refilled()
    {
        if (!wired) return kNotWired;
        mRefilled = true;
        ++mRefills;
        return nullptr;
    }
    uint32_t refills() const { return mRefills; }
    const ClimateDecision& decision() const { return mDecision; }

    // Before the first update, once `settings` and `grow` are what was saved.
    void resume(bool tankSuspected)
    {
        if (grow) mClimate.resume(tankSuspected);
    }
    // For a new grow: what resume() said was about the last one.
    void forgetTank() { mClimate.forgetTank(); }
    bool tankSuspected() const { return grow && mClimate.tankSuspected(); }
    bool tankFake() const { return mTankFake; }

    InjectedSensor sensor;
    TrustedRange trusted;
    uint16_t sensorTopTenths;
    bool wired = true;  // false: no pin is driven and nothing is asked of the outputs
    // The console's requests.
    Countdown fans;
    Countdown mister;
    OverrideTimer fansOverride;
    OverrideTimer misterOverride;
    Countdown lightPreview;
    Light previewLight = Light::Good;
    ClimateSettings settings;
    bool grow = false;
    bool finishing = false;  // the grow is being finished: nothing runs on its own
    GrowInfo growInfo;       // of the grow that is on; kept by Persistence
    uint8_t faults = 0;      // bits of Condition
    Outage outage;
    uint32_t recentCrashes = 0;  // within the last hour
    Alerts alerts;
    Author author;
    FastClock fast;
    MistLearner learner;  // saved and cleared by Persistence

   private:
    // Only time in which the controller alone ran the box, by a sensor it could believe.
    void learn(uint32_t nowMs, const ClimateInput& in, uint32_t settleMs)
    {
        // Fans forced on dry the box, forced off they keep it wet: both change what it mists.
        const bool manual = in.mister.mode != Override::Auto || mister.running() ||
                            in.fans.mode != Override::Auto || fans.running();
        // What these did to the box lasts a while.
        if (manual || sensor.injected() || mDecision.sensor == SensorPhase::Gone)
            mUnsettled.start(nowMs, settleMs);
        mUnsettled.update(nowMs);
        // The alert holds on while sensor noise makes the suspicion flap.
        const bool tank = mDecision.tankSuspected ||
                          (alerts.active(Fault::TankEmpty) && !alerts.fake(Fault::TankEmpty));
        const bool counts = in.growActive && mDecision.sensor == SensorPhase::Ok && !tank &&
                            !mUnsettled.running() &&
                            mDecision.misterReason != MisterReason::FallbackPulse;
        learner.update(nowMs, counts, mOutputs.mister);
    }

    void updateAlerts(uint32_t nowMs, const ClimateSettings& limits)
    {
        AlertInput in;
        in.nowMs = nowMs;
        in.sensor = mDecision.sensor;
        in.temperatureTenths = mDecision.temperatureTenths;
        in.humidityTenths = mDecision.humidityTenths;
        in.tankSuspected = mDecision.tankSuspected;
        in.refills = mRefills;
        in.grow = grow;
        in.crashLoop = (faults & Condition::kCrashLoop) != 0;
        in.damaged = damage() != 0;
        in.dataDamaged = (faults & Condition::kDamaged) != 0;
        in.wired = wired;
        in.wiringDamaged = (faults & Condition::kWiringDamaged) != 0;
        in.injected = sensor.injected();
        in.tankFake = mTankFake;
        in.outageKnown = outage.state == OutageState::Known;
        in.outageUndatable = outage.state == OutageState::Unknown && outage.undatable;
        in.outageS = outage.seconds;
        alerts.update(in, limits);
    }

    ClimateController mClimate;
    Countdown mUnsettled;
    ClimateDecision mDecision;
    bool mRefilled = false;
    uint32_t mRefills = 0;
    bool mTankFake = false;
    OutputGuard mGuard;  // private: only the two mister settings reach it, inside its own bounds
    OutputGuard mFastGuard;
    GuardResult mRelays = {false, false, GuardReason::None, GuardReason::None};
    OutputRequest mRequested = {false, false};
    GuardResult mOutputs = {false, false, GuardReason::None, GuardReason::None};
};
