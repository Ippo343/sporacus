#pragma once

// The last step between any request and the relays: enforces the hard limits whatever asked.
// Call update() every loop with millis(): limits act only when it runs, and the time must never go
// backwards (never a simulated or fast clock).

#include <cstdint>

struct OutputRequest
{
    bool fans;
    bool mister;
};

enum class GuardReason : uint8_t
{
    None,       // the request is what you get
    BootRest,   // mister: still resting after boot
    Rest,       // mister: resting after a run
    MaxRun,     // mister: cut at the run limit, resting
    MinSwitch,  // fans: switched too recently
};

struct GuardResult
{
    bool fans;
    bool mister;
    GuardReason fansReason;
    GuardReason misterReason;
};

struct GuardLimits
{
    uint32_t misterMaxRunMs = 60000;
    uint32_t misterMinRestMs = 30000;
    uint32_t fanMinSwitchMs = 2000;
};

class OutputGuard
{
   public:
    // No configuration gets past these.
    static constexpr uint32_t kMisterRunFloorMs = 1000;
    static constexpr uint32_t kMisterRunCeilingMs = 120000;
    static constexpr uint32_t kMisterRestFloorMs = 10000;
    static constexpr uint32_t kFanSwitchFloorMs = 2000;
    static constexpr uint32_t kWaitCeilingMs = 3600000;

    explicit OutputGuard(const GuardLimits& limits = GuardLimits())
        : mFanSwitchMs(clamp(limits.fanMinSwitchMs, kFanSwitchFloorMs, kWaitCeilingMs))
    {
        setMisterLimits(limits.misterMaxRunMs, limits.misterMinRestMs);
    }

    // At any time. A run or rest in progress can only get stricter: a shorter run limit or a
    // longer rest applies to it, the opposite waits for the next one.
    void setMisterLimits(uint32_t maxRunMs, uint32_t minRestMs)
    {
        mMaxRunMs = clamp(maxRunMs, kMisterRunFloorMs, kMisterRunCeilingMs);
        mMinRestMs = clamp(minRestMs, kMisterRestFloorMs, kWaitCeilingMs);
    }

    GuardResult update(uint32_t nowMs, const OutputRequest& request)
    {
        // Boot counts as a switch-off: a reboot loop can never keep anything on.
        if (!mStarted)
        {
            mStarted = true;
            mMisterSinceMs = mFansSinceMs = nowMs;
            mRestMs = mMinRestMs;
        }
        updateMister(nowMs, request.mister);
        updateFans(nowMs, request.fans);
        return {mFansOn, mMisterOn,
                request.fans != mFansOn ? GuardReason::MinSwitch : GuardReason::None,
                request.mister && !mMisterOn ? mRestReason : GuardReason::None};
    }

   private:
    static constexpr uint32_t clamp(uint32_t value, uint32_t low, uint32_t high)
    {
        return value < low ? low : value > high ? high : value;
    }

    void updateMister(uint32_t nowMs, bool wanted)
    {
        if (mMisterOn)
        {
            if (mMaxRunMs < mRunMs) mRunMs = mMaxRunMs;
            const bool expired = nowMs - mMisterSinceMs >= mRunMs;
            if (wanted && !expired) return;
            mMisterOn = false;
            mMisterResting = true;
            mMisterSinceMs = nowMs;
            mRestMs = mMinRestMs;
            mRestReason = wanted ? GuardReason::MaxRun : GuardReason::Rest;
            return;
        }
        // Latched, so that a long idle time can't look short again after millis() wraps.
        if (mMinRestMs > mRestMs) mRestMs = mMinRestMs;
        if (mMisterResting && nowMs - mMisterSinceMs >= mRestMs) mMisterResting = false;
        if (wanted && !mMisterResting)
        {
            mMisterOn = true;
            mMisterSinceMs = nowMs;
            mRunMs = mMaxRunMs;
        }
    }

    void updateFans(uint32_t nowMs, bool wanted)
    {
        if (mFansHeld && nowMs - mFansSinceMs >= mFanSwitchMs) mFansHeld = false;
        if (wanted == mFansOn || mFansHeld) return;
        mFansOn = wanted;
        mFansHeld = true;
        mFansSinceMs = nowMs;
    }

    const uint32_t mFanSwitchMs;
    uint32_t mMaxRunMs = 0;
    uint32_t mMinRestMs = 0;
    uint32_t mRunMs = 0;   // of the run in progress
    uint32_t mRestMs = 0;  // of the rest in progress

    bool mStarted = false;
    bool mMisterOn = false;
    bool mMisterResting = true;
    bool mFansOn = false;
    bool mFansHeld = true;
    GuardReason mRestReason = GuardReason::BootRest;
    uint32_t mMisterSinceMs = 0;  // start of the run or of the rest
    uint32_t mFansSinceMs = 0;    // last switch
};
