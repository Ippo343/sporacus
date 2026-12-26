#pragma once

// The one Telegram chat: its token, connecting it, and what to ask of the Bot API next. Pure, and
// for loop() only: next() hands out one job at a time, done() takes what came of it, and in between
// another task may do the blocking part (TelegramWire::exchange). Polling runs while a chat is
// being connected and, unless commands are off, while one is connected.
//
// A command is acknowledged to Telegram before it is carried out, so that no restart or lost reply
// runs it twice; power lost in between loses it. One at a time: the next is not asked for until the
// reply has gone, so what piles up waits at Telegram.
//
// The live status is one message, edited once a minute when there is nothing else to send. It is
// on while its id is known; an edit that fails is dropped, the next one carries the newer text.
//
// An alert is marked as sent only once Telegram has confirmed it, so one whose reply is lost is
// sent again: twice rather than never.

#include <cstdint>
#include <cstring>
#include <initializer_list>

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
    static constexpr uint32_t kLateS = 120;       // a command older than this is not carried out
    static constexpr uint32_t kReplyMs = 120000;  // nor is its reply sent any later
    static constexpr uint32_t kPaceMs = 1000;     // between polls, however soon one returns
    static constexpr uint32_t kRepliesPerMinute = 12;  // Telegram allows 20 with the alerts
    static constexpr uint32_t kLateToldMs = 600000;
    static constexpr uint32_t kLiveMs = 60000;  // between edits of the live status

    // What somebody in the connected chat sent with a slash in front.
    struct Command
    {
        char line[TelegramWire::kLineSize];  // without the slash and "@thisbot"
        char who[kWhoSize];
        int64_t date;
        bool named;  // to this bot by name, or in private
        bool cut;    // longer than what is kept
        bool late;
        bool liveOn;  // a live status is running
        // What the answer asks for. Start: the reply becomes the live status.
        enum class Live : uint8_t
        {
            Keep,
            Start,
            Stop,
        } live;
    };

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
        if (std::strncmp(mConfig.token, token, id + 1) != 0) mConfig.chat = mConfig.live = 0;
        std::memset(mConfig.token, 0, sizeof(mConfig.token));
        std::strcpy(mConfig.token, token);
        std::memset(mConfig.bot, 0, sizeof(mConfig.bot));
        fresh();
        return nullptr;
    }

    // Whether the connected chat may command the box.
    void setCommands(bool on)
    {
        if (mConfig.commands == on) return;
        mConfig.commands = on;
        if (!on) mConfig.live = 0;  // nobody could stop it
        mDirty = true;
        mStage = Stage::Idle;
        mMenuSent = false;
        mPollWait.stop();
    }
    bool commands() const { return mConfig.commands; }

    // Forgets the token and the chat.
    void off()
    {
        const bool commands = mConfig.commands;
        mConfig = Config();
        mConfig.commands = commands;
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
        mPollWait.stop();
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
    // `answer(command, part, text)` carries a command out at part 0 and writes the reply's
    // messages, one a part; false once there is nothing more to say. `status(text)` writes the
    // live status as it is now.
    template <typename Answer, typename Status>
    bool next(uint32_t nowMs, bool online, uint32_t unixS, const AlertText::Facts& facts,
              TelegramWire::Job& job, Answer&& answer, Status&& status)
    {
        if ((online && !mOnline) || (unixS != 0 && mUnixS == 0))
        {
            mWait.stop();  // what failed without them says nothing now
            mPollWait.stop();
            mFails = mPollFails = 0;
        }
        mOnline = online;
        mUnixS = unixS;
        for (Countdown* c : {&mWait, &mLimit, &mGap, &mRefusedTime, &mCodeTime, &mPollWait, &mPace,
                             &mReplyTime, &mLateTold, &mWindow, &mLive})
            c->update(nowMs);
        if (mStage == Stage::Answering) compose(nowMs, answer);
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
        else if (mStage == Stage::Acking)
        {
            if (mPollWait.running()) return false;
            job.kind = TelegramWire::Job::Kind::Poll;
        }
        else if (mStage == Stage::Answering)
        {
            if (mConfig.chat == 0 || mGap.running() || mRefusedTime.running()) return false;
            job.kind = TelegramWire::Job::Kind::Send;
            mSending = Sending::Reply;
            job.silent = mCommand.live == Command::Live::Start;
            std::memcpy(job.text, mReply, sizeof(job.text));
        }
        else if (editDue())
        {
            job.kind = TelegramWire::Job::Kind::Edit;
            job.messageId = mConfig.live;
            Explain::Text out(job.text);
            status(out);
            mLive.start(nowMs, kLiveMs);
        }
        else if (code(nowMs) != nullptr || mConfirm)
        {
            if (mPollWait.running()) return false;
            job.kind = TelegramWire::Job::Kind::Poll;
            job.waitS = code(nowMs) != nullptr ? kPollS : 0;
        }
        else if (mConfig.commands && mConfig.chat != 0)
        {
            AlertMessage waiting;
            if (!mMenuSent) job.kind = TelegramWire::Job::Kind::Menu;
            // Not a long poll just before something is to be sent, nor past the reply budget.
            else if (mPollWait.running() || mPace.running() ||
                     (mWindow.running() && mReplies >= kRepliesPerMinute) ||
                     (mGap.running() && (mGreet || mTest || facts.alerts.next(waiting))))
                return false;
            else
            {
                job.kind = TelegramWire::Job::Kind::Poll;
                job.waitS = kPollS;
            }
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
            // A long poll that fails holds back only the polls: alerts can still go.
            if (mKind == Kind::Poll)
                mPollWait.start(nowMs, backOffMs(mPollFails));
            else if (mKind != Kind::Edit)
                backOff(nowMs);
            return;
        }
        mStatus = r.status;
        if (mKind == Kind::Menu && r.status != 429) mMenuSent = true;  // once, whatever it says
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
            if (mKind == Kind::Edit)
            {
                if (r.migrateTo != 0)
                    moveTo(r.migrateTo);
                else if (!r.notModified && (r.status == 400 || r.status == 403))
                    setLive(0);  // deleted, too old, or not ours to edit
            }
            else if (mKind == Kind::Send && r.migrateTo != 0)  // the group became a supergroup
            {
                moveTo(r.migrateTo);
            }
            else if (mKind == Kind::Send && mSending == Sending::Reply && r.status == 400)
            {
                mStage = Stage::Idle;  // Telegram will not take this text
            }
            else if (mKind == Kind::Send && (r.status == 400 || r.status == 403))
            {
                mRefused = true;
                mRefusedTime.start(nowMs, kRefusedMs);
                if (mSending == Sending::Reply) mStage = Stage::Idle;
            }
            else if (mKind == Kind::Poll)
            {
                // Holds back only the polls: alerts can still go.
                mProblem = State::Unreachable;
                mPollWait.start(nowMs, backOffMs(mPollFails));
            }
            else if (mKind != Kind::Menu)
            {
                mProblem = State::Unreachable;
                backOff(nowMs);
            }
            return;
        }
        mProblem = State::Off;
        // Polls and edits succeeding say nothing about sending.
        if (mKind != Kind::Poll && mKind != Kind::Edit) mFails = 0;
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
            if (mSending == Sending::Reply)
            {
                if (mCommand.live == Command::Live::Start && mConfig.commands)
                {
                    setLive(r.messageId);
                    mLive.start(nowMs, kLiveMs);
                }
                if (!mWindow.running())
                {
                    mWindow.start(nowMs, 60000);
                    mReplies = 0;
                }
                ++mReplies;
                mReady = false;
                ++mPart;
            }
        }
        else if (mKind == Kind::Poll)
        {
            mConfirm = false;
            mPollFails = 0;
            if (mStage == Stage::Acking)  // what it brought is asked for again later
                mStage = Stage::Answering;
            else if (r.hasUpdate)
            {
                mOffset = r.update.id + 1;
                if (received(r.update, nowMs))
                {
                    alerts.forget();
                    mStage = Stage::Idle;
                    mMenuSent = false;
                }
            }
            else
                mPace.start(nowMs, kPaceMs);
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
    bool live() const { return mConfig.live != 0; }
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
        mConfig.chat = get64(data);
        std::memcpy(mConfig.token, data + 8, sizeof(mConfig.token) - 1);
        std::memcpy(mConfig.bot, data + 8 + sizeof(mConfig.token), sizeof(mConfig.bot) - 1);
        mConfig.commands = size <= kBytes || data[kBytes] != 0;
        mConfig.live = size >= kSaved ? get64(data + kBytes + 1) : 0;
        return true;
    }
    bool dirty() const { return mDirty; }
    // Writes what has changed. False if that failed; it is still dirty.
    bool save(Store& store)
    {
        if (!mDirty) return true;
        uint8_t data[kSaved];
        data[kBytes] = mConfig.commands ? 1 : 0;
        put64(data, mConfig.chat);
        put64(data + kBytes + 1, mConfig.live);
        std::memcpy(data + 8, mConfig.token, sizeof(mConfig.token));
        std::memcpy(data + 8 + sizeof(mConfig.token), mConfig.bot, sizeof(mConfig.bot));
        if (!mRecord.save(store, data, sizeof(data))) return false;
        mDirty = false;
        return true;
    }

   private:
    struct Config
    {
        char token[TelegramWire::kTokenSize] = {};
        char bot[TelegramWire::kBotSize] = {};
        int64_t chat = 0;
        bool commands = true;
        int64_t live = 0;  // the live status message; 0: off
    };
    static constexpr uint32_t kBytes = 8 + TelegramWire::kTokenSize + TelegramWire::kBotSize;
    // Then, as added: whether commands are on, and the live status message.
    static constexpr uint32_t kSaved = kBytes + 1 + 8;

    enum class Sending : uint8_t
    {
        Greeting,
        Test,
        Alert,
        Reply,
    };
    enum class Stage : uint8_t
    {
        Idle,
        Acking,     // the command is held until Telegram knows it has arrived
        Answering,  // carried out, or about to be
    };

    static int64_t get64(const uint8_t* from)
    {
        return static_cast<int64_t>(get32(from) | (static_cast<uint64_t>(get32(from + 4)) << 32));
    }
    static void put64(uint8_t* to, int64_t value)
    {
        put32(to, static_cast<uint32_t>(value));
        put32(to + 4, static_cast<uint32_t>(static_cast<uint64_t>(value) >> 32));
    }

    void setLive(int64_t message)
    {
        if (mConfig.live == message) return;
        mConfig.live = message;
        mDirty = true;
    }

    // next() asks only after message(): what holds that one back holds the edit back too.
    bool editDue() const
    {
        return mConfig.live != 0 && mConfig.chat != 0 && !mLive.running() && !mGap.running() &&
               !mRefusedTime.running();
    }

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
        mStage = Stage::Idle;
        mMenuSent = false;
        mPollFails = mReplies = 0;
        for (Countdown* c : {&mWait, &mLimit, &mRefusedTime, &mCodeTime, &mPollWait, &mPace,
                             &mLateTold, &mWindow, &mLive})
            c->stop();
    }

    void moveTo(int64_t chat)
    {
        mConfig.chat = chat;
        mConfig.live = 0;  // its message stays behind in the old chat
        mRefused = false;
        mDirty = true;
    }

    static uint32_t backOffMs(uint32_t& fails)
    {
        const uint32_t ms = kRetryMs << (fails < 6 ? fails : 6);
        if (fails < 6) ++fails;
        return ms < kMaxRetryMs ? ms : kMaxRetryMs;
    }
    void backOff(uint32_t nowMs) { mWait.start(nowMs, backOffMs(mFails)); }

    // The next message of the reply, if it is not there yet.
    template <typename Answer>
    void compose(uint32_t nowMs, Answer& answer)
    {
        if (mReady)
        {
            if (mReplyTime.running()) return;
            mStage = Stage::Idle;  // too old to be of use
            mFails = 0;            // nor is its back-off
            return;
        }
        if (mUnixS == 0) return;
        if (mPart == 0) mCommand.late = static_cast<int64_t>(mUnixS) - mCommand.date > kLateS;
        Explain::Text out(mReply);
        if (mPart == 0) mCommand.liveOn = live();
        // One notice for a whole backlog.
        if ((mCommand.late && mLateTold.running()) || !answer(mCommand, mPart, out))
        {
            mStage = Stage::Idle;
            return;
        }
        if (mCommand.late) mLateTold.start(nowMs, kLateToldMs);
        if (mCommand.live != Command::Live::Keep) setLive(0);  // the old one is left as it is
        mReady = true;
        mReplyTime.start(nowMs, kReplyMs);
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

    // Everyone but a holder of the code and the connected chat is ignored without an answer.
    // True if another chat was connected.
    bool received(const TelegramWire::Update& u, uint32_t nowMs)
    {
        if (u.chat == 0) return false;
        if (u.chat == mConfig.chat && u.migrateTo != 0)
        {
            moveTo(u.migrateTo);
            return false;
        }
        const char* word = code(nowMs) != nullptr ? connectArgument(u.text) : nullptr;
        if (word == nullptr)
        {
            hold(u);
            return false;
        }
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
        if (other) mConfig.live = 0;
        mRefused = false;
        mRefusedTime.stop();
        mGreet = mConfirm = mDirty = true;
        return other;
    }

    // Keeps a command of a member's own writing, to be carried out once acknowledged.
    void hold(const TelegramWire::Update& u)
    {
        if (!mConfig.commands || u.chat != mConfig.chat || u.forwarded) return;
        // An anonymous admin writes as the group, through a bot of Telegram's.
        const bool anonymous = u.senderChat == u.chat;
        if (!anonymous && (u.senderChat != 0 || u.fromBot)) return;
        const char* text = u.text;
        if (*text++ != '/') return;
        Command c{};
        uint32_t length = 0;
        for (; (*text | 0x20) >= 'a' && (*text | 0x20) <= 'z' && length + 1 < sizeof(c.line);
             ++text)
            c.line[length++] = *text;
        if (length == 0) return;
        c.named = u.chat > 0;
        if (*text == '@')
        {
            ++text;
            if (!skipBot(text)) return;
            c.named = true;
        }
        if (*text != ' ' && *text != '\0') return;
        if (std::strcmp(c.line, "connect") == 0) return;
        snprintf(c.line + length, sizeof(c.line) - length, "%s", text);
        TelegramWire::cleanName(anonymous ? "an admin" : u.who, c.who, sizeof(c.who));
        c.date = u.date;
        c.cut = u.textCut || length + std::strlen(text) >= sizeof(c.line);
        mCommand = c;
        mStage = Stage::Acking;
        mPart = 0;
        mReady = false;
        mRefused = false;  // it is evidently back in the chat
        mRefusedTime.stop();
    }

    // Past this bot's name, if that is what is there.
    bool skipBot(const char*& text) const
    {
        for (const char* name = mConfig.bot; *name != '\0'; ++name, ++text)
            if ((*name | 0x20) != (*text | 0x20)) return false;
        return *text == ' ' || *text == '\0';
    }

    // What follows "/connect " or "/connect@<this bot> ", else nullptr.
    const char* connectArgument(const char* text) const
    {
        if (std::strncmp(text, "/connect", 8) != 0) return nullptr;
        text += 8;
        if (*text == '@' && !skipBot(++text)) return nullptr;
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
    Countdown mPollWait;  // after a poll Telegram refused
    Countdown mPace;
    Countdown mReplyTime;
    Countdown mLateTold;
    Countdown mWindow;  // of the reply budget
    Countdown mLive;    // until the next edit
    Command mCommand{};
    uint32_t mPart = 0;
    uint32_t mReplies = 0;
    uint32_t mPollFails = 0;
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
    bool mReady = false;    // mReply holds a message still to be sent
    bool mMenuSent = false;
    Stage mStage = Stage::Idle;
    char mReply[TelegramWire::kTextSize] = {};
};
