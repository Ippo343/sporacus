#pragma once

// PLAN.md "Explaining itself": the controller's decision and the live settings in plain words.
// Pure and without heap. Switches over the enums have no default, so that a new value without a
// text fails the build.

#include <cinttypes>
#include <cstdarg>
#include <cstdint>
#include <cstdio>

#include "climate-controller.h"
#include "output-guard.h"

namespace Explain
{
constexpr uint32_t kSaySize = 64;
constexpr uint32_t kWhySize = 448;
constexpr uint32_t kNextSize = 160;
constexpr uint32_t kLineSize = 64;
constexpr uint32_t kRuleSize = 224;

constexpr int32_t kNoClock = -1;  // the time of day is not known

// Text in the caller's buffer. What does not fit is cut off, never in the middle of a character.
class Text
{
   public:
    Text(char* buffer, uint32_t size) : mBuffer(buffer), mSize(size) { clear(); }
    template <uint32_t N>
    explicit Text(char (&buffer)[N]) : Text(buffer, N)
    {
    }

    __attribute__((format(printf, 2, 3))) void add(const char* format, ...)
    {
        if (mSize == 0) mTruncated = true;
        if (mTruncated) return;
        va_list args;
        va_start(args, format);
        const int32_t written =
            vsnprintf(mBuffer + mLength, mSize - mLength, format, args);  // NOLINT
        va_end(args);
        if (written >= 0 && static_cast<uint32_t>(written) < mSize - mLength)
        {
            mLength += static_cast<uint32_t>(written);
            return;
        }
        mTruncated = true;
        mLength = mSize - 1;
        // Back off to the start of the character that was split.
        uint32_t start = mLength;
        while (start > 0 && (static_cast<uint8_t>(mBuffer[start - 1]) & 0xC0) == 0x80) --start;
        if (start > 0 && static_cast<uint8_t>(mBuffer[start - 1]) >= 0xC0)
        {
            const uint8_t lead = static_cast<uint8_t>(mBuffer[start - 1]);
            const uint32_t need = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : 2;
            if (mLength - (start - 1) < need) mLength = start - 1;
        }
        mBuffer[mLength] = '\0';
    }
    // A sentence after the ones already there.
    void space()
    {
        if (mLength > 0 && mBuffer[mLength - 1] != ' ') add(" ");
    }
    void clear()
    {
        mLength = 0;
        mTruncated = false;
        if (mSize > 0) mBuffer[0] = '\0';
    }
    bool empty() const { return mLength == 0; }
    uint32_t length() const { return mLength; }
    bool truncated() const { return mTruncated; }
    const char* str() const { return mSize > 0 ? mBuffer : ""; }

   private:
    char* const mBuffer;
    const uint32_t mSize;
    uint32_t mLength = 0;
    bool mTruncated = false;
};

struct Facts
{
    ClimateDecision decision;
    ClimateSettings settings;
    TrustedRange sensor = {0, 1000};
    GuardResult outputs = {false, false, GuardReason::None, GuardReason::None};  // the relays
    OutputRequest console = {false, false};  // switched on from the console
    int32_t clockS = kNoClock;               // local time of day, in seconds
    uint32_t learnedS = 0;                   // the usable time the learned misting is from
    bool tooCold = false;                    // the alerts'
    bool tooHot = false;
    bool fast = false;  // God mode's fast clock
};

struct Status
{
    Text say;  // headline
    Text why;
    Text next;  // what happens next, and when
    Text fans;
    Text mister;
};

struct StatusBuffers
{
    char say[kSaySize];
    char why[kWhySize];
    char next[kNextSize];
    char fans[kLineSize];
    char mister[kLineSize];

    Status status() { return {Text(say), Text(why), Text(next), Text(fans), Text(mister)}; }
};

namespace detail
{
// "1 hour 5 min", "90 sec" as "1 min 30 sec".
inline void duration(Text& out, uint32_t seconds)
{
    const uint32_t hours = seconds / 3600;
    const uint32_t minutes = seconds % 3600 / 60;
    const uint32_t rest = seconds % 60;
    const char* gap = "";
    if (hours > 0)
    {
        out.add("%" PRIu32 " hour%s", hours, hours == 1 ? "" : "s");
        gap = " ";
    }
    if (minutes > 0)
    {
        out.add("%s%" PRIu32 " min", gap, minutes);
        gap = " ";
    }
    if (rest > 0 || seconds == 0) out.add("%s%" PRIu32 " sec", gap, rest);
}

inline uint32_t ceilSeconds(uint32_t ms) { return ms / 1000 + (ms % 1000 != 0); }

// Mist pulses are always given in seconds: "60 sec".
inline void seconds(Text& out, uint32_t value) { out.add("%" PRIu32 " sec", value); }

// "10 sec every 16 min, as much as it misted in its last day with a sensor": the blind pulses, and
// why so.
inline void blindPlan(Text& out, const Facts& f, const ClimateSettings& s)
{
    const ClimateDecision& d = f.decision;
    const uint32_t every = d.fallbackEveryMs != 0 ? d.fallbackEveryMs / 1000
                                                  : static_cast<uint32_t>(s.fallbackInterval);
    seconds(out, s.fallbackPulse);
    out.add(" every ");
    duration(out, every < 60 ? every : (every + 30) / 60 * 60);
    const char* lead = ", as much as it misted";
    switch (d.fallbackSource)
    {
        case FallbackSource::Timer:
            out.add(", on a fixed timer");
            return;
        case FallbackSource::Most:
            lead = ", the most it allows itself, though it misted more";
            break;
        case FallbackSource::Least:
            lead = ", the least it allows itself, though it misted less";
            break;
        case FallbackSource::Learned:
            break;
    }
    // 24 hourly buckets, the current one partly filled.
    const uint32_t hours = f.learnedS / 3600;
    if (hours >= 23)
        out.add("%s in its last day with a sensor", lead);
    else
        out.add("%s in its last %" PRIu32 " hours with a sensor", lead, hours);
}

// A countdown: whole seconds under a minute, else minutes, never less than what is left.
inline void left(Text& out, uint32_t ms)
{
    const uint32_t seconds = ceilSeconds(ms);
    duration(out, seconds < 60 ? seconds : (seconds + 59) / 60 * 60);
}

inline void clockTime(Text& out, int32_t secondsOfDay)
{
    const int32_t minutes = (secondsOfDay % 86400 + 86400) % 86400 / 60;
    out.add("%02" PRId32 ":%02" PRId32, minutes / 60, minutes % 60);
}

// "at 14:25" or "in 3 min".
inline void when(Text& out, const Facts& f, uint32_t ms)
{
    if (ms == 0)
    {
        out.add("now");
        return;
    }
    if (f.clockS == kNoClock)
    {
        out.add("in ");
        left(out, ms);
        return;
    }
    out.add("at ");
    clockTime(out, static_cast<int32_t>((f.clockS + ceilSeconds(ms) % 86400 + 59) / 60 * 60));
}

// "at 14:22" or "1 min ago".
inline void ago(Text& out, const Facts& f, uint32_t ms)
{
    const uint32_t seconds = ms / 1000;
    if (seconds >= 86400)
        out.add("over a day ago");
    else if (f.clockS != kNoClock && seconds < 43200)
    {
        out.add("at ");
        clockTime(out, f.clockS - static_cast<int32_t>(seconds));
    }
    else if (seconds < 5)
        out.add("just now");
    else
    {
        duration(out, seconds < 60 ? seconds : seconds / 60 * 60);
        out.add(" ago");
    }
}

// "87" or "87.5".
inline void tenths(Text& out, int32_t value)
{
    const int32_t size = value < 0 ? -value : value;
    out.add("%s%" PRId32, value < 0 ? "-" : "", size / 10);
    if (size % 10 != 0) out.add(".%" PRId32, size % 10);
}

inline void percent(Text& out, int32_t value)
{
    tenths(out, value);
    out.add("%%");
}

inline void celsius(Text& out, int32_t value)
{
    tenths(out, value);
    out.add(
        " \xC2\xB0"
        "C");
}

inline bool sensorOk(const Facts& f) { return f.decision.sensor == SensorPhase::Ok; }

// What the sensor says, or why it says nothing.
inline void humidity(Text& why, const Facts& f)
{
    const ClimateDecision& d = f.decision;
    switch (d.sensor)
    {
        case SensorPhase::Waiting:
            return;
        case SensorPhase::Holding:
            why.space();
            why.add("The sensor has not answered for a moment.");
            return;
        case SensorPhase::Gone:
            why.space();
            why.add("The sensor has failed.");
            return;
        case SensorPhase::Ok:
            break;
    }
    why.space();
    why.add("Humidity is ");
    if (d.humidityTenths > f.sensor.maxTenths)
    {
        why.add("above ");
        percent(why, f.sensor.maxTenths);
        why.add(", more than the sensor can measure precisely.");
        return;
    }
    if (d.humidityTenths < f.sensor.minTenths)
    {
        why.add("under ");
        percent(why, f.sensor.minTenths);
        why.add(", far below the ");
    }
    else
    {
        percent(why, d.humidityTenths / 10 * 10);
        switch (d.band)
        {
            case Band::Unknown:
                why.add(", near the ");
                break;
            case Band::Fine:
                why.add(d.humidityTenths / 10 * 10 > d.targetTenths ? ", above the " : ", at the ");
                break;
            case Band::TopUp:
                why.add(", just under the ");
                break;
            case Band::Dry:
                why.add(", below the ");
                break;
            case Band::Emergency:
                why.add(", far below the ");
                break;
        }
    }
    percent(why, d.targetTenths);
    why.add(" target.");
}

inline void lastMist(Text& why, const Facts& f)
{
    const ClimateDecision& d = f.decision;
    if (d.lastPulseAgoMs == Climate::kNever || d.lastPulseMs == Climate::kNever ||
        d.lastPulseAgoMs >= 3600000)
        return;
    why.space();
    why.add("It misted for ");
    seconds(why, ceilSeconds(d.lastPulseMs));
    why.add(", ");
    ago(why, f, d.lastPulseAgoMs);
    why.add(".");
}

// Fresh air held by a pulse or a wait in a box this dry stays held afterwards, for the humidity.
inline FreshHold hold(const Facts& f)
{
    const ClimateDecision& d = f.decision;
    if ((d.freshHold == FreshHold::Pulse || d.freshHold == FreshHold::Settling) && !d.freshForced &&
        sensorOk(f) && (d.band == Band::Dry || d.band == Band::Emergency))
        return FreshHold::Humidity;
    return d.freshHold;
}

inline void freshHeld(Text& why, const Facts& f, const ClimateSettings& s)
{
    switch (hold(f))
    {
        case FreshHold::None:
        case FreshHold::Override:  // the manual text says it
        case FreshHold::Cooling:   // the fans are running
            return;
        case FreshHold::Humidity:
            why.space();
            why.add("Fresh air is due, but it would dry the box, so it waits until humidity is ");
            percent(why, s.target - s.dryOffset);
            why.add(".");
            return;
        case FreshHold::Pulse:
            why.space();
            why.add("Fresh air is due and follows this mist.");
            return;
        case FreshHold::Settling:
            why.space();
            why.add("Fresh air is due and follows once the air has settled.");
            return;
        case FreshHold::AwaitingReading:
            why.space();
            why.add("Fresh air is due after the next reading.");
            return;
        case FreshHold::Dropout:
            why.space();
            why.add("Fresh air is due once the sensor answers.");
            return;
    }
}

// The latest a run can be put off for the humidity.
inline void forcedBy(Text& next, const Facts& f)
{
    const ClimateDecision& d = f.decision;
    if (hold(f) != FreshHold::Humidity || d.forcedFreshInMs == Climate::kNever) return;
    next.space();
    if (d.forcedFreshInMs == 0)
        next.add("Fresh air comes as soon as it can.");
    else
    {
        next.add("Fresh air ");
        when(next, f, d.forcedFreshInMs);
        next.add(" at the latest.");
    }
}

inline void testTime(Text& next, const Facts& f, uint32_t ms)
{
    next.add("It tries one mist ");
    if (ms == Climate::kNever || ms == 0)
        next.add("as soon as it can.");
    else
    {
        when(next, f, ms);
        next.add(".");
    }
}

inline void nextCheck(Text& next, const Facts& f)
{
    const ClimateDecision& d = f.decision;
    const uint32_t ms = d.nextCheckInMs;
    if (d.sensor == SensorPhase::Gone && d.fallbackPulseInMs != Climate::kNever)
    {
        next.add("Next mist ");
        when(next, f, d.fallbackPulseInMs);
        next.add(".");
    }
    else if (ms == Climate::kNever)
        next.add("It decides again once the sensor answers.");
    else if (d.tankSuspected)
        testTime(next, f, d.testPulseInMs);
    else if (ms == 0)
        next.add("It decides as soon as the next reading arrives.");
    else
    {
        next.add("Next check ");
        when(next, f, ms);
        next.add(".");
    }
}

inline void tankNote(Text& why, const Facts& f)
{
    if (!f.decision.tankSuspected) return;
    why.space();
    why.add("The water tank looks empty, so misting is paused.");
}
// What an output is doing that the controller did not decide.
enum class Manual : uint8_t
{
    No,
    On,
    Off,
};

struct Outputs
{
    Manual fans;
    Manual mister;
};

inline Outputs manual(const Facts& f)
{
    const ClimateDecision& d = f.decision;
    Outputs m{Manual::No, Manual::No};
    if (d.fanReason == FanReason::Override) m.fans = d.fans ? Manual::On : Manual::Off;
    if (d.misterReason == MisterReason::Override) m.mister = d.mister ? Manual::On : Manual::Off;
    // A console request counts whether or not the guard lets it through yet.
    if (f.console.fans && !d.fans) m.fans = Manual::On;
    if (f.console.mister && !d.mister) m.mister = Manual::On;
    return m;
}

inline const char* restReason(GuardReason reason)
{
    switch (reason)
    {
        case GuardReason::BootRest:
            return "the box has only just started";
        case GuardReason::Rest:
            return "it has only just stopped";
        case GuardReason::MaxRun:
            return "it has run as long as it may in one go";
        case GuardReason::MinSwitch:
        case GuardReason::None:
            break;
    }
    return "it has to rest";
}

inline void manualStatus(const Facts& f, const Outputs& m, Status& out)
{
    const ClimateDecision& d = f.decision;
    out.say.add("You switched ");
    if (m.mister != Manual::No) out.say.add("the mister %s", m.mister == Manual::On ? "on" : "off");
    if (m.mister != Manual::No && m.fans != Manual::No) out.say.add(" and ");
    if (m.fans != Manual::No) out.say.add("the fans %s", m.fans == Manual::On ? "on" : "off");

    Text& why = out.why;
    if (m.mister == Manual::On && !f.outputs.mister)
    {
        why.add("The mister is resting first, because %s.", restReason(f.outputs.misterReason));
    }
    else if (m.mister == Manual::On)
    {
        why.add("The mister runs ");
        const ClimateSettings s = Climate::sanitized(f.settings, f.sensor.maxTenths);
        seconds(why, s.misterMaxRun);
        why.add(" at a time at most, then rests ");
        duration(why, s.misterRest);
        why.add(".");
    }
    else if (m.mister == Manual::Off)
        why.add("No automatic misting during this time.");
    if (m.fans == Manual::On)
    {
        why.space();
        why.add("Humidity will drop while the fans run.");
    }
    else if (m.fans == Manual::Off)
    {
        why.space();
        why.add("No automatic fresh air or cooling during this time.");
    }
    if (m.mister == Manual::No && f.outputs.mister)
    {
        why.space();
        why.add("Meanwhile it mists as usual.");
    }
    if (m.fans == Manual::No && f.outputs.fans)
    {
        why.space();
        why.add("Meanwhile the fans run as usual.");
    }
    humidity(why, f);
    if (d.tankSuspected)
    {
        why.space();
        why.add("The water tank looks empty.");
    }

    const uint32_t fansLeft = d.fansOverrideLeftMs;
    const uint32_t misterLeft = d.misterOverrideLeftMs;
    const bool fansTimed = fansLeft != Climate::kNever && (m.fans == Manual::On) == d.fans;
    const bool misterTimed = misterLeft != Climate::kNever && (m.mister == Manual::On) == d.mister;
    if (misterTimed)
    {
        out.next.add("The mister goes back to automatic ");
        when(out.next, f, misterLeft);
        out.next.add(".");
    }
    if (fansTimed)
    {
        out.next.space();
        out.next.add("The fans go back to automatic ");
        when(out.next, f, fansLeft);
        out.next.add(".");
    }
    if (!misterTimed && !fansTimed) out.next.add("It stops by itself when the chosen time is up.");
}

inline void pulseStatus(const Facts& f, const ClimateSettings& s, Status& out)
{
    const ClimateDecision& d = f.decision;
    const bool running = f.outputs.mister;
    const bool cooling = d.fanReason == FanReason::Cooling;
    // A fallback pulse that outlasts the failure is described as any other.
    const bool blind =
        d.misterReason == MisterReason::FallbackPulse && d.sensor == SensorPhase::Gone;
    if (!running)
        out.say.add("Waiting for the mister to rest");
    else if (d.misterReason == MisterReason::TestPulse)
        out.say.add("Testing the water tank");
    else if (blind)
        out.say.add("Misting without the sensor");
    else
    {
        switch (d.band)
        {
            case Band::TopUp:
                out.say.add("Topping up the humidity");
                break;
            case Band::Dry:
                out.say.add("Dry, misting");
                break;
            case Band::Emergency:
                out.say.add("Very dry, misting hard");
                break;
            case Band::Fine:
            case Band::Unknown:
                out.say.add("Misting");
                break;
        }
    }
    if (cooling && running) out.say.add(" and cooling");

    Text& why = out.why;
    if (!blind) humidity(why, f);
    if (d.misterReason == MisterReason::TestPulse)
    {
        why.space();
        why.add("The water tank seemed empty, so it tries one ");
        seconds(why, ceilSeconds(d.pulseLengthMs));
        why.add(" mist and watches whether humidity rises.");
    }
    else if (blind)
    {
        why.space();
        why.add("The sensor has failed, so it mists without measuring: ");
        blindPlan(why, f, s);
        why.add(".");
        if (d.tankSuspected) why.add(" The water tank also looked empty.");
    }
    else if (running)
    {
        why.space();
        why.add("This mist lasts ");
        seconds(why, ceilSeconds(d.pulseLengthMs));
        why.add(", with ");
        left(why, d.pulseLeftMs);
        why.add(" to go.");
    }
    if (!running)
    {
        why.space();
        why.add("It is about to mist for ");
        seconds(why, ceilSeconds(d.pulseLengthMs));
        why.add(", but the mister rests first, because %s.", restReason(f.outputs.misterReason));
    }
    if (cooling)
    {
        why.space();
        why.add("The fans are cooling the box at the same time.");
    }
    if (d.misterReason == MisterReason::FallbackPulse && !blind && d.tankSuspected)
    {
        why.space();
        why.add("The water tank also looked empty.");
    }
    freshHeld(why, f, s);

    if (!running)
    {
        out.next.add("It starts once the mister has rested, within ");
        duration(out.next, s.misterRest);
        out.next.add(".");
    }
    else if (blind)
        out.next.add("Then it waits for the next timed mist.");
    else
        nextCheck(out.next, f);
    forcedBy(out.next, f);
}

inline void coolingStatus(const Facts& f, const ClimateSettings& s, Status& out)
{
    const ClimateDecision& d = f.decision;
    out.say.add("Cooling the box");
    Text& why = out.why;
    if (sensorOk(f))
    {
        why.add("It is ");
        celsius(why, d.temperatureTenths);
        why.add(" inside, so the fans cool the box until it is down to ");
    }
    else
        why.add("It was too warm when the sensor last answered, so the fans cool until it is ");
    celsius(why, s.coolingTemp - s.coolingHysteresis);
    why.add(". This dries the box, so it is a last resort.");
    humidity(why, f);
    lastMist(why, f);
    tankNote(why, f);
    if (!d.tankSuspected) out.next.add("Misting can still happen while it cools. ");
    nextCheck(out.next, f);
}

inline void freshStatus(const Facts& f, const ClimateSettings& s, Status& out)
{
    const ClimateDecision& d = f.decision;
    out.say.add(f.outputs.fans ? "Letting in fresh air" : "Starting fresh air");
    Text& why = out.why;
    why.add("The fans swap the air for ");
    duration(why, s.freshRun);
    why.add(". Misting waits, so the mist is not blown straight out.");
    if (d.freshForced)
    {
        why.space();
        why.add("It has been ");
        duration(why, s.freshMaxGap);
        why.add(" without fresh air, so this run happens even if the box is dry.");
    }
    if (d.sensor == SensorPhase::Gone)
    {
        why.space();
        why.add("Without the sensor, fresh air follows its timer.");
    }
    humidity(why, f);
    tankNote(why, f);
    out.next.add("The fans stop ");
    when(out.next, f, d.freshLeftMs);
    out.next.add(".");
}

inline void spreadStatus(const Facts& f, const ClimateSettings& s, Status& out)
{
    out.say.add("Spreading the mist");
    out.why.add("A short fan burst spreads the fog through the box.");
    humidity(out.why, f);
    lastMist(out.why, f);
    freshHeld(out.why, f, s);
    tankNote(out.why, f);
    nextCheck(out.next, f);
    forcedBy(out.next, f);
}

// Fans and mister are both waiting: the mister reason says for what.
inline void waitStatus(const Facts& f, const ClimateSettings& s, Status& out)
{
    const ClimateDecision& d = f.decision;
    Text& say = out.say;
    Text& why = out.why;
    Text& next = out.next;
    switch (d.misterReason)
    {
        case MisterReason::Dropout:
            say.add("Waiting for the sensor");
            why.add("The sensor has not answered for a moment, so nothing new starts. ");
            why.add("If it stays silent for ");
            duration(why, s.settle);
            why.add(", it counts as failed.");
            next.add("It carries on as soon as the sensor answers.");
            break;
        case MisterReason::TankEmpty:
            say.add("Misting is paused");
            if (d.sensor == SensorPhase::Gone)
            {
                why.add("The sensor has failed and the water tank looked empty, so misting waits.");
                testTime(next, f, d.fallbackPulseInMs);
            }
            else
            {
                humidity(why, f);
                why.space();
                why.add("The last ");
                if (d.streakPulses == 1)
                    why.add("mist");
                else
                    why.add("%u mists", static_cast<unsigned>(d.streakPulses));
                why.add(" (");
                duration(why, ceilSeconds(d.streakMs));
                why.add(" in all) did not raise it, so the water tank is probably empty. ");
                why.add("Running dry could damage the mister.");
                testTime(next, f, d.testPulseInMs);
            }
            next.add(" Refill the tank, then say so.");
            break;
        case MisterReason::FallbackWait:
            say.add("The sensor has failed");
            why.add("It cannot read the box, so it mists without measuring: ");
            blindPlan(why, f, s);
            why.add(". Fresh air goes on.");
            if (d.fallbackPulseInMs != Climate::kNever)
            {
                next.add("Next mist ");
                when(next, f, d.fallbackPulseInMs);
                next.add(".");
            }
            break;
        case MisterReason::Settling:
            say.add(d.lastPulseAgoMs < static_cast<uint32_t>(s.settle) * 1000U
                        ? "Letting the mist settle"
                        : "Letting the air settle");
            humidity(why, f);
            lastMist(why, f);
            why.space();
            if (d.sensor == SensorPhase::Gone)
            {
                why.add("It waits ");
                duration(why, s.settle);
                why.add(" after misting before it mists again.");
            }
            else
            {
                why.add("The sensor is slow, so it waits ");
                duration(why, s.settle);
                why.add(" before deciding again.");
            }
            nextCheck(next, f);
            break;
        case MisterReason::Fine:
            say.add("All good, nothing to do");
            humidity(why, f);
            why.space();
            why.add("No mist is needed.");
            break;
        case MisterReason::AwaitingReading:
            say.add("Waiting for a new reading");
            humidity(why, f);
            why.space();
            why.add("It decides after the next reading.");
            next.add("It decides as soon as the next reading arrives.");
            break;
        case MisterReason::FreshAirTurn:
            say.add("Fresh air comes first");
            humidity(why, f);
            why.space();
            why.add("Fresh air is due, so it goes before the next mist.");
            next.add("The next mist follows the fresh air.");
            break;
        // Handled before this.
        case MisterReason::NoGrow:
        case MisterReason::SensorWaiting:
        case MisterReason::Override:
        case MisterReason::Pulse:
        case MisterReason::TestPulse:
        case MisterReason::FallbackPulse:
        case MisterReason::FreshAir:
            break;
    }
    freshHeld(why, f, s);
    if (d.tankSuspected && d.misterReason != MisterReason::TankEmpty)
    {
        why.space();
        why.add("The water tank also looks empty.");
    }
    if (d.misterReason == MisterReason::Fine && d.freshHold == FreshHold::None &&
        d.freshDueInMs != Climate::kNever && d.freshDueInMs > 0)
    {
        next.add("Next: fresh air for ");
        duration(next, s.freshRun);
        next.add(" ");
        when(next, f, d.freshDueInMs);
        next.add(".");
    }
    if (next.empty()) nextCheck(next, f);
    forcedBy(next, f);
}

inline void fanLine(const Facts& f, const ClimateSettings& s, const Outputs& m, Text& out)
{
    const ClimateDecision& d = f.decision;
    if (m.fans != Manual::No)
    {
        out.add(m.fans == Manual::On ? "On by hand" : "Off by hand");
        if (d.fansOverrideLeftMs != Climate::kNever && (m.fans == Manual::On) == d.fans)
        {
            out.add(" for ");
            left(out, d.fansOverrideLeftMs);
        }
        return;
    }
    if (f.outputs.fans && !d.fans)
    {
        out.add("Stopping");
        return;
    }
    switch (d.fanReason)
    {
        case FanReason::NoGrow:
            out.add("Off until a grow starts");
            return;
        case FanReason::SensorWaiting:
            out.add("Waiting for the sensor");
            return;
        case FanReason::Override:  // handled above
            return;
        case FanReason::Cooling:
            out.add(f.outputs.fans ? "Cooling the box" : "Starting to cool");
            return;
        case FanReason::Spread:
            out.add(f.outputs.fans ? "Spreading the mist" : "About to spread the mist");
            return;
        case FanReason::FreshAir:
            out.add("Fresh air, ");
            left(out, d.freshLeftMs);
            out.add(" left");
            return;
        case FanReason::Idle:
            break;
    }
    switch (hold(f))
    {
        case FreshHold::None:
            if (d.freshDueInMs == Climate::kNever)
                out.add("Off");
            else if (d.freshDueInMs == 0)
                out.add("Fresh air due now");
            else
            {
                out.add("Fresh air ");
                when(out, f, d.freshDueInMs);
            }
            return;
        case FreshHold::Humidity:
            out.add("On hold until humidity is ");
            percent(out, s.target - s.dryOffset);
            return;
        case FreshHold::Pulse:
            out.add("Fresh air after this mist");
            return;
        case FreshHold::Settling:
            out.add("Fresh air once the air settles");
            return;
        case FreshHold::AwaitingReading:
            out.add("Fresh air after the next reading");
            return;
        case FreshHold::Override:
            out.add("Fresh air waits for automatic");
            return;
        case FreshHold::Cooling:
            out.add("Cooling the box");
            return;
        case FreshHold::Dropout:
            out.add("Fresh air when the sensor answers");
            return;
    }
}

inline void misterLine(const Facts& f, const Outputs& m, Text& out)
{
    const ClimateDecision& d = f.decision;
    if (m.mister != Manual::No)
    {
        if (m.mister == Manual::On && !f.outputs.mister)
            out.add("Resting, then on by hand");
        else
            out.add(m.mister == Manual::On ? "On by hand" : "Off by hand");
        if (d.misterOverrideLeftMs != Climate::kNever && (m.mister == Manual::On) == d.mister)
        {
            out.add(" for ");
            left(out, d.misterOverrideLeftMs);
        }
        return;
    }
    switch (d.misterReason)
    {
        case MisterReason::NoGrow:
            out.add("Off until a grow starts");
            return;
        case MisterReason::SensorWaiting:
        case MisterReason::Dropout:
            out.add("Waiting for the sensor");
            return;
        case MisterReason::Override:  // handled above
            return;
        case MisterReason::Pulse:
        case MisterReason::TestPulse:
        case MisterReason::FallbackPulse:
            if (!f.outputs.mister)
            {
                out.add("Resting, then ");
                seconds(out, ceilSeconds(d.pulseLengthMs));
                out.add(" of mist");
                return;
            }
            out.add(d.misterReason == MisterReason::TestPulse ? "Testing the tank, "
                    : d.misterReason == MisterReason::FallbackPulse && d.sensor == SensorPhase::Gone
                        ? "No sensor, "
                        : "");
            left(out, d.pulseLeftMs);
            out.add(" left");
            return;
        case MisterReason::Fine:
            out.add("Not needed");
            return;
        case MisterReason::Settling:
            if (d.sensor == SensorPhase::Gone && d.fallbackPulseInMs != Climate::kNever)
            {
                out.add("No sensor, next mist ");
                when(out, f, d.fallbackPulseInMs);
            }
            else if (d.nextCheckInMs == Climate::kNever)
                out.add("Waiting for things to settle");
            else
            {
                out.add("Waiting, next check ");
                when(out, f, d.nextCheckInMs);
            }
            return;
        case MisterReason::AwaitingReading:
            out.add("Waiting for a new reading");
            return;
        case MisterReason::FreshAir:
            out.add("Waiting for fresh air to finish");
            return;
        case MisterReason::FreshAirTurn:
            out.add("Waiting for fresh air first");
            return;
        case MisterReason::TankEmpty:
        {
            const uint32_t ms =
                d.sensor == SensorPhase::Gone ? d.fallbackPulseInMs : d.testPulseInMs;
            if (ms == Climate::kNever)
                out.add("Paused");
            else
            {
                out.add("Paused, test ");
                when(out, f, ms);
            }
            return;
        }
        case MisterReason::FallbackWait:
            if (d.fallbackPulseInMs == Climate::kNever)
                out.add("Waiting");
            else
            {
                out.add("No sensor, next mist ");
                when(out, f, d.fallbackPulseInMs);
            }
            return;
    }
}
}  // namespace detail

inline void status(const Facts& facts, Status& out)
{
    using detail::Manual;
    const ClimateDecision& d = facts.decision;
    const ClimateSettings s = Climate::sanitized(facts.settings, facts.sensor.maxTenths);
    const detail::Outputs m = detail::manual(facts);

    detail::fanLine(facts, s, m, out.fans);
    detail::misterLine(facts, m, out.mister);
    if (facts.fast) out.why.add("Test on a fast clock: the relays stay off and nothing is saved. ");

    if (m.fans != Manual::No || m.mister != Manual::No)
        detail::manualStatus(facts, m, out);
    else if (d.fanReason == FanReason::SensorWaiting ||
             d.misterReason == MisterReason::SensorWaiting)
    {
        out.say.add("Waiting for the first reading");
        out.why.add("The sensor has not answered yet. Fans and mister stay off until it does.");
        out.next.add("It starts with the first reading.");
    }
    else if (d.fanReason == FanReason::NoGrow || d.misterReason == MisterReason::NoGrow)
    {
        out.say.add("No grow in progress");
        out.why.add("Fans and mister stay off until you start a grow.");
        if (detail::sensorOk(facts))
        {
            out.why.add(" Humidity is ");
            detail::percent(out.why, d.humidityTenths / 10 * 10);
            out.why.add(".");
        }
        out.next.add("Start a grow when you are ready.");
    }
    else if (d.misterReason == MisterReason::Pulse || d.misterReason == MisterReason::TestPulse ||
             d.misterReason == MisterReason::FallbackPulse)
        detail::pulseStatus(facts, s, out);
    else if (d.fanReason == FanReason::Cooling)
        detail::coolingStatus(facts, s, out);
    else if (d.fanReason == FanReason::Spread)
        detail::spreadStatus(facts, s, out);
    else if (d.fanReason == FanReason::FreshAir || d.misterReason == MisterReason::FreshAir)
        detail::freshStatus(facts, s, out);
    else
        detail::waitStatus(facts, s, out);

    // Not while the alert only waits to clear.
    const bool cold = facts.tooCold && d.temperatureTenths < s.coldLimit;
    const bool hot = facts.tooHot && d.temperatureTenths > s.hotLimit;
    if (detail::sensorOk(facts) && (cold || hot))
    {
        out.why.space();
        out.why.add(cold ? "It is colder than the " : "It is warmer than the ");
        detail::celsius(out.why, cold ? s.coldLimit : s.hotLimit);
        out.why.add(" limit.");
    }
}

// "How Sporacus decides", as rows and sentences the web server can send as they are.
enum class RuleKind : uint8_t
{
    Text,
    Band,  // text is the humidity range, with a name, what it does, and whether it applies now
    Bullet,
};

struct Rule
{
    RuleKind kind;
    const char* text;  // valid only during the call
    const char* name;
    const char* action;
    bool now;
};

constexpr const char* kRuleTitles[] = {
    "Why isn't it misting?",
    "Why aren't the fans running?",
    "Why are the fans running?",
    "If something goes wrong",
    "Safety limits",
    "Switching things by hand",
    "No grow in progress",
};
constexpr uint32_t kRuleSections = sizeof(kRuleTitles) / sizeof(*kRuleTitles);

namespace detail
{
template <class Sink>
class RuleWriter
{
   public:
    explicit RuleWriter(Sink& sink) : text(mText), mSink(sink) {}
    void emit(RuleKind kind, const char* name = "", const char* action = "", bool now = false)
    {
        mSink(Rule{kind, text.str(), name, action, now});
        text.clear();
    }
    void bullet() { emit(RuleKind::Bullet); }

   private:
    char mText[kRuleSize];

   public:
    Text text;  // of the item being written

   private:
    Sink& mSink;
};

template <class Sink>
void bandRows(RuleWriter<Sink>& w, const ClimateSettings& s, Band now)
{
    char action[24];
    Text a(action);
    percent(w.text, s.target);
    w.text.add(" or more");
    w.emit(RuleKind::Band, "Fine", "No mist", now == Band::Fine);

    tenths(w.text, s.target - s.dryOffset);
    w.text.add(" to ");
    percent(w.text, s.target);
    seconds(a, s.topUpPulse);
    w.emit(RuleKind::Band, "Slightly dry", action, now == Band::TopUp);

    tenths(w.text, s.target - s.emergencyOffset);
    w.text.add(" to ");
    percent(w.text, s.target - s.dryOffset);
    a.clear();
    seconds(a, s.dryPulse);
    w.emit(RuleKind::Band, "Dry", action, now == Band::Dry);

    w.text.add("Under ");
    percent(w.text, s.target - s.emergencyOffset);
    a.clear();
    seconds(a, s.emergencyPulse);
    w.emit(RuleKind::Band, "Very dry", action, now == Band::Emergency);
}
}  // namespace detail

// Calls sink(const Rule&) for each item of a section, in order. Uses facts.settings, the sensor's
// range and the decision's band.
template <class Sink>
void rules(const Facts& f, uint32_t section, Sink&& sink)
{
    using detail::duration;
    using detail::percent;
    using detail::seconds;
    const ClimateSettings s = Climate::sanitized(f.settings, f.sensor.maxTenths);
    detail::RuleWriter<Sink> w(sink);
    Text& t = w.text;
    switch (section)
    {
        case 0:
            t.add("It aims for ");
            percent(t, s.target);
            t.add(" humidity. The drier the box, the longer it mists:");
            w.emit(RuleKind::Text);
            detail::bandRows(w, s, f.decision.band);
            t.add("After every mist it waits ");
            duration(t, s.settle);
            t.add(". The sensor is slow, and misting on an old reading would soak the box.");
            w.bullet();
            t.add("It does not start misting while fresh air is running.");
            w.bullet();
            t.add("If ");
            t.add("%" PRId32 " mists, or ", s.tankPulses);
            duration(t, s.tankMisting);
            t.add(" of misting in total, raise humidity by less than ");
            percent(t, s.tankRise);
            t.add(", the water tank is probably empty. It stops and sends an alert.");
            w.bullet();
            t.add("Only mists started below ");
            percent(t, s.target - s.dryOffset);
            t.add(" count towards that. Then it tries one mist every ");
            if (s.testInterval == 3600)
                t.add("hour");
            else
                duration(t, s.testInterval);
            t.add(". Say you refilled the tank and it carries on at once.");
            w.bullet();
            break;
        case 1:
            t.add("Fresh air runs for ");
            duration(t, s.freshRun);
            t.add(" every ");
            duration(t, s.freshInterval);
            t.add(", but it dries the box, so humidity comes first:");
            w.emit(RuleKind::Text);
            t.add("Under ");
            percent(t, s.target - s.dryOffset);
            t.add(", fresh air waits. A mist that is due goes first.");
            w.bullet();
            t.add("Under ");
            percent(t, s.target - s.emergencyOffset);
            t.add(", a run stops early.");
            w.bullet();
            t.add("After ");
            duration(t, s.freshMaxGap);
            t.add(" without any, it runs for ");
            duration(t, s.freshRun);
            t.add(" anyway.");
            w.bullet();
            break;
        case 2:
            t.add("For fresh air.");
            w.bullet();
            if (s.spread > 0)
            {
                t.add("For ");
                duration(t, s.spread);
                if (s.spreadDelay > 0)
                {
                    t.add(", starting ");
                    duration(t, s.spreadDelay);
                }
                t.add(" after each mist,");
                t.add(" to spread the fog.");
                w.bullet();
            }
            if (s.cooling != 0)
            {
                t.add("Above ");
                detail::celsius(t, s.coolingTemp);
                t.add(", to cool the box, until it is down to ");
                detail::celsius(t, s.coolingTemp - s.coolingHysteresis);
                t.add(". This is a last resort, and misting carries on meanwhile.");
                w.bullet();
            }
            t.add("Because somebody switched them on.");
            w.bullet();
            break;
        case 3:
            t.add("A sensor that misses readings for less than ");
            duration(t, s.settle);
            t.add(" changes nothing, except that nothing new starts meanwhile.");
            w.bullet();
            t.add("Sensor failed: it sends an alert, mists blind at set times, ");
            t.add("and keeps fresh air on its timer.");
            w.bullet();
            t.add("Blind misting now would be ");
            detail::blindPlan(t, f, s);
            t.add(". With under 6 hours to go by, it uses a fixed timer.");
            w.bullet();
            t.add("Readings above ");
            percent(t, f.sensor.maxTenths);
            t.add(" or under ");
            percent(t, f.sensor.minTenths);
            t.add(" are more than this sensor can measure precisely.");
            w.bullet();
            t.add("WiFi lost: everything keeps working, only the app and the alerts stop.");
            w.bullet();
            t.add("Power cut: it carries on by itself when the power is back.");
            w.bullet();
            break;
        case 4:
            t.add("The mister never runs for more than ");
            seconds(t, s.misterMaxRun);
            t.add(" in one go.");
            w.bullet();
            t.add("It rests at least ");
            duration(t, s.misterRest);
            t.add(" after each run, and after every restart.");
            w.bullet();
            t.add("Both limits also apply when you switch the mister on by hand.");
            w.bullet();
            t.add("Without a sensor, it mists by itself at most 1/%" PRId32 " of the time.",
                  Climate::kFallbackShare);
            w.bullet();
            break;
        case 5:
            t.add("You can switch the fans or the mister on or off for up to ");
            duration(t, s.overrideMax);
            t.add(". Then Sporacus goes back to automatic.");
            w.bullet();
            t.add("After you mist by hand, it waits ");
            duration(t, s.settle);
            t.add(" before misting again by itself.");
            w.bullet();
            break;
        case 6:
            t.add("Fans and mister stay off until you start a grow. Switching them by hand works.");
            w.emit(RuleKind::Text);
            break;
        default:
            break;
    }
}
}  // namespace Explain
