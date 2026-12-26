#pragma once

// PLAN.md "Sensor failure": how much it misted while it could measure, to repeat blind. Pure.
//
// The last 24 hours of usable time, in hourly buckets: time that is not usable does not move them,
// so they stay as they are through a failure however long, and a partly usable hour counts in
// proportion.

#include <cstdint>

class MistLearner
{
   public:
    static constexpr uint32_t kBuckets = 24;
    static constexpr uint32_t kHourMs = 3600000;
    static constexpr uint32_t kEnoughS = 6 * 3600;  // fewer: nothing is learned yet

    // Every loop. `counts` and `mister` hold from now until the next call.
    void update(uint32_t nowMs, bool counts, bool mister)
    {
        if (mCounts) add(nowMs - mLastMs, mMister);
        mLastMs = nowMs;
        mCounts = counts;
        mMister = mister;
    }

    uint32_t usableS() const { return total(&Bucket::usableMs) / 1000; }
    uint32_t mistS() const { return total(&Bucket::mistMs) / 1000; }

    // Between blind pulses that mist as much as was learned, unbounded. 0: not enough to go by.
    uint32_t intervalMs(uint32_t pulseMs) const
    {
        const uint32_t usableMs = total(&Bucket::usableMs);
        const uint32_t mistMs = total(&Bucket::mistMs);
        if (usableMs / 1000 < kEnoughS) return 0;
        if (mistMs == 0) return UINT32_MAX;
        const uint64_t ms = static_cast<uint64_t>(pulseMs) * usableMs / mistMs;
        return ms < UINT32_MAX ? static_cast<uint32_t>(ms) : UINT32_MAX;
    }

    // True once for every hour of usable time, to save the totals.
    bool hourDone()
    {
        if (mUnsavedMs < kHourMs) return false;
        mUnsavedMs %= kHourMs;
        return true;
    }

    void clear() { *this = MistLearner(); }

    // Saved totals, spread evenly over the hours. False, and empty, if they cannot be true.
    bool restore(uint32_t mistS, uint32_t usableS)
    {
        clear();
        if (usableS > kBuckets * (kHourMs / 1000) || mistS > usableS) return false;
        uint64_t leftMs = usableS * 1000ULL;
        for (mHead = 0; leftMs > 0; ++mHead)
        {
            Bucket& b = mBuckets[mHead];
            b.usableMs = leftMs < kHourMs ? static_cast<uint32_t>(leftMs) : kHourMs;
            b.mistMs = static_cast<uint32_t>(static_cast<uint64_t>(mistS) * b.usableMs / usableS);
            leftMs -= b.usableMs;
        }
        if (mHead > 0) --mHead;
        return true;
    }

   private:
    struct Bucket
    {
        uint32_t usableMs = 0;
        uint32_t mistMs = 0;
    };

    void add(uint32_t ms, bool mister)
    {
        mUnsavedMs += ms;
        while (ms > 0)
        {
            if (mBuckets[mHead].usableMs == kHourMs)
            {
                mHead = (mHead + 1) % kBuckets;
                mBuckets[mHead] = Bucket();
            }
            Bucket& b = mBuckets[mHead];
            const uint32_t take = ms < kHourMs - b.usableMs ? ms : kHourMs - b.usableMs;
            b.usableMs += take;
            if (mister) b.mistMs += take;
            ms -= take;
        }
    }

    uint32_t total(uint32_t Bucket::*field) const
    {
        uint32_t sum = 0;
        for (const Bucket& b : mBuckets) sum += b.*field;
        return sum;
    }

    Bucket mBuckets[kBuckets];
    uint32_t mHead = 0;
    uint32_t mLastMs = 0;
    uint32_t mUnsavedMs = 0;
    bool mCounts = false;
    bool mMister = false;
};
