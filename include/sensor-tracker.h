#pragma once

// Turns the raw sensor state and time into the four states the climate rules act on, so that no
// rule has to reason about dropouts by itself.

#include <cstdint>

#include "sensor.h"

enum class SensorPhase : uint8_t
{
    Waiting,  // never had a good reading, and the driver has not given up
    Ok,       // the current reading is good
    Holding,  // no good reading, for less than the settle time
    Gone,     // no good reading for the settle time or longer; lasts until the next good one
};

class SensorTracker
{
   public:
    struct Result
    {
        SensorPhase phase;
        bool recovered;  // this is the first good reading after Gone
    };

    Result update(uint32_t nowMs, SensorState state, uint32_t settleMs)
    {
        const uint32_t delta = mStarted ? nowMs - mLastMs : 0;
        mStarted = true;
        mLastMs = nowMs;
        if (state == SensorState::Ok)
        {
            const bool recovered = mGone;
            mGone = false;
            mHadGood = true;
            mSinceGoodMs = 0;
            return {SensorPhase::Ok, recovered};
        }
        // Saturates, and Gone is latched: millis() wrapping can't shorten an outage.
        mSinceGoodMs = delta > UINT32_MAX - mSinceGoodMs ? UINT32_MAX : mSinceGoodMs + delta;
        if (state == SensorState::Waiting && !mHadGood) return {SensorPhase::Waiting, false};
        if (mSinceGoodMs >= settleMs) mGone = true;
        return {mGone ? SensorPhase::Gone : SensorPhase::Holding, false};
    }

   private:
    bool mStarted = false;
    bool mHadGood = false;
    bool mGone = false;
    uint32_t mLastMs = 0;
    uint32_t mSinceGoodMs = 0;  // or since the first update
};
