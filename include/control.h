#pragma once

// What the loop decides: the sensor the firmware believes, who is asking for an output, and the
// OutputGuard every request goes through.

#include <cstdint>

#include "climate-controller.h"
#include "fake-sensor.h"
#include "output-guard.h"
#include "sensor.h"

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

    void update(uint32_t nowMs) override
    {
        mReal.update(nowMs);  // always, so its health stays current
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
};

// A manual override, for a set time and then back to automatic.
class OverrideTimer
{
   public:
    void start(uint32_t nowMs, bool on, uint32_t durationMs)
    {
        mOn = on;
        mCountdown.start(nowMs, durationMs);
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
    bool mOn = false;
};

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

    // Call every loop with millis(); what it returns is what the relays get.
    GuardResult update(uint32_t nowMs)
    {
        sensor.update(nowMs);
        fans.update(nowMs);
        mister.update(nowMs);
        fansOverride.update(nowMs);
        misterOverride.update(nowMs);

        ClimateInput in;
        in.nowMs = nowMs;
        in.reading = sensor.reading();
        in.readingAgeMs = nowMs - in.reading.timeMs;
        in.settings = settings;
        in.sensorTopTenths = sensorTopTenths;
        in.growActive = grow;
        in.fans = fansOverride.state(nowMs);
        in.mister = misterOverride.state(nowMs);
        in.misterOn = mOutputs.mister;  // since the last update
        in.refilled = mRefilled;
        mRefilled = false;
        mDecision = mClimate.update(in);

        mRequested =
            joinRequests({mDecision.fans, mDecision.mister}, {fans.running(), mister.running()});
        mOutputs = mGuard.update(nowMs, mRequested);
        return mOutputs;
    }

    // As of the last update().
    const OutputRequest& requested() const { return mRequested; }
    const GuardResult& outputs() const { return mOutputs; }

    void refilled()
    {
        mRefilled = true;
        ++mRefills;
    }
    uint32_t refills() const { return mRefills; }
    const ClimateDecision& decision() const { return mDecision; }

    InjectedSensor sensor;
    const TrustedRange trusted;
    const uint16_t sensorTopTenths;
    // The console's requests.
    Countdown fans;
    Countdown mister;
    OverrideTimer fansOverride;
    OverrideTimer misterOverride;
    ClimateSettings settings;
    bool grow = false;  // in RAM for now: a restarted board does nothing by itself

   private:
    ClimateController mClimate;
    ClimateDecision mDecision;
    bool mRefilled = false;
    uint32_t mRefills = 0;
    OutputGuard mGuard;  // private: nothing can change its limits or its clock
    OutputRequest mRequested = {false, false};
    GuardResult mOutputs = {false, false, GuardReason::None, GuardReason::None};
};
