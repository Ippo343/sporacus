#pragma once

// PLAN.md section 2: what the fans and the mister should do, and why. Pure: the caller supplies the
// time, which need not be the OutputGuard's.

#include <cstdint>

#include "climate-settings.h"
#include "sensor-tracker.h"

namespace Climate
{
constexpr uint32_t kNever = UINT32_MAX;
// How long a refused pulse keeps asking beyond the guard's rest.
constexpr uint32_t kStartWaitMarginMs = 60000;
}  // namespace Climate

enum class Override : uint8_t
{
    Auto,
    On,
    Off,
};

struct ManualOverride
{
    Override mode = Override::Auto;
    uint32_t leftMs = 0;
};

struct ClimateInput
{
    uint32_t nowMs = 0;
    SensorReading reading;
    uint32_t readingAgeMs = 0;  // on the same clock as nowMs
    ClimateSettings settings;
    uint32_t fallbackIntervalMs = 0;  // learned, unbounded; 0: the fixed timer
    uint16_t sensorTopTenths = 1000;  // the highest humidity the sensor is trusted for
    bool growActive = false;
    ManualOverride fans;
    ManualOverride mister;
    bool misterOn = false;  // what the mister has done since the last update
    bool refilled = false;
};

enum class Band : uint8_t
{
    Unknown,  // no current reading
    Fine,
    TopUp,
    Dry,
    Emergency,
};

// On flash (events): only add at the end.
enum class FanReason : uint8_t
{
    Idle,
    NoGrow,
    SensorWaiting,
    Override,
    Cooling,
    Spread,
    FreshAir,
};

// On flash (events): only add at the end.
enum class MisterReason : uint8_t
{
    NoGrow,
    SensorWaiting,
    Override,
    Pulse,          // the band says how dry
    TestPulse,      // is the tank still empty?
    FallbackPulse,  // the sensor has failed
    Fine,           // at or above the target
    Settling,
    AwaitingReading,  // none taken since the wait ended
    FreshAir,         // a run is on
    FreshAirTurn,     // a run is owed first
    TankEmpty,
    FallbackWait,
    Dropout,  // the sensor is briefly unreadable: nothing new starts
};

// Why a fresh-air run that is owed has not started.
enum class FreshHold : uint8_t
{
    None,  // none owed, or it is running
    Humidity,
    Pulse,
    Settling,
    AwaitingReading,
    Override,
    Cooling,
    Dropout,  // the sensor is briefly unreadable
};

enum class PulseKind : uint8_t
{
    None,
    Control,
    Test,
    Fallback,
};

// Where the interval of the blind pulses comes from.
enum class FallbackSource : uint8_t
{
    Timer,    // the fallback_interval setting
    Learned,  // as much as before
    Most,     // more was learned than it may mist blind
    Least,    // less was learned than it mists blind
};

// Durations are from the update that made it; kNever means it does not apply.
struct ClimateDecision
{
    bool fans = false;
    bool mister = false;
    FanReason fanReason = FanReason::NoGrow;
    MisterReason misterReason = MisterReason::NoGrow;
    FreshHold freshHold = FreshHold::None;

    SensorPhase sensor = SensorPhase::Waiting;
    Band band = Band::Unknown;
    uint16_t humidityTenths = 0;  // current only if sensor is Ok
    int16_t temperatureTenths = 0;
    uint16_t targetTenths = 0;

    uint32_t pulseLengthMs = 0;  // of the pulse in progress
    uint32_t pulseLeftMs = 0;
    PulseKind lastPulseKind = PulseKind::None;
    uint32_t lastPulseMs = Climate::kNever;  // how long it misted
    uint32_t lastPulseAgoMs = Climate::kNever;

    uint32_t nextCheckInMs = Climate::kNever;
    uint32_t freshDueInMs = Climate::kNever;
    uint32_t freshLeftMs = 0;
    uint32_t lastFreshAgoMs = Climate::kNever;  // since a full run ended
    bool freshForced = false;                   // the running or owed run ignores humidity
    uint32_t forcedFreshInMs = Climate::kNever;
    uint32_t testPulseInMs = Climate::kNever;
    uint32_t fallbackPulseInMs = Climate::kNever;
    uint32_t fallbackEveryMs = 0;  // between blind pulses, should the sensor fail now
    FallbackSource fallbackSource = FallbackSource::Timer;

    bool tankSuspected = false;
    uint8_t streakPulses = 0;
    uint32_t streakMs = 0;

    uint32_t fansOverrideLeftMs = Climate::kNever;
    uint32_t misterOverrideLeftMs = Climate::kNever;
};

// Timers count elapsed time and saturate, so millis() wrapping can't disturb them as long as two
// updates are never 49 days apart.
class ClimateController
{
   public:
    // Before the first update, after a restart with a grow on: the air has been standing, so fresh
    // air is due at once, and a suspected empty tank stays suspected, with its test owed.
    void resume(bool tankSuspected)
    {
        mResume = true;
        mSuspected = tankSuspected;
    }
    // A resume that no grow has taken up yet is dropped, so the next one starts clean.
    void forgetTank() { mResume = mSuspected = false; }
    bool tankSuspected() const { return mSuspected; }

    ClimateDecision update(const ClimateInput& in)
    {
        const ClimateSettings s = Climate::sanitized(in.settings, in.sensorTopTenths);
        const uint32_t delta = in.nowMs - mLastMs;
        mLastMs = in.nowMs;

        ClimateDecision d;
        d.humidityTenths = in.reading.humidityTenths;
        d.temperatureTenths = in.reading.temperatureTenths;
        d.targetTenths = static_cast<uint16_t>(s.target);
        if (in.fans.mode != Override::Auto) d.fansOverrideLeftMs = in.fans.leftMs;
        if (in.mister.mode != Override::Auto) d.misterOverrideLeftMs = in.mister.leftMs;

        const uint32_t settleMs = s.settle * 1000U;
        const SensorTracker::Result sensor = mSensor.update(in.nowMs, in.reading.state, settleMs);
        d.sensor = sensor.phase;
        const bool ok = sensor.phase == SensorPhase::Ok;
        const bool gone = sensor.phase == SensorPhase::Gone;
        const bool holding = sensor.phase == SensorPhase::Holding;
        const bool waiting = sensor.phase == SensorPhase::Waiting;
        const uint16_t below = ok && in.reading.humidityTenths < s.target
                                   ? static_cast<uint16_t>(s.target - in.reading.humidityTenths)
                                   : 0;
        // The bands as distances below the target.
        const int32_t dryOffset = s.target - s.dryBelow;
        const int32_t veryDryOffset = s.target - s.veryDryBelow;
        if (ok) d.band = bandOf(below, dryOffset, veryDryOffset);
        // The ceiling binds hand-set values too, the floor only what was learned.
        const uint32_t mostMs = s.fallbackPulse * 1000U * Climate::kFallbackShare;
        const uint32_t leastMs = s.fallbackPulse * 1000U * Climate::kFallbackLeastShare;
        const uint32_t learnedMs = in.fallbackIntervalMs;
        if (learnedMs == 0)
            d.fallbackEveryMs = max(s.fallbackInterval * 1000U, mostMs);
        else
        {
            d.fallbackEveryMs = min(max(learnedMs, mostMs), leastMs);
            d.fallbackSource = learnedMs < mostMs    ? FallbackSource::Most
                               : learnedMs > leastMs ? FallbackSource::Least
                                                     : FallbackSource::Learned;
        }

        // Misting that was not asked for here: the console's.
        const bool foreign = in.misterOn && !mAsked;
        mAsked = false;

        if (!in.growActive)
        {
            // The waits are owed to the air, grow or not.
            if (mPulse != PulseKind::None) dropPulse();
            add(mSincePulseMs, delta);
            add(mSinceManualMs, delta);
            add(mSinceRecoveryMs, delta);
            if (foreign || in.mister.mode == Override::On) mSinceManualMs = 0;
            if (sensor.recovered) mSinceRecoveryMs = 0;
            mActive = false;
            applyOverrides(in, d);
            mAsked = d.mister;
            return d;
        }
        if (!mActive)
        {
            add(mSincePulseMs, delta);
            add(mSinceManualMs, delta);
            add(mSinceRecoveryMs, delta);
            start();
        }
        else
            advance(in, s, delta);

        const uint32_t runMs = s.freshRun * 1000U;
        const uint32_t intervalMs = s.freshInterval * 1000U;
        const uint32_t maxGapMs = s.freshMaxGap * 1000U;
        const uint32_t testMs = s.testInterval * 1000U;
        const uint32_t fallbackMs = max(d.fallbackEveryMs, mFallbackGapMs);
        // After a restart nobody knows when it last misted: half an interval, on average, but no
        // more than half the timer's, or cuts would keep a long one from ever ending.
        const uint32_t dueMs =
            mHalfOwed ? max(min(fallbackMs / 2, s.fallbackInterval * 500U), mostMs) : fallbackMs;

        if (in.refilled) clearTank();
        // After a real failure the box settles first, and the readings before it say nothing
        // about the tank.
        if (sensor.recovered)
        {
            mSinceRecoveryMs = 0;
            if (!mSuspected) clearTank();
        }
        if (foreign) mSinceManualMs = 0;

        if (waiting)
        {
            if (mPulse != PulseKind::None) dropPulse();
            mFreshRunning = false;
        }
        if (in.mister.mode != Override::Auto)
        {
            // Not counted: whoever overrides takes the mister over.
            if (mPulse != PulseKind::None) dropPulse();
            if (in.mister.mode == Override::On) mSinceManualMs = 0;
        }

        // Kept through a dropout.
        if (!s.cooling || gone || waiting ||
            (ok && in.reading.temperatureTenths <= s.coolingTemp - s.coolingHysteresis))
            mCooling = false;
        else if (ok && in.reading.temperatureTenths > s.coolingTemp)
            mCooling = true;

        // Taken after the wait, not merely seen after it. Manual misting holds back pulses only.
        const uint32_t sinceAir = min(mSincePulseMs, mSinceRecoveryMs);
        const uint32_t sinceMist = min(sinceAir, mSinceManualMs);
        const bool airFresh = sinceAir >= settleMs && in.readingAgeMs <= sinceAir - settleMs;
        const bool readingFresh = sinceMist >= settleMs && in.readingAgeMs <= sinceMist - settleMs;

        if (ok && (mStreakPulses > 0 || mSuspected || mPulse != PulseKind::None) &&
            (below <= dryOffset || in.reading.humidityTenths >= mBaselineTenths + s.tankRise))
            clearTank();
        if (ok && !mSuspected && mPulse == PulseKind::None && readingFresh &&
            (mStreakPulses >= s.tankPulses || mStreakMs >= s.tankMisting * 1000U))
        {
            mSuspected = true;
            mSinceTestMs = 0;
        }

        if (mVentMs >= runMs) mSinceFreshMs = mSinceCompleteMs = mSinceVentedMs = 0;
        const bool overdue = mSinceCompleteMs >= maxGapMs;
        const bool due = mSinceFreshMs >= intervalMs;
        const bool fansFree = in.fans.mode == Override::Auto && !mCooling;

        if (mFreshRunning)
        {
            if (!fansFree || mRunMs >= runMs)
                mFreshRunning = false;
            else if (below > veryDryOffset && !overdue)
            {
                mFreshRunning = false;
                mSinceFreshMs = 0;
            }
        }

        if (!due)
            mPulseSinceDue = false;
        else if (mPulse != PulseKind::None || mSincePulseMs < settleMs)
            mPulseSinceDue = true;

        const bool testDue = mSinceTestMs >= testMs;
        const bool pulseDue =
            ok && in.mister.mode == Override::Auto && below > 0 && (!mSuspected || testDue);

        // In a dropout or before the first reading, nothing new starts.
        if (!mFreshRunning && mPulse == PulseKind::None && fansFree && (ok || gone))
        {
            const bool forced = overdue && mSincePulseMs >= settleMs;
            const bool timed = gone && due && !overdue;
            const bool normal = ok && due && airFresh && !foreign && below <= dryOffset &&
                                (mPulseSinceDue || !pulseDue);
            if (forced || timed || normal)
            {
                mFreshRunning = true;
                mRunMs = 0;
                mPulseSinceDue = false;
            }
        }

        const bool freshFirst =
            fansFree && (overdue || (due && mPulseSinceDue && ok && below <= dryOffset));
        if (mPulse == PulseKind::None && !mFreshRunning && in.mister.mode == Override::Auto &&
            !freshFirst && mSincePulseMs >= settleMs)
        {
            if (pulseDue && readingFresh)
            {
                const int32_t seconds = below > veryDryOffset ? s.emergencyPulse
                                        : below > dryOffset   ? s.dryPulse
                                                              : s.topUpPulse;
                startPulse(mSuspected ? PulseKind::Test : PulseKind::Control, seconds);
                mCounts = !mSuspected && below > dryOffset;
                if (mSuspected || (mCounts && mStreakPulses == 0))
                    mBaselineTenths = in.reading.humidityTenths;
                if (due) mPulseSinceDue = true;
            }
            else if (gone && mSinceManualMs >= settleMs && mSincePulseStartMs >= dueMs &&
                     (!mSuspected || testDue))
            {
                startPulse(PulseKind::Fallback, s.fallbackPulse);
                mCounts = false;
            }
        }

        const bool spread =
            mSinceRanMs >= mSpreadDelayMs && mSinceRanMs - mSpreadDelayMs < mSpreadMs;

        if (waiting)
            d.fanReason = FanReason::SensorWaiting;
        else if (mCooling)
            d.fanReason = FanReason::Cooling;
        else if (spread)
            d.fanReason = FanReason::Spread;
        else if (mFreshRunning)
            d.fanReason = FanReason::FreshAir;
        else
            d.fanReason = FanReason::Idle;
        d.fans = d.fanReason == FanReason::Cooling || d.fanReason == FanReason::Spread ||
                 d.fanReason == FanReason::FreshAir;

        d.mister = mPulse != PulseKind::None;
        if (waiting)
            d.misterReason = MisterReason::SensorWaiting;
        else if (mPulse == PulseKind::Control)
            d.misterReason = MisterReason::Pulse;
        else if (mPulse == PulseKind::Test)
            d.misterReason = MisterReason::TestPulse;
        else if (mPulse == PulseKind::Fallback)
            d.misterReason = MisterReason::FallbackPulse;
        else if (mFreshRunning)
            d.misterReason = MisterReason::FreshAir;
        else if (holding)
            d.misterReason = MisterReason::Dropout;
        else if (gone && mSinceManualMs >= settleMs)
            d.misterReason = mSuspected ? MisterReason::TankEmpty : MisterReason::FallbackWait;
        else if (sinceMist < settleMs)
            d.misterReason = MisterReason::Settling;
        else if (mSuspected)
            d.misterReason = MisterReason::TankEmpty;
        else if (below == 0)
            d.misterReason = MisterReason::Fine;
        else if (freshFirst)
            d.misterReason = MisterReason::FreshAirTurn;
        else
            d.misterReason = MisterReason::AwaitingReading;

        if ((due || overdue) && !mFreshRunning && !waiting)
        {
            if (in.fans.mode != Override::Auto)
                d.freshHold = FreshHold::Override;
            else if (mCooling)
                d.freshHold = FreshHold::Cooling;
            else if (mPulse != PulseKind::None)
                d.freshHold = FreshHold::Pulse;
            else if (holding)
                d.freshHold = FreshHold::Dropout;
            else if (mSincePulseMs < settleMs)
                d.freshHold = FreshHold::Settling;
            else if (below > dryOffset)
                d.freshHold = FreshHold::Humidity;
            else if (mSinceRecoveryMs < settleMs)
                d.freshHold = FreshHold::Settling;
            else
                d.freshHold = FreshHold::AwaitingReading;
        }

        applyOverrides(in, d);
        mAsked = d.mister;
        mVenting = in.fans.mode == Override::On ||
                   (in.fans.mode == Override::Auto && (mCooling || mFreshRunning));
        if (!mVenting) mVentMs = 0;

        if (mPulse != PulseKind::None)
        {
            d.pulseLengthMs = mLengthMs;
            d.pulseLeftMs = remaining(mLengthMs, mRanMs);
        }
        d.lastPulseKind = mLastKind;
        d.lastPulseMs = mLastRanMs;
        d.lastPulseAgoMs = mSinceRanMs;
        d.freshLeftMs = mFreshRunning ? remaining(runMs, mRunMs) : 0;
        // When misting can next be decided.
        const uint32_t waitMs = mPulse != PulseKind::None
                                    ? remaining(mLengthMs, mRanMs) + settleMs
                                    : max(remaining(settleMs, sinceMist), d.freshLeftMs);
        if (ok) d.nextCheckInMs = waitMs;
        d.lastFreshAgoMs = mSinceVentedMs;
        d.freshDueInMs = remaining(intervalMs, mSinceFreshMs);
        d.freshForced = overdue;
        d.forcedFreshInMs = remaining(maxGapMs, mSinceCompleteMs);
        const uint32_t testInMs = max(remaining(testMs, mSinceTestMs), waitMs);
        if (mSuspected) d.testPulseInMs = testInMs;
        if (gone)
        {
            const uint32_t busyMs = max(max(remaining(settleMs, mSincePulseMs), d.freshLeftMs),
                                        remaining(settleMs, mSinceManualMs));
            d.fallbackPulseInMs =
                max(remaining(dueMs, mSincePulseStartMs),
                    mSuspected ? max(remaining(testMs, mSinceTestMs), busyMs) : busyMs);
        }
        if (in.mister.mode != Override::Auto)
            d.nextCheckInMs = d.testPulseInMs = d.fallbackPulseInMs = Climate::kNever;
        d.tankSuspected = mSuspected;
        d.streakPulses = mStreakPulses;
        d.streakMs = mStreakMs;
        return d;
    }

   private:
    static uint32_t min(uint32_t a, uint32_t b) { return a < b ? a : b; }
    static uint32_t max(uint32_t a, uint32_t b) { return a > b ? a : b; }
    static uint32_t remaining(uint32_t limit, uint32_t since)
    {
        return since < limit ? limit - since : 0;
    }
    static void add(uint32_t& timer, uint32_t delta)
    {
        timer = delta > UINT32_MAX - timer ? UINT32_MAX : timer + delta;
    }

    static Band bandOf(uint16_t below, int32_t dryOffset, int32_t veryDryOffset)
    {
        if (below == 0) return Band::Fine;
        if (below <= dryOffset) return Band::TopUp;
        return below <= veryDryOffset ? Band::Dry : Band::Emergency;
    }

    static void applyOverrides(const ClimateInput& in, ClimateDecision& d)
    {
        if (in.fans.mode != Override::Auto)
        {
            d.fans = in.fans.mode == Override::On;
            d.fanReason = FanReason::Override;
        }
        if (in.mister.mode != Override::Auto)
        {
            d.mister = in.mister.mode == Override::On;
            d.misterReason = MisterReason::Override;
        }
    }

    // A grow starts: the timers start afresh.
    void start()
    {
        const uint32_t lastMs = mLastMs;
        const uint32_t sincePulseMs = mSincePulseMs;
        const uint32_t sinceManualMs = mSinceManualMs;
        const uint32_t sinceRecoveryMs = mSinceRecoveryMs;
        const SensorTracker sensor = mSensor;
        const bool resumed = mResume;
        const bool suspected = resumed && mSuspected;
        *this = ClimateController();
        if (resumed) mSinceFreshMs = UINT32_MAX;
        mHalfOwed = resumed;
        if (suspected)
        {
            mSuspected = true;
            mBaselineTenths = UINT16_MAX;  // only the test pulse gives one to rise from
            mSinceTestMs = UINT32_MAX;
        }
        mSensor = sensor;
        mSinceRecoveryMs = sinceRecoveryMs;
        mLastMs = lastMs;
        mSincePulseMs = sincePulseMs;
        mSinceManualMs = sinceManualMs;
        mActive = true;
    }

    void advance(const ClimateInput& in, const ClimateSettings& s, uint32_t delta)
    {
        add(mSincePulseMs, delta);
        add(mSincePulseStartMs, delta);
        add(mSinceRanMs, delta);
        add(mSinceRecoveryMs, delta);
        add(mSinceManualMs, delta);
        add(mSinceFreshMs, delta);
        add(mSinceVentedMs, delta);
        add(mSinceCompleteMs, delta);
        add(mSinceTestMs, delta);
        add(mRunMs, delta);
        if (mVenting) add(mVentMs, delta);

        if (mPulse == PulseKind::None) return;
        bool cut = false;
        if (in.misterOn)
            add(mRanMs, delta);
        else if (mRanMs > 0)
            cut = true;
        else
            add(mWaitedMs, delta);
        // The interval counts from when it mists, not from when it asked.
        if (mRanMs == 0) mSincePulseStartMs = 0;
        if (mRanMs >= mLengthMs || cut ||
            mWaitedMs >= s.misterRest * 1000U + Climate::kStartWaitMarginMs)
            finishPulse(s);
    }

    void startPulse(PulseKind kind, int32_t seconds)
    {
        mPulse = kind;
        mLengthMs = seconds * 1000U;
        mRanMs = mWaitedMs = 0;
        mSincePulseStartMs = 0;
        mHalfOwed = false;
        mFallbackGapMs = kind == PulseKind::Fallback ? mLengthMs * Climate::kFallbackShare : 0;
        if (mSuspected) mSinceTestMs = 0;
    }

    // Ends the pulse in progress without counting it.
    void dropPulse()
    {
        mSincePulseMs = 0;  // also after a refused one: wait before asking again
        // A test that never ran is still owed.
        if (mSuspected && mRanMs == 0) mSinceTestMs = UINT32_MAX;
        mPulse = PulseKind::None;
    }

    void finishPulse(const ClimateSettings& s)
    {
        if (mRanMs > 0)
        {
            mLastKind = mPulse;
            mLastRanMs = mRanMs;
            mSinceRanMs = 0;
            // Latched, so that a change mid-burst can't start or stretch one.
            mSpreadDelayMs = s.spreadDelay * 1000U;
            mSpreadMs = s.spread * 1000U;
            if (mCounts)
            {
                if (mStreakPulses < UINT8_MAX) ++mStreakPulses;
                add(mStreakMs, mRanMs);
            }
        }
        dropPulse();
    }

    void clearTank()
    {
        mSuspected = false;
        mStreakPulses = 0;
        mStreakMs = 0;
        mCounts = false;
    }

    uint32_t mLastMs = 0;
    bool mActive = false;
    bool mResume = false;
    bool mHalfOwed = false;  // no pulse since the restart
    SensorTracker mSensor;

    PulseKind mPulse = PulseKind::None;
    uint32_t mLengthMs = 0;
    uint32_t mFallbackGapMs = 0;  // owed by the last pulse, if a fallback
    uint32_t mRanMs = 0;
    uint32_t mWaitedMs = 0;
    bool mCounts = false;  // towards an empty tank

    PulseKind mLastKind = PulseKind::None;
    uint32_t mLastRanMs = Climate::kNever;
    uint32_t mSpreadDelayMs = 0;
    uint32_t mSpreadMs = 0;

    uint32_t mSincePulseMs = UINT32_MAX;  // settle wait
    uint32_t mSincePulseStartMs = 0;      // fallback interval
    uint32_t mSinceRanMs = UINT32_MAX;    // end of the last pulse that misted
    uint32_t mSinceRecoveryMs = UINT32_MAX;
    uint32_t mSinceManualMs = UINT32_MAX;  // override or console misting
    bool mAsked = false;                   // for the mister, by the last update

    bool mCooling = false;
    bool mFreshRunning = false;
    bool mPulseSinceDue = false;  // the one pulse that goes before an owed run
    bool mVenting = false;
    uint32_t mRunMs = 0;
    uint32_t mVentMs = 0;  // unbroken: fresh air, cooling or fans forced on
    uint32_t mSinceFreshMs = 0;
    uint32_t mSinceVentedMs = UINT32_MAX;  // UINT32_MAX: not since the restart
    uint32_t mSinceCompleteMs = 0;

    bool mSuspected = false;
    uint8_t mStreakPulses = 0;
    uint32_t mStreakMs = 0;
    uint16_t mBaselineTenths = 0;
    uint32_t mSinceTestMs = 0;
};
