#pragma once

// Turns the live readings and outputs into one Sample per tier and period. Periods are multiples of
// the tier's length in uptime. A period during which anything was injected is "no reading".

#include <cstdint>

#include "history-record.h"
#include "sensor.h"

class HistoryRecorder
{
   public:
    // Call every loop with a 64-bit uptime whose low half is the millis() the reading was stamped
    // with. `fans` and `mister` are what the relays get from now on. `emit(tier, startS, sample)`
    // receives each period as it closes.
    template <typename Emit>
    void update(uint64_t uptimeMs, const SensorReading& reading, bool injected, bool fans,
                bool mister, Emit&& emit)
    {
        // A reading counts once, in the periods that were running when it was taken.
        const bool fresh =
            !injected && reading.state == SensorState::Ok && (!mRead || reading.timeMs != mReadMs);
        const uint32_t ageMs = static_cast<uint32_t>(uptimeMs) - reading.timeMs;
        if (fresh)
        {
            mRead = true;
            mReadMs = reading.timeMs;
        }

        for (uint32_t i = 0; i < kTiers; ++i)
        {
            const uint64_t periodMs = kTierSpecs[i].periodS * 1000ULL;
            const uint64_t index = uptimeMs / periodMs;
            Period& period = mPeriods[i];
            if (mStarted && index != period.index)
            {
                period.run((period.index + 1) * periodMs - mLastMs, mFans, mMister);
                emit(static_cast<Tier>(i), static_cast<uint32_t>(period.index * periodMs / 1000),
                     period.sample());
                // Periods that passed without a call are left out, not made up.
                const bool follows = index == period.index + 1;
                period = Period();
                period.index = index;
                if (follows) period.run(uptimeMs - index * periodMs, mFans, mMister);
                period.injected = mInjected;
            }
            else if (mStarted) { period.run(uptimeMs - mLastMs, mFans, mMister); }
            else { period.index = index; }
            if (injected) period.injected = true;
            if (fresh && ageMs <= uptimeMs - index * periodMs) period.add(reading);
        }

        mStarted = true;
        mLastMs = uptimeMs;
        mFans = fans;
        mMister = mister;
        mInjected = injected;
    }

   private:
    struct Period
    {
        uint64_t index = 0;
        bool injected = false;
        uint32_t count = 0;
        int64_t temperatureSum = 0;
        int64_t humiditySum = 0;
        int16_t temperatureMin = INT16_MAX;
        int16_t temperatureMax = INT16_MIN;
        uint16_t humidityMin = UINT16_MAX;
        uint16_t humidityMax = 0;
        bool below = false;
        bool above = false;
        uint32_t fansMs = 0;
        uint32_t misterMs = 0;

        void run(uint64_t ms, bool fans, bool mister)
        {
            if (fans) fansMs += static_cast<uint32_t>(ms);
            if (mister) misterMs += static_cast<uint32_t>(ms);
        }

        void add(const SensorReading& reading)
        {
            const int16_t t = reading.temperatureTenths;
            const uint16_t h = reading.humidityTenths;
            ++count;
            temperatureSum += t;
            humiditySum += h;
            if (t < temperatureMin) temperatureMin = t;
            if (t > temperatureMax) temperatureMax = t;
            if (h < humidityMin) humidityMin = h;
            if (h > humidityMax) humidityMax = h;
            if (reading.range == HumidityRange::Below) below = true;
            if (reading.range == HumidityRange::Above) above = true;
        }

        static int64_t average(int64_t sum, uint32_t count)
        {
            const int64_t half = count / 2;
            return (sum + (sum < 0 ? -half : half)) / static_cast<int64_t>(count);
        }

        Sample sample() const
        {
            Sample s;
            s.fansS = static_cast<uint16_t>((fansMs + 500) / 1000);
            s.misterS = static_cast<uint16_t>((misterMs + 500) / 1000);
            if (injected || count == 0) return s;
            s.valid = true;
            s.below = below;
            s.above = above;
            s.temperatureMin = temperatureMin;
            s.temperature = static_cast<int16_t>(average(temperatureSum, count));
            s.temperatureMax = temperatureMax;
            s.humidityMin = humidityMin;
            s.humidity = static_cast<uint16_t>(average(humiditySum, count));
            s.humidityMax = humidityMax;
            return s;
        }
    };

    Period mPeriods[kTiers];
    bool mStarted = false;
    uint64_t mLastMs = 0;
    bool mFans = false;
    bool mMister = false;
    bool mInjected = false;
    bool mRead = false;
    uint32_t mReadMs = 0;
};
