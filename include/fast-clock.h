#pragma once

// God mode's fast clock: how much control time each loop owes, in steps small enough that nothing
// is skipped, and what the simulated outputs did with it. Once on it stays on until the restart.

#include <cstdint>

class FastClock
{
   public:
    static constexpr uint32_t kMinFactor = 2;
    static constexpr uint32_t kMaxFactor = 600;
    static constexpr uint32_t kStepMs = 100;                         // of control time
    static constexpr uint32_t kMaxSteps = 100;                       // in one loop
    static constexpr uint32_t kMaxOwedMs = 2 * kMaxSteps * kStepMs;  // the rest is given up
    static constexpr uint32_t kMaxRealMs = 30 * 60 * 1000;           // then the box is to restart

    // What the simulated outputs did.
    struct Totals
    {
        uint32_t mistMs = 0;
        uint32_t fanMs = 0;
        uint32_t pulses = 0;
        uint32_t freshRuns = 0;
    };

    // Control time goes on from realMs.
    void start(uint32_t realMs, uint32_t factor)
    {
        mFactor = factor;
        mLastMs = mTimeMs = mStartMs = realMs;
    }

    // Every loop while on: step(ms) for each step of control time now due.
    template <typename Step>
    void run(uint32_t realMs, Step&& step)
    {
        const uint32_t passed = min(realMs - mLastMs, kMaxRealMs);
        mLastMs = realMs;
        mRan = true;
        if (over()) return;
        mRealMs += passed;
        if (over()) return;
        mOwedMs = min(mOwedMs + min(passed, kMaxOwedMs) * mFactor, kMaxOwedMs);
        for (uint32_t i = 0; i < kMaxSteps && mOwedMs >= kStepMs; ++i)
        {
            mOwedMs -= kStepMs;
            mTimeMs += kStepMs;
            step(mTimeMs);
        }
    }

    // After each step.
    void count(bool mister, bool fans, bool fresh)
    {
        if (mister) mTotals.mistMs += kStepMs;
        if (fans) mTotals.fanMs += kStepMs;
        if (mister && !mMister) ++mTotals.pulses;
        if (fresh && !mFresh) ++mTotals.freshRuns;
        mMister = mister;
        mFresh = fresh;
    }

    bool on() const { return mFactor != 0; }
    bool ran() const { return mRan; }  // control time has left the real one
    bool over() const { return mRealMs >= kMaxRealMs; }
    uint32_t factor() const { return mFactor; }
    // The factor kept up so far.
    uint32_t reached() const { return mRealMs == 0 ? 0 : (mTimeMs - mStartMs) / mRealMs; }
    uint32_t timeMs() const { return mTimeMs; }
    uint32_t elapsedMs() const { return mTimeMs - mStartMs; }  // of control time
    uint32_t leftMs() const { return over() ? 0 : kMaxRealMs - mRealMs; }
    const Totals& totals() const { return mTotals; }

   private:
    static uint32_t min(uint32_t a, uint32_t b) { return a < b ? a : b; }

    uint32_t mFactor = 0;
    bool mRan = false;
    uint32_t mLastMs = 0;  // real
    uint32_t mRealMs = 0;  // since the start
    uint32_t mStartMs = 0;
    uint32_t mTimeMs = 0;  // control
    uint32_t mOwedMs = 0;
    bool mMister = false;
    bool mFresh = false;
    Totals mTotals;
};
