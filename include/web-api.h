#pragma once

// The web app's commands, one JSON message in and one out (docs/web-api.md). The same code serves
// the board and the development server. Only loop() calls it, so it may touch Control, the network,
// Telegram and the settings; what it needs of the history it takes without waiting. A password or
// token goes in here and on to whoever keeps it: no reply holds one.

#include <cinttypes>
#include <cstdint>
#include <cstring>
#include <optional>

#include "web-data.h"
#include "web-request.h"

class WebApi
{
   public:
    static constexpr uint32_t kMessageSize = 1024;  // of a command, with its end
    static constexpr uint32_t kReplySize = 4096;
    static constexpr uint32_t kMaxPoints = 600;       // of one history request
    static constexpr uint32_t kPagePoints = 100;      // in one reply
    static constexpr uint32_t kPageEvents = 20;       // in one reply
    static constexpr uint32_t kEntriesPerStep = 128;  // of a history read, per work()
    static constexpr uint32_t kJobMs = 10000;

    struct Env
    {
        Control& control;
        NetCore& net;
        Telegram* telegram;
        GrowLifecycle& grows;
        HistoryPort& history;
        WiringStore& wiring;
    };

    struct Now
    {
        uint32_t nowMs = 0;
        uint32_t random = 0;  // for a Telegram code
        GrowLifecycle::Now grow;
    };

    enum class Action : uint8_t
    {
        None,
        Restart,  // after the reply is sent
    };

    explicit WebApi(const Env& env) : mEnv(env) {}

    // A history or events request is being read: handle() nothing until work() has answered it.
    bool busy() const { return mJob.kind != Kind::None; }
    const char* reply() const { return busy() ? "" : mReply; }

    // Call at most once a loop (and not in a pass that took a console command): Control::author
    // names one change, until the recorder has seen it.
    // Takes one message, cutting it up. reply() is then the answer, or empty while busy().
    Action handle(uint32_t client, char* message, const Now& now)
    {
        mNow = now;
        mAction = Action::None;
        mClient = client;
        WebRequest request;
        mId = 0;
        mHasId = false;
        if (!request.parse(message))
        {
            fail("not a command");
            return mAction;
        }
        mHasId = request.number("id", mId);
        const char* command = request.text("cmd");
        const char* error = "unknown command";
        begin(true);
        if (command != nullptr) error = run(command, request);
        if (!busy()) finish(error);
        return mAction;
    }

    // Reads a slice of the history for the request under way. True when reply() is for `client`.
    bool work(const Now& now, uint32_t& client)
    {
        if (!busy()) return false;
        mNow = now;
        client = mClient;
        if (now.nowMs - mJob.startMs >= kJobMs)
        {
            end();
            begin(false);
            finish("history is busy, try again");
            return true;
        }
        History* const history = mEnv.history.acquire();
        if (history == nullptr) return false;
        const bool done = mJob.kind == Kind::Points ? stepPoints(*history) : stepEvents(*history);
        mEnv.history.release();
        return done;
    }

    uint32_t client() const { return mClient; }  // of the request under way

    // The client has gone: nobody waits for its answer.
    void gone(uint32_t client)
    {
        if (busy() && client == mClient) end();
    }

   private:
    enum class Kind : uint8_t
    {
        None,
        Points,
        Events,
    };

    struct Bucket
    {
        bool any = false;
        uint32_t boot = 0;
        uint32_t index = 0;
        uint32_t unixS = 0;
        uint32_t uptimeS = 0;
        uint32_t valid = 0;  // records with a reading
        uint32_t flags = 0;
        int32_t temperatureMin = 0;
        int32_t temperatureSum = 0;
        int32_t temperatureMax = 0;
        uint32_t humidityMin = 0;
        uint32_t humiditySum = 0;
        uint32_t humidityMax = 0;
        uint32_t fansS = 0;
        uint32_t misterS = 0;
    };

    struct Kept
    {
        EventEntry entry;
        uint32_t slot;  // where reading it began
    };

    struct Job
    {
        Kind kind = Kind::None;
        uint32_t startMs = 0;
        // Points.
        Tier tier = Tier::Fine;
        std::optional<HistoryReader> reader;
        uint32_t width = 1;
        uint32_t from = 0;  // unix; 0: by uptime
        uint32_t to = 0;
        uint32_t upFrom = 0;
        bool thisBoot = false;  // of this boot, without a clock
        bool started = false;
        uint32_t points = 0;
        Bucket bucket;
        // Events.
        std::optional<EventReader> events;
        uint8_t filter = 0;
        uint32_t seq = 0;    // the sector being read
        uint32_t limit = 0;  // up to this slot of it
        uint32_t found = 0;  // in it; the last kPageEvents of them are kept
    };

    void begin(bool ok)
    {
        mOut.clear();
        mOut.add("{\"type\":\"reply\"");
        if (mHasId) mOut.add(",\"id\":%" PRIu32, mId);
        mOut.add(",\"ok\":%s", WebJson::boolean(ok));
    }
    void fail(const char* error)
    {
        begin(false);
        finish(error);
    }
    void finish(const char* error)
    {
        if (error == nullptr)
        {
            mOut.add("}");
            if (!mOut.overflow()) return;
            error = "reply too long";
        }
        begin(false);
        WebJson::text(mOut, "error", error);
        mOut.add("}");
    }

    static bool is(const char* a, const char* b) { return std::strcmp(a, b) == 0; }

    const char* run(const char* cmd, const WebRequest& r)
    {
        Control& control = mEnv.control;
        for (const char* key :
             {"text", "note", "next", "tier", "filter", "before", "part", "sensor", "relay_on"})
            if (r.has(key) && r.text(key) == nullptr) return "that field must be text";
        // Reads.
        if (is(cmd, "settings"))
        {
            uint32_t from = 0;
            if (!optional(r, "from", from)) return kNumber;
            return WebData::settings(control.settings, from, mOut);
        }
        if (is(cmd, "rules"))
        {
            uint32_t section = 0;
            if (!optional(r, "section", section)) return kNumber;
            return WebData::rules(Console::detail::facts(control, &mEnv.net), section, mOut);
        }
        if (is(cmd, "wifi")) return WebData::wifi(mEnv.net, mOut);
        if (is(cmd, "wiring"))
        {
            WiringSetup::describe(mEnv.wiring, mOut);
            return nullptr;
        }
        if (is(cmd, "diary"))
        {
            uint32_t after = 0;
            if (!optional(r, "after", after)) return kNumber;
            return stored(
                [&](GrowStore& store) {
                    return WebData::diary(store, after, control.growInfo.startUnix, mNow.grow.unixS,
                                          mOut);
                });
        }
        if (is(cmd, "reports"))
            return stored([&](GrowStore& store) { return WebData::reports(store, mOut); });
        if (is(cmd, "report"))
        {
            uint32_t n = 0;
            uint32_t from = 0;
            const char* part = r.text("part");
            if (!r.number("n", n)) return "which report: n";
            if (!optional(r, "from", from)) return kNumber;
            return stored(
                [&](GrowStore& store) {
                    return WebData::report(store, n, part == nullptr ? "summary" : part, from,
                                           mOut);
                });
        }
        if (is(cmd, "history")) return history(r);
        if (is(cmd, "events")) return events(r);
        return change(cmd, r);
    }

    const char* change(const char* cmd, const WebRequest& r)
    {
        Control& control = mEnv.control;
        NetCore& net = mEnv.net;
        if (control.fast.on() && !is(cmd, "restart"))
            return "test on a fast clock: nothing can be changed until it restarts";
        if (is(cmd, "set")) return set(r);
        if (is(cmd, "override")) return overrideOutput(r);
        if (is(cmd, "refilled")) return control.refilled();
        if (is(cmd, "factory_reset"))
        {
            const char* confirm = r.text("confirm");
            if (confirm == nullptr || !is(confirm, "RESET")) return "confirm must be \"RESET\"";
            control.resetSettings();
            control.author.note(SettingSource::Web, true, 0, 0, "");
            return nullptr;
        }
        if (is(cmd, "restart"))
        {
            if (!r.isTrue("confirm")) return kConfirm;
            mAction = Action::Restart;
            return nullptr;
        }
        if (is(cmd, "wiring_set")) return wiringSet(r);

        // The grow.
        if (is(cmd, "grow_start"))
        {
            const char* name = r.text("name");
            if (name == nullptr || *name == '\0') return "name must be 1 to 32 characters";
            return mEnv.grows.start(name);
        }
        if (is(cmd, "grow_abandon"))
        {
            if (!r.isTrue("confirm")) return kConfirm;
            if (!control.grow) return "no grow is on";
            return mEnv.grows.stop(true);
        }
        if (is(cmd, "grow_finish"))
        {
            if (!r.isTrue("confirm")) return kConfirm;
            const char* note = r.text("note");
            return mEnv.grows.finish(note == nullptr ? "" : note, r.isTrue("replace"), mNow.grow);
        }
        if (is(cmd, "note_add")) return diaryEdit(r, DiaryOp::Kind::Add, DiaryType::Note);
        if (is(cmd, "note_set")) return diaryEdit(r, DiaryOp::Kind::Edit, DiaryType::Note);
        if (is(cmd, "picking_add")) return diaryEdit(r, DiaryOp::Kind::Add, DiaryType::Picking);
        if (is(cmd, "picking_set")) return diaryEdit(r, DiaryOp::Kind::Edit, DiaryType::Picking);
        if (is(cmd, "diary_delete"))
        {
            if (!r.isTrue("confirm")) return kConfirm;
            return diaryEdit(r, DiaryOp::Kind::Remove, DiaryType::Note);
        }
        if (is(cmd, "report_delete"))
        {
            uint32_t n = 0;
            if (!r.number("n", n)) return "which report: n";
            if (!r.isTrue("confirm")) return kConfirm;
            if (mEnv.grows.finishing()) return "the grow is being finished";
            return stored([&](GrowStore& store) { return store.remove(n); });
        }

        // The network and the clock.
        if (is(cmd, "wifi_scan"))
        {
            net.startScan();
            return nullptr;
        }
        if (is(cmd, "wifi_add"))
        {
            const char* ssid = r.text("ssid");
            const char* password = r.text("password");
            if (ssid == nullptr || (password == nullptr && r.has("password")))
                return "ssid and password must be text";
            return net.addNetwork(ssid, password == nullptr ? "" : password);
        }
        if (is(cmd, "wifi_remove"))
        {
            const char* ssid = r.text("ssid");
            if (!r.isTrue("confirm")) return kConfirm;
            return ssid != nullptr && net.removeNetwork(ssid) ? nullptr : "no such network";
        }
        if (is(cmd, "name"))
        {
            const char* name = r.text("name");
            return name == nullptr ? "which name" : net.setName(name);
        }
        if (is(cmd, "timezone"))
        {
            const char* zone = r.text("zone");
            return zone != nullptr && net.setZone(zone) ? nullptr : "unknown time zone";
        }
        if (is(cmd, "time"))
        {
            uint32_t unixS = 0;
            if (!r.number("unix", unixS) || unixS < History::kMinUnix) return "not a real time";
            // Refused only when the internet has said, which is better.
            if (!net.phoneTime(unixS) && net.clock().source() != ClockSource::Ntp)
                return "not a real time";
            return nullptr;
        }

        if (is(cmd, "alert_test"))
        {
            bool off = false;
            if (r.has("off") && !r.flag("off", off)) return "off must be true or false";
            if (off)
            {
                control.alerts.stopTest();
                return nullptr;
            }
            const char* name = r.text("fault");
            uint32_t seconds = r.has("seconds") ? 0 : AlertConsole::kTestS;
            r.number("seconds", seconds);
            return AlertConsole::startTest(control.alerts, name == nullptr ? "" : name, seconds);
        }
        return telegram(cmd, r);
    }

    const char* telegram(const char* cmd, const WebRequest& r)
    {
        if (std::strncmp(cmd, "telegram_", 9) != 0) return "unknown command";
        Telegram* const tg = mEnv.telegram;
        if (tg == nullptr) return "no telegram";
        cmd += 9;
        if (is(cmd, "token"))
        {
            const char* token = r.text("token");
            return token == nullptr ? "not a bot token" : tg->setToken(token);
        }
        if (is(cmd, "code")) return tg->startCode(mNow.random, mNow.nowMs);
        if (is(cmd, "test")) return tg->test();
        if (is(cmd, "off"))
        {
            if (!r.isTrue("confirm")) return kConfirm;
            tg->off();
            return nullptr;
        }
        if (is(cmd, "commands"))
        {
            bool on = false;
            if (!r.flag("on", on)) return "on must be true or false";
            tg->setCommands(on);
            return nullptr;
        }
        return "unknown command";
    }

    const char* wiringSet(const WebRequest& r)
    {
        if (!r.isTrue("confirm")) return kConfirm;
        uint32_t pins[3] = {kNoPin, kNoPin, kNoPin};  // stays so, and is refused, if not a number
        r.number("sensor_pin", pins[0]);
        r.number("fans_pin", pins[1]);
        r.number("mister_pin", pins[2]);
        const char* error = WiringSetup::set(
            mEnv.wiring, mEnv.control,
            WiringSetup::make(r.text("sensor"), pins[0], pins[1], pins[2], r.text("relay_on")));
        if (error == nullptr) mAction = Action::Restart;
        return error;
    }

    const char* set(const WebRequest& r)
    {
        const char* name = r.text("name");
        const SettingDef* def = name == nullptr ? nullptr : Console::detail::findSetting(name);
        if (def == nullptr) return "unknown setting";
        int32_t value = 0;
        if (!r.tenths("value", value)) return "not a number";
        if (!Console::detail::inTenths(def->unit))
        {
            if (value % 10 != 0) return "not a whole number";
            value /= 10;
        }
        const char* error = mEnv.control.change(*def, value);
        if (error == nullptr)
            mEnv.control.author.note(SettingSource::Web, false,
                                     static_cast<uint8_t>(def - kSettings), value, "");
        return error;
    }

    const char* overrideOutput(const WebRequest& r)
    {
        const char* output = r.text("output");
        const char* mode = r.text("mode");
        if (output == nullptr || (!is(output, "fans") && !is(output, "mister")))
            return "output must be fans or mister";
        Control& control = mEnv.control;
        OverrideTimer& timer = is(output, "fans") ? control.fansOverride : control.misterOverride;
        if (mode != nullptr && is(mode, "auto"))
        {
            timer.stop();
            return nullptr;
        }
        if (mode == nullptr || (!is(mode, "on") && !is(mode, "off")))
            return "mode must be on, off or auto";
        uint32_t seconds = 0;  // stays so, and is refused, if there is none
        r.number("seconds", seconds);
        return control.startOverride(timer, mNow.nowMs, is(mode, "on"), seconds);
    }

    const char* diaryEdit(const WebRequest& r, DiaryOp::Kind kind, DiaryType type)
    {
        DiaryOp op;
        op.kind = kind;
        op.type = type;
        if (kind != DiaryOp::Kind::Add)
        {
            uint32_t entry = 0;
            if (!r.number("entry", entry) || entry == 0 || entry > UINT16_MAX)
                return "no such entry";
            op.id = static_cast<uint16_t>(entry);
        }
        const char* words = r.text("text");
        if (words != nullptr)
        {
            if (std::strlen(words) >= kNoteSize) return "text too long (240 bytes)";
            std::strcpy(op.text, words);
        }
        if (r.has("date") && !r.number("date", op.unixS)) return "date must be a unix time";
        uint32_t flush = 0;
        if (r.has("flush") && (!r.number("flush", flush) || flush < 1 || flush > kMaxFlush))
            return "flush must be 1 to 99";
        op.flush = static_cast<uint8_t>(flush);
        if (r.has("grams") && (!r.number("grams", op.grams) || op.grams == 0))
            return "grams must be 1 to 60000";
        return GrowConsole::edit(mEnv.grows, op, mNow.grow, mEnv.control.grow);
    }

    // Runs `f(store)` if the history can be had at once.
    template <typename F>
    const char* stored(F&& f)
    {
        return mEnv.grows.withStore(
            [&](GrowStore& store) -> const char*
            {
                if (!store.mounted()) return "history is busy or unavailable, try again";
                return f(store);
            });
    }

    void start(Kind kind)
    {
        mJob.kind = kind;
        mJob.startMs = mNow.nowMs;
        mJob.started = false;
        mJob.points = mJob.found = 0;
        mJob.bucket = Bucket();
        mJob.reader.reset();
        mJob.events.reset();
    }
    void end()
    {
        mJob.kind = Kind::None;
        mJob.reader.reset();
        mJob.events.reset();
    }

    // {tier?, span?, from?, to?, points?, next?}
    const char* history(const WebRequest& r)
    {
        uint32_t span = 86400;
        uint32_t from = 0;
        uint32_t to = 0;
        uint32_t points = 300;
        if (!optional(r, "span", span) || !optional(r, "from", from) || !optional(r, "to", to) ||
            !optional(r, "points", points))
            return kNumber;
        points = points < 1 ? 1 : points > kMaxPoints ? kMaxPoints : points;
        HistoryPosition at;
        const char* next = r.text("next");
        if (next != nullptr && !HistoryConsole::parsePosition(next, at)) return "bad next";

        const uint32_t unixNow = mNow.grow.unixS;
        uint32_t upFrom = 0;
        // Without a clock a span is this boot's uptime, and nothing before it.
        const bool thisBoot = unixNow == 0 && from == 0 && span != 0;
        if (unixNow != 0)
        {
            if (to == 0) to = unixNow;
            if (from == 0) from = span != 0 && span < to ? to - span : 1;
            if (from > to) return "from is after to";
        }
        else if (thisBoot && span < mNow.grow.uptimeS)
            upFrom = mNow.grow.uptimeS - span;

        const uint32_t range = unixNow != 0 || from != 0 ? (to > from ? to - from : 1)
                               : span != 0               ? span
                                                         : spec(Tier::Coarse).capacityS();
        // A tier is picked by how far back the range begins, not by how long it is.
        const uint32_t age = unixNow > from && from != 0 ? unixNow - from : range;
        Tier tier = Tier::Coarse;
        const char* name = r.text("tier");
        if (name == nullptr || is(name, "auto"))
        {
            for (uint32_t i = 0; i < kTiers; ++i)
                if (age <= kTierSpecs[i].capacityS())
                {
                    tier = static_cast<Tier>(i);
                    break;
                }
        }
        else
        {
            uint32_t i = 0;
            while (i < kTiers && !is(name, HistoryConsole::kLogNames[i])) ++i;
            if (i == kTiers) return "tier must be auto, fine, medium or coarse";
            tier = static_cast<Tier>(i);
        }
        const uint32_t period = spec(tier).periodS;
        // Never wider than a day: a range made up by the asker must not overflow a bucket.
        const uint32_t wide = range / points + (range % points != 0);
        const uint32_t width =
            wide >= 86400 ? 86400 : (wide / period + (wide % period != 0)) * period;

        History* const history = mEnv.history.acquire();
        if (history == nullptr) return "history is busy or unavailable, try again";
        start(Kind::Points);
        mJob.tier = tier;
        mJob.width = width < period ? period : width;
        mJob.from = from;
        mJob.to = to;
        mJob.upFrom = upFrom;
        mJob.thisBoot = thisBoot;
        mJob.started = next != nullptr;
        mJob.reader.emplace(*history, tier, at);
        mEnv.history.release();

        mOut.add(",\"tier\":\"%s\",\"bucket\":%" PRIu32 ",\"from\":%" PRIu32 ",\"to\":%" PRIu32
                 ",\"points\":[",
                 HistoryConsole::kLogNames[static_cast<uint32_t>(tier)], mJob.width, from, to);
        return nullptr;
    }

    // [unix or 0, uptime, t min, t, t max, rh min, rh, rh max, fan s, mist s, flags]; in tenths.
    void addPoint()
    {
        const Bucket& b = mJob.bucket;
        mOut.add("%s[%" PRIu32 ",%" PRIu32, mJob.points == 0 ? "" : ",", b.unixS, b.uptimeS);
        if (b.valid == 0)
            mOut.add(",null,null,null,null,null,null");
        else
        {
            const int32_t n = static_cast<int32_t>(b.valid);
            mOut.add(",%" PRId32 ",%" PRId32 ",%" PRId32 ",%" PRIu32 ",%" PRIu32 ",%" PRIu32,
                     b.temperatureMin, b.temperatureSum / n, b.temperatureMax, b.humidityMin,
                     b.humiditySum / b.valid, b.humidityMax);
        }
        mOut.add(",%" PRIu32 ",%" PRIu32 ",%" PRIu32 "]", b.fansS, b.misterS,
                 b.flags | (b.valid == 0 ? 1U : 0U));
        ++mJob.points;
    }

    void addSample(const HistoryEntry& e)
    {
        Bucket& b = mJob.bucket;
        const Sample& s = e.sample;
        if (!b.any)
        {
            b.any = true;
            b.boot = e.boot;
            b.index = e.uptimeS / mJob.width;
            b.unixS = e.unixS;
            b.uptimeS = e.uptimeS;
        }
        b.flags |= (s.below ? 2U : 0U) | (s.above ? 4U : 0U) | (e.gap ? 8U : 0U);
        b.fansS += s.fansS;
        b.misterS += s.misterS;
        if (!s.valid) return;
        if (b.valid == 0 || s.temperatureMin < b.temperatureMin)
            b.temperatureMin = s.temperatureMin;
        if (b.valid == 0 || s.temperatureMax > b.temperatureMax)
            b.temperatureMax = s.temperatureMax;
        if (b.valid == 0 || s.humidityMin < b.humidityMin) b.humidityMin = s.humidityMin;
        if (s.humidityMax > b.humidityMax) b.humidityMax = s.humidityMax;
        b.temperatureSum += s.temperature;
        b.humiditySum += s.humidity;
        ++b.valid;
    }

    bool endPoints(const HistoryPosition* next)
    {
        mOut.add("]");
        if (next != nullptr)
            mOut.add(",\"next\":\"%" PRIu32 ":%" PRIu32 ":%" PRIu32 ":%" PRIu32 "\"", next->seq,
                     next->slot, next->boot, next->uptimeS);
        else
            mOut.add(",\"next\":null");
        end();
        finish(nullptr);
        return true;
    }

    bool stepPoints(History& history)
    {
        for (uint32_t i = 0; i < kEntriesPerStep; ++i)
        {
            const HistoryPosition at = mJob.reader->position();
            HistoryEntry e;
            const LogWalker::Step step = mJob.reader->next(e);
            if (step == LogWalker::Step::More) return false;
            bool past = step == LogWalker::Step::End;
            if (!past)
            {
                const bool dated = e.unixS != 0 && mJob.from != 0;
                if (dated && e.unixS > mJob.to) past = true;
                if (!past && !mJob.started)
                    mJob.started = dated            ? e.unixS >= mJob.from
                                   : mJob.from == 0 ? !mJob.thisBoot || (e.boot == history.boot() &&
                                                                         e.uptimeS >= mJob.upFrom)
                                                    : false;
                if (!past && !mJob.started) continue;
            }
            const Bucket& b = mJob.bucket;
            if (b.any && (past || e.boot != b.boot || e.uptimeS / mJob.width != b.index))
            {
                addPoint();
                mJob.bucket = Bucket();
                // The next page starts with this entry.
                if (!past && (mJob.points >= kPagePoints || mOut.left() < 160))
                    return endPoints(&at);
            }
            if (past) return endPoints(nullptr);
            addSample(e);
        }
        return false;
    }

    // {filter?: all|faults|yours, before?}
    const char* events(const WebRequest& r)
    {
        const char* filter = r.text("filter");
        const char* before = r.text("before");
        uint8_t kind = 0;
        if (filter != nullptr && is(filter, "faults"))
            kind = 1;
        else if (filter != nullptr && is(filter, "yours"))
            kind = 2;
        else if (filter != nullptr && !is(filter, "all"))
            return "filter must be all, faults or yours";
        uint32_t seq = 0;
        uint32_t limit = UINT32_MAX;
        if (before != nullptr && (!HistoryConsole::number(before, ':', seq) ||
                                  !HistoryConsole::number(before, '\0', limit)))
            return "bad before";
        History* const history = mEnv.history.acquire();
        if (history == nullptr) return "history is busy or unavailable, try again";
        const uint32_t newest = history->events().newestSeq();
        start(Kind::Events);
        mJob.filter = kind;
        mJob.seq = before == nullptr || seq > newest ? newest : seq;
        mJob.limit = before == nullptr ? UINT32_MAX : limit;
        mEnv.history.release();
        mOut.add(",\"events\":[");
        return nullptr;
    }

    bool wanted(EventKind kind) const
    {
        if (mJob.filter == 0) return true;
        if (mJob.filter == 1)
            return kind == EventKind::FaultRaised || kind == EventKind::FaultCleared ||
                   kind == EventKind::Outage;
        return kind == EventKind::OverrideSet || kind == EventKind::Setting ||
               kind == EventKind::Refilled || kind == EventKind::GrowStarted ||
               kind == EventKind::GrowFinished || kind == EventKind::Note ||
               kind == EventKind::Harvest;
    }

    void addEvent(const EventEntry& e, const char* separator)
    {
        using Console::detail::misterReasonName;
        const Event& v = e.event;
        mOut.add("%s{\"t\":%" PRIu32 ",\"boot\":%" PRIu32 ",\"up\":%" PRIu32 ",\"kind\":\"%s\"",
                 separator, e.unixS, e.boot, v.uptimeS, HistoryConsole::kindName(v.kind));
        if (v.fake) mOut.add(",\"fake\":true");
        switch (v.kind)
        {
            case EventKind::MistPulse:
            case EventKind::FanRun:
            {
                const bool mist = v.kind == EventKind::MistPulse;
                const uint8_t last =
                    static_cast<uint8_t>(mist ? MisterReason::Dropout : MisterReason::NoGrow);
                const char* reason =
                    v.code == 0      ? "console"
                    : !mist          ? (v.code <= static_cast<uint8_t>(FanReason::FreshAir)
                                            ? Console::detail::fanReasonName(static_cast<FanReason>(v.code))
                                            : "?")
                    : v.code <= last ? misterReasonName(static_cast<MisterReason>(v.code))
                                     : "?";
                mOut.add(",\"reason\":\"%s\",\"seconds\":%u", reason, v.value);
                break;
            }
            case EventKind::OverrideSet:
            case EventKind::OverrideEnded:
                mOut.add(",\"output\":\"%s\"",
                         (v.code & 1) == static_cast<uint8_t>(Output::Fans) ? "fans" : "mister");
                if (v.kind == EventKind::OverrideSet)
                    mOut.add(",\"on\":%s,\"seconds\":%u",
                             WebJson::boolean((v.code & kOverrideOn) != 0), v.value);
                break;
            case EventKind::FaultRaised:
            case EventKind::FaultCleared:
                mOut.add(",\"fault\":\"%s\"",
                         v.code < kFaultCount ? AlertConsole::kFaultNames[v.code] : "?");
                break;
            case EventKind::Setting:
                mOut.add(",\"name\":");
                WebData::detail::settingName(mOut, v.code);
                mOut.add(",\"before\":");
                WebData::addValue(mOut, v.code, v.before);
                mOut.add(",\"after\":");
                WebData::addValue(mOut, v.code, v.after);
                mOut.add(",\"by\":\"%s\"", sourceName(v.source));
                if (v.who[0] != '\0') WebJson::text(mOut, "who", v.who);
                break;
            case EventKind::Harvest:
                mOut.add(",\"flush\":%u,\"grams\":%u", v.code, v.value);
                break;
            case EventKind::Outage:
                mOut.add(",\"seconds\":%" PRIu32,
                         v.code == kOutageMinutes ? v.value * 60U : uint32_t{v.value});
                break;
            case EventKind::Boot:
                mOut.add(",\"reason\":%u", v.code);
                break;
            default:
                break;
        }
        mOut.add("}");
    }

    bool stepEvents(History& history)
    {
        const RingLog& log = history.events();
        const uint32_t oldest = log.oldestSeq();
        if (log.newestSeq() == 0 || mJob.seq < oldest) return endEvents(oldest);
        if (!mJob.events) mJob.events.emplace(history, HistoryPosition{mJob.seq, 0, 0, 0});
        for (uint32_t i = 0; i < kEntriesPerStep; ++i)
        {
            const HistoryPosition at = mJob.events->position();
            bool over = at.seq > mJob.seq || (at.seq == mJob.seq && at.slot >= mJob.limit);
            if (!over)
            {
                EventEntry e;
                const LogWalker::Step step = mJob.events->next(e);
                if (step == LogWalker::Step::More) return false;
                over = step == LogWalker::Step::End || mJob.events->position().seq != mJob.seq;
                if (!over && wanted(e.event.kind)) mKept[mJob.found++ % kPageEvents] = {e, at.slot};
                if (!over) continue;
            }
            if (mJob.found > 0 || mJob.seq <= oldest) return endEvents(oldest);
            // Nothing in this sector: the one before.
            --mJob.seq;
            mJob.limit = UINT32_MAX;
            mJob.events.reset();
            return false;
        }
        return false;
    }

    // Newest first.
    bool endEvents(uint32_t oldest)
    {
        const uint32_t kept = mJob.found < kPageEvents ? mJob.found : kPageEvents;
        for (uint32_t i = 0; i < kept; ++i)
            addEvent(mKept[(mJob.found - 1 - i) % kPageEvents].entry, i == 0 ? "" : ",");
        mOut.add("]");
        if (mJob.found > kept)
            mOut.add(",\"before\":\"%" PRIu32 ":%" PRIu32 "\"", mJob.seq,
                     mKept[(mJob.found - kept) % kPageEvents].slot);
        else if (mJob.found > 0 && mJob.seq > oldest)
            mOut.add(",\"before\":\"%" PRIu32 ":%" PRIu32 "\"", mJob.seq - 1, UINT32_MAX);
        else
            mOut.add(",\"before\":null");
        end();
        finish(nullptr);
        return true;
    }

    static constexpr const char* kConfirm = "needs \"confirm\":true";
    static constexpr const char* kNumber = "a number is not one";

    // A field that may be left out: `value` keeps its default. False if it is there and wrong.
    static bool optional(const WebRequest& r, const char* key, uint32_t& value)
    {
        return !r.has(key) || r.number(key, value);
    }

    const Env mEnv;
    Now mNow;
    Job mJob;
    Kept mKept[kPageEvents] = {};
    char mReply[kReplySize] = {};
    Console::Reply mOut{mReply, sizeof(mReply)};
    uint32_t mClient = 0;
    uint32_t mId = 0;
    bool mHasId = false;
    Action mAction = Action::None;
};
