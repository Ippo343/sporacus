#pragma once

// A SensorSource that says what it is told, for tests, the simulator and God mode.

#include "sensor.h"

class FakeSensor : public SensorSource
{
   public:
    explicit FakeSensor(const TrustedRange& trusted) : mTrusted(trusted) {}
    void trust(const TrustedRange& trusted) { mTrusted = trusted; }  // before the first reading

    // A good reading until changed; its time is set by the next update().
    void set(int16_t temperatureTenths, uint16_t humidityTenths)
    {
        mReading.state = SensorState::Ok;
        mReading.temperatureTenths = temperatureTenths;
        mReading.humidityTenths = humidityTenths;
        mReading.range = classifyHumidity(humidityTenths, mTrusted);
    }

    // Keeps the last values, like a real sensor that died.
    void fail() { mReading.state = SensorState::Failed; }

    void update(uint32_t nowMs) override
    {
        if (mReading.state == SensorState::Ok) mReading.timeMs = nowMs;
    }

    const SensorReading& reading() const override { return mReading; }

   private:
    TrustedRange mTrusted;
    SensorReading mReading;
};
