#pragma once

// When to try which saved network, and when our own access point is up.
//
// Without a connection, at start or after losing it: the saved networks at once, then every minute
// for 10 minutes, then every 5 minutes for good, access point or not. A round tries each network
// once, the most recently joined first. While someone is using the setup page over the access
// point, rounds wait until 5 minutes have passed without activity.
//
// The access point is up with nothing saved, after a first round that failed, and after a minute
// without the connection. It goes away only when connected: there is no button to bring it back.
// If the setup page was in use it stays kApGraceMs longer, so that the phone learns the result.

#include <cstdint>

enum class JoinFailure : uint8_t
{
    None,
    NotFound,
    WrongPassword,
    Timeout,
    Other,
};

// An esp_wifi disconnect reason. None for what says nothing about the attempt.
inline JoinFailure joinFailure(uint16_t reason)
{
    switch (reason)
    {
        case 0:
        case 8:  // we left
            return JoinFailure::None;
        case 201:  // no such network
        case 212:  // too weak
            return JoinFailure::NotFound;
        case 14:   // MIC failure
        case 15:   // 4-way handshake timeout
        case 202:  // authentication failed
        case 204:  // handshake timeout
            return JoinFailure::WrongPassword;
        default:
            return JoinFailure::Other;
    }
}

class WifiConnection
{
   public:
    static constexpr uint32_t kFastMs = 60000;
    static constexpr uint32_t kSlowMs = 300000;
    static constexpr uint8_t kFastTries = 10;
    static constexpr uint32_t kJoinMs = 15000;  // one attempt
    static constexpr uint32_t kApAfterMs = 60000;
    static constexpr uint32_t kHoldMs = 300000;
    static constexpr uint32_t kMaxNetworks = 8;
    static constexpr uint32_t kApGraceMs = 30000;

    // What the radio is to do now: leave first, then join.
    struct Step
    {
        bool leave = false;
        int8_t join = -1;
    };

    // The saved list changed: try at once, from the start of the schedule.
    void restart(uint32_t nowMs)
    {
        for (JoinFailure& result : mResults) result = JoinFailure::None;
        if (mOnline) return;
        mAbort = mAbort || mJoining >= 0;
        mJoining = -1;
        schedule(nowMs);
        mUrgent = true;  // whoever added it is waiting
    }

    void portalActivity(uint32_t nowMs)
    {
        mPortal = true;
        mPortalMs = nowMs;
    }

    // Every loop. mayStart false delays a new round, not one that is running.
    Step tick(uint32_t nowMs, uint32_t networks, bool linked, JoinFailure failure, bool mayStart)
    {
        Step step;
        step.leave = mAbort;
        mAbort = false;
        if (!mStarted)
        {
            mStarted = true;
            mLostMs = nowMs;
            schedule(nowMs);
        }
        if (mPortal && nowMs - mPortalMs >= kHoldMs) mPortal = false;
        if (linked)
        {
            if (!mOnline)
            {
                mOnline = mEverOnline = true;
                mAp = mAp && mPortal;
                mOnlineMs = nowMs;
                mPortal = false;
                mJoined = mJoining;
                mJoining = -1;
                for (JoinFailure& result : mResults) result = JoinFailure::None;
            }
            if (mAp && nowMs - mOnlineMs >= kApGraceMs) mAp = false;
            return step;
        }
        if (mOnline)
        {
            mOnline = false;
            mLostMs = nowMs;
            schedule(nowMs);
        }
        if (networks == 0 || nowMs - mLostMs >= kApAfterMs) mAp = true;
        if (networks == 0) return step;
        const bool held = this->held();

        if (mJoining >= 0)
        {
            if (failure == JoinFailure::None && nowMs - mJoinMs < kJoinMs) return step;
            mResults[mJoining] = failure == JoinFailure::None ? JoinFailure::Timeout : failure;
            step.leave = true;
            const uint32_t next = static_cast<uint32_t>(mJoining) + 1;
            mJoining = -1;
            if (next >= networks) { mAp = mAp || !mEverOnline; }
            else if (held)
                mNextMs = nowMs;  // a new round once no longer held
            else
                join(step, next, nowMs);
            return step;
        }

        if (static_cast<int32_t>(nowMs - mNextMs) < 0 || !mayStart || (held && !mUrgent))
            return step;
        mUrgent = false;
        do {
            mNextMs += mSlot < kFastTries ? kFastMs : kSlowMs;
            if (mSlot < kFastTries) ++mSlot;
        } while (static_cast<int32_t>(nowMs - mNextMs) >= 0);
        join(step, 0, nowMs);
        return step;
    }

    bool accessPoint() const { return mAp; }
    bool online() const { return mOnline; }
    // Rounds are waiting for the setup page to be left alone.
    bool held() const { return mAp && mPortal; }
    int8_t joining() const { return mJoining; }
    // The index that was joined to get online, or -1.
    int8_t joined() const { return mJoined; }
    JoinFailure result(uint32_t index) const { return mResults[index]; }
    // 0 while online, joining or due.
    uint32_t nextInMs(uint32_t nowMs) const
    {
        const int32_t left = static_cast<int32_t>(mNextMs - nowMs);
        return mOnline || mJoining >= 0 || left < 0 ? 0 : static_cast<uint32_t>(left);
    }

   private:
    void schedule(uint32_t nowMs)
    {
        mNextMs = nowMs;
        mSlot = 0;
    }

    void join(Step& step, uint32_t index, uint32_t nowMs)
    {
        step.join = mJoining = static_cast<int8_t>(index);
        mJoinMs = nowMs;
    }

    bool mStarted = false;
    bool mOnline = false;
    bool mEverOnline = false;
    bool mAp = false;
    bool mAbort = false;
    bool mUrgent = false;
    bool mPortal = false;
    int8_t mJoining = -1;
    int8_t mJoined = -1;
    uint8_t mSlot = 0;
    uint32_t mNextMs = 0;
    uint32_t mJoinMs = 0;
    uint32_t mLostMs = 0;
    uint32_t mPortalMs = 0;
    uint32_t mOnlineMs = 0;
    JoinFailure mResults[kMaxNetworks] = {};
};
