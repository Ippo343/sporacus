#pragma once

// The one Telegram chat: its token, connecting it, and what to ask of the Bot API next. Pure, and
// for loop() only: next() hands out one job at a time, done() takes what came of it, and in between
// another task may do the blocking part (TelegramWire::exchange). Polling runs only while a chat is
// being connected.
//
// An alert is marked as sent only once Telegram has confirmed it, so one whose reply is lost is
// sent again: twice rather than never.

#include <cstdint>
#include <cstring>

#include "alert-text.h"
#include "control.h"
#include "saved-record.h"
#include "telegram-wire.h"

class Telegram
{
   public:
    static constexpr uint32_t kCodeMs = 600000;
    static constexpr uint32_t kAttempts = 5;
    static constexpr uint32_t kPollS = 10;    // also the most a message waits behind a poll
    static constexpr uint32_t kGapMs = 3000;  // Telegram allows a group 20 messages a minute
    static constexpr uint32_t kRetryMs = 5000;
    static constexpr uint32_t kMaxRetryMs = 300000;
    static constexpr uint32_t kRefusedMs = 600000;

    enum class State : uint8_t
    {
        Off,
        TokenRejected,
        NoWifi,
        NoClock,  // a certificate cannot be judged without one
        CertificateDate,
        RateLimited,
        Unreachable,
        ChatRefused,  // the bot was removed, or may not write
        NoChat,
        Connected,
    };

    // A token from @BotFather: replaces the one there is. Never given back. Why not, or nullptr.
    const char* setToken(const char* token)
    {
        uint32_t id = 0;
        while (token[id] >= '0' && token[id] <= '9') ++id;
        uint32_t rest = 0;
        if (id > 0 && token[id] == ':')
            while (tokenChar(token[id + 1 + rest])) ++rest;
        if (rest < 30 || token[id + 1 + rest] != '\0' || id + 1 + rest >= TelegramWire::kTokenSize)
            return "not a bot token";
        // A new token for the same bot keeps the chat.
        if (std::strncmp(mConfig.token, token, id + 1) != 0) mConfig.chat = 0;
        std::memset(mConfig.token, 0, sizeof(mConfig.token));
        std::strcpy(mConfig.token, token);
        std::memset(mConfig.bot, 0, sizeof(mConfig.bot));
        fresh();
        return nullptr;
    }

    // Forgets the token and the chat.
    void off()
    {
        mConfig = Config();
        fresh();
    }

    // A code to be sent as "/connect <code>" in the chat that is wanted.
    const char* startCode(uint32_t random, uint32_t nowMs)
    {
        if (!configured()) return "no token";
        if (mRejected) return "token rejected";
        snprintf(mCode, sizeof(mCode), "%06" PRIu32, random % 1000000);
        mAttemptsLeft = kAttempts;
        mCodeTime.start(nowMs, kCodeMs);
        mWait.stop();
        return nullptr;
    }
    // nullptr if none is on.
    const char* code(uint32_t nowMs) const
    {
        return mCodeTime.leftMs(nowMs) > 0 && mAttemptsLeft > 0 ? mCode : nullptr;
    }
    uint32_t codeLeftMs(uint32_t nowMs) const
    {
        return code(nowMs) != nullptr ? mCodeTime.leftMs(nowMs) : 0;
    }

    const char* test()
    {
        if (mConfig.chat == 0) return "no chat connected";
        mTest = true;
        mWait.stop();
        mRefusedTime.stop();
        return nullptr;
    }

    // The next thing to do over the network, if any. unixS is 0 while unknown.
    bool next(uint32_t nowMs, bool online, uint32_t unixS, const AlertText::Facts& facts,
              TelegramWire::Job& job)
    {
        if ((online && !mOnline) || (unixS != 0 && mUnixS == 0))
        {
            mWait.stop();  // what failed without them says nothing now
            mFails = 0;
        }
        mOnline = online;
        mUnixS = unixS;
        for (Countdown* c : {&mWait, &mLimit, &mGap, &mRefusedTime, &mCodeTime}) c->update(nowMs);
        if (mBusy || !configured() || mRejected || !online || unixS == 0 || mWait.running() ||
            mLimit.running())
            return false;

        job = TelegramWire::Job();
        job.epoch = mEpoch;
        std::strcpy(job.token, mConfig.token);
        job.chat = mConfig.chat;
        job.offset = mOffset;
        job.unixS = unixS;
        if (mConfig.bot[0] == '\0')
            job.kind = TelegramWire::Job::Kind::GetMe;
        else if (message(facts, job))
            job.kind = TelegramWire::Job::Kind::Send;
        else if (code(nowMs) != nullptr || mConfirm)
        {
            job.kind = TelegramWire::Job::Kind::Poll;
            job.waitS = code(nowMs) != nullptr ? kPollS : 0;
        }
        else
        {
            mProblem = State::Off;  // nothing left that could show it is over
            return false;
        }
        mKind = job.kind;
        mBusy = true;
        return true;
    }

    // What came of the job next() gave out.
    void done(const TelegramWire::Result& r, uint32_t nowMs, Alerts& alerts)
    {
        using Net = TelegramWire::Result::Net;
        using Kind = TelegramWire::Job::Kind;
        mBusy = false;
        mCodeTime.update(nowMs);
        if (r.epoch != mEpoch) return;  // for a token or chat that has gone
        if (r.net != Net::Replied)
        {
            mProblem = r.net == Net::BadDate ? State::CertificateDate : State::Unreachable;
            backOff(nowMs);
            return;
        }
        mStatus = r.status;
        if (r.status == 401 || r.status == 404)
        {
            mRejected = true;
            return;
        }
        if (r.status == 429 || r.retryAfter > 0)
        {
            mProblem = State::RateLimited;
            mLimit.start(nowMs, (r.retryAfter > 0 ? r.retryAfter : 30) * 1000);
            return;
        }
        if (!r.ok || r.status != 200)
        {
            if (mKind == Kind::Send && r.migrateTo != 0)  // the group became a supergroup
            {
                moveTo(r.migrateTo);
            }
            else if (mKind == Kind::Send && (r.status == 400 || r.status == 403))
            {
                mRefused = true;
                mRefusedTime.start(nowMs, kRefusedMs);
            }
            else
            {
                mProblem = State::Unreachable;
                backOff(nowMs);
            }
            return;
        }
        mProblem = State::Off;
        mFails = 0;
        if (mKind == Kind::GetMe)
        {
            std::strcpy(mConfig.bot, r.bot);
            mDirty = true;
        }
        else if (mKind == Kind::Send)
        {
            mRefused = false;
            mGap.start(nowMs, kGapMs);
            if (mSending == Sending::Greeting) mGreet = false;
            if (mSending == Sending::Test) mTest = false;
            if (mSending == Sending::Alert) alerts.sent(mAlert);
        }
        else
        {
            mConfirm = false;
            if (r.hasUpdate)
            {
                mOffset = r.update.id + 1;
                if (received(r.update, nowMs)) alerts.forget();
            }
        }
    }

    State state() const
    {
        if (!configured()) return State::Off;
        if (mRejected) return State::TokenRejected;
        if (!mOnline) return State::NoWifi;
        if (mUnixS == 0) return State::NoClock;
        if (mProblem != State::Off) return mProblem;
        if (mConfig.chat == 0) return State::NoChat;
        return mRefused ? State::ChatRefused : State::Connected;
    }
    bool configured() const { return mConfig.token[0] != '\0'; }
    int64_t chat() const { return mConfig.chat; }
    const char* bot() const { return mConfig.bot; }
    bool testPending() const { return mTest; }
    uint16_t lastStatus() const { return mStatus; }

    // False if something is saved and cannot be read.
    bool load(Store& store)
    {
        uint8_t data[SavedRecord::kMaxPayload];
        uint32_t size = 0;
        bool redundant = false;
        const SavedRecord::Load found = mRecord.load(store, data, size, redundant);
        if (found != SavedRecord::Load::Ok || size < kBytes)
            return found == SavedRecord::Load::Empty;
        mConfig.chat =
            static_cast<int64_t>(get32(data) | (static_cast<uint64_t>(get32(data + 4)) << 32));
        std::memcpy(mConfig.token, data + 8, sizeof(mConfig.token) - 1);
        std::memcpy(mConfig.bot, data + 8 + sizeof(mConfig.token), sizeof(mConfig.bot) - 1);
        return true;
    }
    bool dirty() const { return mDirty; }
    // Writes what has changed. False if that failed; it is still dirty.
    bool save(Store& store)
    {
        if (!mDirty) return true;
        uint8_t data[kBytes];
        put32(data, static_cast<uint32_t>(mConfig.chat));
        put32(data + 4, static_cast<uint32_t>(static_cast<uint64_t>(mConfig.chat) >> 32));
        std::memcpy(data + 8, mConfig.token, sizeof(mConfig.token));
        std::memcpy(data + 8 + sizeof(mConfig.token), mConfig.bot, sizeof(mConfig.bot));
        if (!mRecord.save(store, data, kBytes)) return false;
        mDirty = false;
        return true;
    }

   private:
    struct Config
    {
        char token[TelegramWire::kTokenSize] = {};
        char bot[TelegramWire::kBotSize] = {};
        int64_t chat = 0;
    };
    static constexpr uint32_t kBytes = 8 + TelegramWire::kTokenSize + TelegramWire::kBotSize;

    enum class Sending : uint8_t
    {
        Greeting,
        Test,
        Alert,
    };

    static bool tokenChar(char c)
    {
        return c == '_' || c == '-' || (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
               (c >= 'A' && c <= 'Z');
    }

    // The token changed: nothing learnt or under way holds.
    void fresh()
    {
        ++mEpoch;
        mDirty = true;
        mRejected = mRefused = mGreet = mTest = mConfirm = false;
        mAttemptsLeft = 0;
        mOffset = 0;
        mFails = 0;
        mStatus = 0;
        mProblem = State::Off;
        for (Countdown* c : {&mWait, &mLimit, &mRefusedTime, &mCodeTime}) c->stop();
    }

    void moveTo(int64_t chat)
    {
        mConfig.chat = chat;
        mRefused = false;
        mDirty = true;
    }

    void backOff(uint32_t nowMs)
    {
        const uint32_t ms = kRetryMs << (mFails < 6 ? mFails : 6);
        if (mFails < 6) ++mFails;
        mWait.start(nowMs, ms < kMaxRetryMs ? ms : kMaxRetryMs);
    }

    bool message(const AlertText::Facts& facts, TelegramWire::Job& job)
    {
        if (mConfig.chat == 0 || mGap.running() || mRefusedTime.running()) return false;
        Explain::Text out(job.text);
        if (mGreet)
        {
            mSending = Sending::Greeting;
            out.add("Sporacus: connected. Alerts will come to this chat.");
        }
        else if (mTest)
        {
            mSending = Sending::Test;
            out.add("Sporacus: TEST, nothing is wrong.");
        }
        else if (facts.alerts.next(mAlert))
        {
            mSending = Sending::Alert;
            AlertText::message(facts, mAlert, out);
        }
        else
            return false;
        return true;
    }

    // Everyone but a holder of the code is ignored without an answer. Commands will go here.
    // True if another chat was connected.
    bool received(const TelegramWire::Update& u, uint32_t nowMs)
    {
        if (u.chat == 0) return false;
        if (u.chat == mConfig.chat && u.migrateTo != 0)
        {
            moveTo(u.migrateTo);
            return false;
        }
        if (code(nowMs) == nullptr) return false;
        const char* word = connectArgument(u.text);
        if (word == nullptr) return false;
        // Older than the code: an earlier attempt still waiting at Telegram.
        const int64_t age = static_cast<int64_t>(mUnixS) - u.date;
        if (age > (kCodeMs - mCodeTime.leftMs(nowMs)) / 1000 + 60) return false;
        if (std::strcmp(word, mCode) != 0)
        {
            --mAttemptsLeft;
            return false;
        }
        mAttemptsLeft = 0;
        const bool other = mConfig.chat != u.chat;
        mConfig.chat = u.chat;
        mRefused = false;
        mRefusedTime.stop();
        mGreet = mConfirm = mDirty = true;
        return other;
    }

    // What follows "/connect " or "/connect@<this bot> ", else nullptr.
    const char* connectArgument(const char* text) const
    {
        if (std::strncmp(text, "/connect", 8) != 0) return nullptr;
        text += 8;
        if (*text == '@')
        {
            ++text;
            for (const char* name = mConfig.bot; *name != '\0'; ++name, ++text)
                if ((*name | 0x20) != (*text | 0x20)) return nullptr;
        }
        if (*text != ' ') return nullptr;
        while (*text == ' ') ++text;
        return text;
    }

    Config mConfig;
    SavedRecord mRecord{"tga", "tgb"};
    AlertMessage mAlert;
    Countdown mWait;   // after a failure
    Countdown mLimit;  // Telegram's retry_after, which nothing cuts short
    Countdown mGap;
    Countdown mRefusedTime;
    Countdown mCodeTime;
    int64_t mOffset = 0;
    uint32_t mEpoch = 0;
    uint32_t mFails = 0;
    uint32_t mUnixS = 0;
    uint32_t mAttemptsLeft = 0;
    uint16_t mStatus = 0;
    State mProblem = State::Off;
    TelegramWire::Job::Kind mKind = TelegramWire::Job::Kind::GetMe;
    Sending mSending = Sending::Test;
    char mCode[7] = {};
    bool mDirty = false;
    bool mBusy = false;
    bool mOnline = false;
    bool mRejected = false;
    bool mRefused = false;
    bool mGreet = false;
    bool mTest = false;
    bool mConfirm = false;  // the update that connected is still to be acknowledged
};
