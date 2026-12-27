#pragma once

// What the rest of the firmware knows about a temperature and humidity sensor.

#include <cstdint>

enum class SensorState : uint8_t
{
    Waiting,  // no good reading yet
    Ok,
    Failed,
};

enum class HumidityRange : uint8_t
{
    Within,
    Below,
    Above,
};

// The humidity a driver can be believed for, limits included.
struct TrustedRange
{
    uint16_t minTenths;
    uint16_t maxTenths;
};

// The values are the last good ones; they are current only while state is Ok.
struct SensorReading
{
    SensorState state = SensorState::Waiting;
    HumidityRange range = HumidityRange::Within;
    int16_t temperatureTenths = 0;  // degrees C
    uint16_t humidityTenths = 0;    // % RH
    uint32_t timeMs = 0;            // when the values were read
};

inline HumidityRange classifyHumidity(uint16_t humidityTenths, const TrustedRange& trusted)
{
    if (humidityTenths < trusted.minTenths) return HumidityRange::Below;
    if (humidityTenths > trusted.maxTenths) return HumidityRange::Above;
    return HumidityRange::Within;
}

class SensorSource
{
   public:
    virtual ~SensorSource() = default;
    // Call every loop; never blocks.
    virtual void update(uint32_t nowMs) = 0;
    virtual const SensorReading& reading() const = 0;
};

// When a real driver's sensor counts as failed: 5 failed reads in a row, or no good one for 15 s.
class SensorHealth
{
   public:
    static constexpr uint8_t kMaxFailures = 5;
    static constexpr uint32_t kMaxSilenceMs = 15000;

    explicit SensorHealth(const TrustedRange& trusted) : mTrusted(trusted) {}
    void trust(const TrustedRange& trusted) { mTrusted = trusted; }  // before the first read

    void success(uint32_t nowMs, int16_t temperatureTenths, uint16_t humidityTenths)
    {
        mStarted = true;
        mSinceMs = nowMs;
        mFailures = 0;
        mReading = {SensorState::Ok, classifyHumidity(humidityTenths, mTrusted), temperatureTenths,
                    humidityTenths, nowMs};
    }

    void failure(uint32_t nowMs)
    {
        tick(nowMs);
        if (mFailures < kMaxFailures) ++mFailures;
        if (mFailures >= kMaxFailures) mReading.state = SensorState::Failed;
    }

    // Call often: it notices silence. The first call starts the clock for the first reading.
    void tick(uint32_t nowMs)
    {
        if (!mStarted)
        {
            mStarted = true;
            mSinceMs = nowMs;
        }
        // Failed stays until a good read, so millis() wrapping can't revive it.
        if (mReading.state != SensorState::Failed && nowMs - mSinceMs >= kMaxSilenceMs)
            mReading.state = SensorState::Failed;
    }

    const SensorReading& reading() const { return mReading; }

   private:
    TrustedRange mTrusted;
    SensorReading mReading;
    bool mStarted = false;
    uint8_t mFailures = 0;
    uint32_t mSinceMs = 0;  // last good read, or the first tick
};
