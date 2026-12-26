#pragma once

// The whole box (main.cpp's loop with the history task's work in it) living through random faults
// and power cuts, on the simulator's box and the grow tests' flash and NVS. Invariants are checked
// after every step; run() returns the first one broken.

#include <cinttypes>
#include <cstdio>
#include <map>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "box-model.h"
#include "console.h"
#include "crash-log.h"
#include "dht11-decoder.h"
#include "event-recorder.h"
#include "grow-rig.h"
#include "outage.h"
#include "sim-sensor.h"
#include "telegram-commands.h"
#include "web-api.h"

namespace Soak
{
constexpr uint32_t kStepMs = 500;
constexpr uint64_t kMinute = 60000;
constexpr uint64_t kHour = 60 * kMinute;
constexpr uint64_t kDay = 24 * kHour;
constexpr uint32_t kUnix = 1800000000;  // true time at the start

struct Totals
{
    uint64_t simulatedMs = 0;
    uint32_t cuts = 0;
    uint32_t cutsInWrite = 0;
    uint32_t commands = 0;
    uint32_t calms = 0;
    uint32_t reports = 0;
    uint32_t edits = 0;
};

struct Board : HistoryPort
{
    GrowRig::CutFlash flash;
    GrowRig::CutStore store;
    History history{flash};
    HistoryWorker worker{history};
    GrowStore grows_{flash, history, worker};
    SimDht11 sensor;
    Control control{sensor, Dht11Decoder::kTrustedRange};
    Persistence persistence{store};
    GrowLifecycle lifecycle{control, persistence, *this};
    HistoryRecorder recorder;
    EventRecorder events;
    NetCore net;
    Telegram telegram;
    OutageWatch outage;
    CrashLog crashes;
    PastTime past;
    WebApi web{{control, net, &telegram, lifecycle, *this}};

    Board(SensorElement& element, GrowRig::Media& media, GrowRig::Power& power)
        : flash(media.flash, power), store(media.store, power), sensor(element)
    {
    }

    bool mounted = false;  // by the history task, at the first quiet moment
    bool clearAsked = false;

    History* acquire() override { return mounted ? &history : nullptr; }
    void release() override {}
    GrowStore* grows() override { return &grows_; }
    bool clear() override
    {
        clearAsked = true;
        return true;
    }
    bool fill(uint32_t, uint32_t, uint32_t) override { return false; }
    bool working() override { return clearAsked || worker.working(); }
    uint32_t dropped() override { return 0; }
    uint32_t errors() override { return 0; }
};

class Run
{
   public:
    explicit Run(uint32_t seed) : mRandom(seed), mElement(seed) {}

    Totals totals;

    // Empty, or what broke.
    std::string run(uint64_t durationMs)
    {
        mBox.refill();
        // What a new box holds, until the first good save.
        mTankMay = {false};
        mLearnedMay = {0};
        mSettingsMay = {ClimateSettings()};
        mGrowMay = {Grow()};
        boot(false);
        command("grow start g0");
        uint64_t calmAt = kDay;
        while (mTimeMs < durationMs && mError.empty())
        {
            if (mTimeMs >= calmAt)
            {
                calm();
                calmAt = mTimeMs + kDay + below(3 * kDay);
                continue;
            }
            chaos();
            // Quiet stretches between events, so that waits and intervals can run out.
            const uint64_t until =
                mTimeMs + (below(4) == 0   ? 500 + below(5000)
                           : below(3) != 0 ? below(10 * kMinute)
                                           : below(static_cast<uint32_t>(3 * kHour)));
            while (mTimeMs < until && mError.empty()) step();
        }
        totals.simulatedMs = mTimeMs;
        if (!mError.empty())
            for (const std::string& line : mLog) mError += "\n  " + line;
        return mError;
    }

   private:
    // ---- randomness and the record of what was done

    uint32_t below(uint64_t n) { return n == 0 ? 0 : static_cast<uint32_t>(mRandom() % n); }
    bool chance(uint32_t oneIn) { return below(oneIn) == 0; }

    void note(const std::string& what)
    {
        char at[64];
        std::snprintf(at, sizeof(at), "%.4f h boot %u: ", mTimeMs / 3600000.0, mBoots);
        mLog.push_back(at + what);
        if (mLog.size() > 40) mLog.erase(mLog.begin());
    }
    void expect(bool ok, const char* what)
    {
        if (ok || !mError.empty()) return;
        char at[96];
        std::snprintf(at, sizeof(at), " at %.4f h (%" PRIu64 " ms)", mTimeMs / 3600000.0, mTimeMs);
        mError = what + std::string(at);
    }

    // ---- power

    void boot(bool warm, bool crash = false)
    {
        mBoard.reset();
        mMedia.flash.powerOn();
        mMedia.store.powerOn();
        mPower = GrowRig::Power();
        mBoard = std::make_unique<Board>(mElement, mMedia, mPower);
        Board& b = *mBoard;
        ++mBoots;
        mBootMs = mTimeMs;
        // Some boots are as if they had run for 49.7 days, to meet millis() wrapping.
        mBaseMs = !warm && chance(4) ? (1ULL << 32) - below(2 * kHour) : 0;

        b.persistence.restore(b.control);
        b.telegram.load(b.store);
        b.crashes.boot(mCrashNote, warm, crash || (warm && chance(2)));
        b.outage.begin(!warm, b.control);
        if (b.net.zone()[0] == '\0') b.net.setZone("Europe/Berlin");
        mClockAt = chance(4) ? UINT64_MAX : mTimeMs + (chance(3) ? below(2 * kHour) : 5000);

        mMister = mFans = false;
        mOffSinceMs = mFansSinceMs = mFreshMarkMs = mTimeMs;
        mOverride[0] = mOverride[1] = Held();
        mBlindStartMs = UINT64_MAX;
        mFinishingSinceMs = 0;
        checkRestored();
        mSamples.clear();
        mEvents.clear();
        mClockOwed = false;
        mFirstStep = true;
    }

    void cut(uint64_t offMs, const char* why)
    {
        note(std::string("power cut (") + why + ")");
        ++totals.cuts;
        const bool warm = chance(5);
        if (!warm)
        {
            mElement.felt = mBox.air;
            for (uint64_t off = 0; off < offMs; off += kStepMs) world(false, false);
        }
        boot(warm);
    }

    void crashLoop()
    {
        note("crash loop");
        for (uint32_t i = 0; i < CrashLog::kCrashes && mError.empty(); ++i)
        {
            for (uint32_t s = 4 + below(40); s > 0; --s) step();
            ++totals.cuts;
            boot(true, true);
        }
        step();
        expect((mBoard->control.faults & Condition::kCrashLoop) != 0,
               "a crash loop went unnoticed");
    }

    void cutDuringWrite(uint32_t writes)
    {
        mPower.left = below(writes);
        mPower.how = static_cast<GrowRig::Power::How>(below(3));
        mMedia.store.torn = static_cast<MemStore::Torn>(below(MemStore::kTorn));
    }

    // ---- what happens to the box

    void command(const std::string& line)
    {
        Board& b = *mBoard;
        const uint32_t nowMs = millis();
        const Console::DeviceInfo info{
            "soak",       "power-on", 100000,      "none",
            &b,           &b.net,     &b.telegram, static_cast<uint32_t>(mRandom()),
            &b.lifecycle, growNow()};
        LineReader reader;
        for (const char c : line) reader.feed(c, nowMs);
        if (reader.feed('\n', nowMs) != LineReader::Result::Line) return;
        static char reply[Console::kReplySize];
        ++totals.commands;
        Console::handle(reader.line(), nowMs, b.control, info, reply, sizeof(reply));
        note(line + " -> " + std::string(reply).substr(0, 100));
        expect(reply[0] == '{', "a command got no reply");
        mOk = std::strstr(reply, "\"ok\":true") != nullptr;
    }

    void chaos()
    {
        Board& b = *mBoard;
        const uint32_t what = below(100);
        char line[128];
        if (what >= 98)
        {
            webCommand();
            return;
        }
        if (what < 6)
            cut(chance(3) ? 500 + below(5000) : kMinute * (1 + below(chance(5) ? 3000 : 90)),
                "between steps");
        else if (what < 9)
        {
            // Several in quick succession.
            for (uint32_t i = 2 + below(4); i > 0 && mError.empty(); --i)
            {
                cutDuringWrite(12);
                for (uint32_t s = below(60); s > 0 && !mPower.dead; --s) step();
                cut(500 + below(5000), "burst");
            }
        }
        else if (what < 10)
            crashLoop();
        else if (what < 17)
        {
            note("armed a cut in a later write");
            cutDuringWrite(chance(2) ? 8 : 200);
        }
        else if (what < 26)
            settings();
        else if (what < 34)
        {
            if (!b.control.grow)
            {
                std::snprintf(line, sizeof(line), "grow start g%u", ++mGrowNames);
                armed(line, 8);
            }
            else if (chance(3))
                armed("grow finish replace done", 120);
            else if (chance(4))
                armed("grow finish", 120);
            else if (chance(6))
                armed("grow stop yes", 8);
        }
        else if (what < 50)
            diary();
        else if (what < 56)
        {
            const bool fans = chance(2);
            const uint32_t seconds = 1 + below(chance(5) ? 14400 : 900);
            const uint32_t mode = below(3);
            if (mode == 2)
                std::snprintf(line, sizeof(line), "override %s auto", fans ? "fans" : "mister");
            else
                std::snprintf(line, sizeof(line), "override %s %s %u", fans ? "fans" : "mister",
                              mode == 0 ? "on" : "off", seconds);
            command(line);
            if (mOk) mOverride[fans] = {mode != 2, mode == 0, false, mTimeMs, seconds * 1000ULL};
        }
        else if (what < 59)
        {
            const bool fans = chance(2);
            std::snprintf(line, sizeof(line), "%s on %u", fans ? "fans" : "mister",
                          1 + below(fans ? 600 : 120));
            command(line);
        }
        else if (what < 62)
        {
            std::snprintf(line, sizeof(line), "inject %s %u", chance(2) ? "fail" : "reading 21 50",
                          1 + below(600));
            command(chance(4) ? "inject off" : line);
        }
        else if (what < 68)
            sensorFault();
        else if (what < 74)
        {
            if (chance(2))
                mBox.tankLeftSeconds = chance(2) ? 0 : below(600);
            else
            {
                mBox.refill();
                if (chance(2)) command("refilled");
            }
            note("tank " + std::to_string(static_cast<uint32_t>(mBox.tankLeftSeconds)));
        }
        else if (what < 80)
        {
            mBox.room = {20.0 + below(76), 5.0 + below(chance(4) ? 40 : 22)};
            mBox.constants.mistRhPerSecond = chance(3) ? 0.2 + below(28) / 10.0 : 1.0;
            note("room " + std::to_string(static_cast<int32_t>(mBox.room.humidity)));
        }
        else if (what < 86)
        {
            mWifi = !mWifi;
            note(mWifi ? "wifi back" : "wifi gone");
        }
        else if (what < 92)
        {
            // Unknown, late, or wrong: jumps of up to 40 days either way.
            const uint32_t kind = below(3);
            if (kind == 0)
                mClockError = 0, mClockAt = mTimeMs;
            else if (kind == 1)
                mClockError = static_cast<int32_t>(below(6912000)) - 3456000, mClockAt = mTimeMs;
            else
                mClockAt = UINT64_MAX;
            if (chance(3)) b.net.phoneTime(kUnix + static_cast<uint32_t>(mTimeMs / 1000));
            note("clock " + std::to_string(kind));
        }
        else if (what < 95)
        {
            constexpr const char* kLines[] = {
                "telegram token 123456:abcdefghijklmnopqrstuvwxyzABCDEFGH",
                "telegram code",
                "telegram commands on",
                "telegram commands off",
                "telegram test",
                "telegram off"};
            armed(kLines[below(6)], 6);
        }
        else if (what < 96)
        {
            if (chance(4)) armed("history clear yes", 20);
        }
        else if (what < 98)
        {
            std::snprintf(line, sizeof(line), "report delete %u yes",
                          1 + below(totals.reports + 1));
            armed(line, 4);
        }
    }

    // The app's way to the same things.
    void webCommand()
    {
        Board& b = *mBoard;
        const Diary& d = b.grows_.diary();
        const uint32_t entry = d.count() == 0 ? 1 : d.at(below(d.count())).id;
        const std::string e = std::to_string(entry);
        const std::string n = std::to_string(1 + below(900));
        const std::string text = std::to_string(++mTexts);
        const SettingDef& def = kSettings[below(sizeof(kSettings) / sizeof(*kSettings))];
        const std::string lines[] = {
            std::string("set\",\"name\":\"") + def.name + "\",\"value\":" +
                std::to_string(
                    (def.min +
                     static_cast<int32_t>(below((def.max - def.min) / def.step + 1)) * def.step) /
                    (Console::detail::inTenths(def.unit) ? 10 : 1)),
            "factory_reset\",\"confirm\":\"RESET",
            "override\",\"output\":\"mister\",\"mode\":\"off\",\"seconds\":" + n,
            "override\",\"output\":\"fans\",\"mode\":\"auto",
            "override\",\"output\":\"mister\",\"mode\":\"on\",\"seconds\":" + n,
            "picking_set\",\"entry\":" + e + ",\"grams\":" + n + ",\"text\":\"p" + text,
            "grow_start\",\"name\":\"w" + text,
            "grow_finish\",\"confirm\":true,\"replace\":true,\"note\":\"done",
            "grow_abandon\",\"confirm\":true,\"x\":\"",
            "note_add\",\"text\":\"web" + text,
            "note_set\",\"entry\":" + e + ",\"text\":\"web" + text,
            "picking_add\",\"grams\":" + n + ",\"text\":\"p" + text,
            "diary_delete\",\"confirm\":true,\"entry\":" + e + ",\"x\":\"",
            "report_delete\",\"confirm\":true,\"n\":" +
                std::to_string(1 + below(totals.reports + 1)) + ",\"x\":\"",
            "refilled",
            "history",
            "events",
        };
        std::string line = "{\"cmd\":\"" + lines[below(sizeof(lines) / sizeof(*lines))];
        // Numbers and booleans end the object bare, texts need their quote.
        const char last = line.back();
        const bool bare = (last >= '0' && last <= '9' &&
                           (line.find("\"value\":") != std::string::npos ||
                            line.find("\"seconds\":") != std::string::npos));
        line += bare ? "}" : "\"}";
        armed(line, line.find("grow_finish") != std::string::npos ? 120 : 6);
    }

    void web(const std::string& line)
    {
        Board& b = *mBoard;
        std::vector<char> message(line.begin(), line.end());
        message.push_back('\0');
        const WebApi::Now now = {millis(), static_cast<uint32_t>(mRandom()), growNow()};
        ++totals.commands;
        b.web.handle(1, message.data(), now);
        uint32_t client = 0;
        for (uint32_t i = 0; b.web.busy() && i < 100000; ++i) b.web.work(now, client);
        const std::string reply = b.web.reply();
        note(line + " -> " + reply.substr(0, 100));
        expect(reply.rfind("{\"type\":\"reply\"", 0) == 0, "the app got no reply");
        mOk = reply.find("\"ok\":true") != std::string::npos;
        if (!mOk || line.find("\"override\"") == std::string::npos) return;
        const bool fans = line.find("\"fans\"") != std::string::npos;
        const size_t at = line.find("\"seconds\":");
        const uint64_t forMs =
            at == std::string::npos ? 0 : 1000ULL * std::stoul(line.substr(at + 10));
        mOverride[fans] = {at != std::string::npos, line.find("\"on\"") != std::string::npos, false,
                           mTimeMs, forMs};
    }

    // A command, now and then with the power going in one of the writes it leads to.
    void armed(const std::string& line, uint32_t writes)
    {
        const bool arm = chance(3);
        if (arm) cutDuringWrite(writes);
        const bool app = line[0] == '{';
        if (app)
            web(line);
        else
            command(line);
        if (!mOk) return;
        const bool adds = line.find("note add") != std::string::npos ||
                          line.find("picking add") != std::string::npos ||
                          line.find("note_add") != std::string::npos ||
                          line.find("picking_add") != std::string::npos;
        const bool edits = adds || line.find(" set ") != std::string::npos ||
                           line.find("_set") != std::string::npos ||
                           line.find("diary") != std::string::npos;
        if (edits && line.compare(0, 4, "set ") != 0 && line.compare(0, 8, "telegram") != 0)
            mDiaryBusy = true, mDiaryAdd = adds;
        if (line.compare(0, 13, "report delete") == 0)
            mDeleted.insert(static_cast<uint32_t>(std::stoul(line.substr(14))));
        const size_t at = line.find("\"n\":");
        if (app && line.find("report_delete") != std::string::npos)
            mDeleted.insert(static_cast<uint32_t>(std::stoul(line.substr(at + 4))));
        if (line.compare(0, 9, "grow stop") == 0 || line.find("grow_abandon") != std::string::npos)
            mStopped.insert(mGrowSeen.id);
        if (line.compare(0, 13, "history clear") == 0) mCleared = true;
        for (uint32_t s = arm ? 20 + below(400) : 0; s > 0 && !mPower.dead; --s) step();
    }

    void settings()
    {
        if (chance(8))
        {
            armed("set defaults yes", 6);
            return;
        }
        const SettingDef& def = kSettings[below(sizeof(kSettings) / sizeof(*kSettings))];
        const int32_t value =
            def.min + static_cast<int32_t>(below((def.max - def.min) / def.step + 1)) * def.step;
        char line[64];
        if (Console::detail::inTenths(def.unit))
            std::snprintf(line, sizeof(line), "set %s %d.%d", def.name, value / 10, value % 10);
        else
            std::snprintf(line, sizeof(line), "set %s %d", def.name, value);
        armed(line, 6);
    }

    void diary()
    {
        Board& b = *mBoard;
        char line[128];
        const Diary& d = b.grows_.diary();
        const uint32_t id = d.count() == 0 ? 1 : d.at(below(d.count())).id;
        switch (below(5))
        {
            case 0:
                std::snprintf(line, sizeof(line), "note add note%u", ++mTexts);
                break;
            case 1:
                std::snprintf(line, sizeof(line), "picking add %u", 1 + below(900));
                break;
            case 2:
                std::snprintf(line, sizeof(line), "note set %u edit%u", id, ++mTexts);
                break;
            case 3:
                std::snprintf(line, sizeof(line), "picking set %u %u", id, 1 + below(900));
                break;
            default:
                std::snprintf(line, sizeof(line), "diary delete %u", id);
                break;
        }
        armed(line, 3);
    }

    void sensorFault()
    {
        const uint32_t kind = below(6);
        mElement.dead = kind == 0;
        mElement.dropoutChance = kind == 1 ? 0.1 + below(8) / 10.0 : 0;
        mElement.noiseRh = kind == 2 ? 2 + below(8) : 0.7;
        mElement.lagSeconds = kind == 3 ? 1e12 : 15;  // stuck
        mElement.offsetRh = kind == 4 ? static_cast<int32_t>(below(40)) - 20 : 0;
        note("sensor fault " + std::to_string(kind));
    }

    // Everything mended for a while: the box must be back to normal at the end of it.
    void calm()
    {
        note("calm");
        ++totals.calms;
        if (mPower.left != UINT32_MAX) cut(1000, "disarm");
        mElement = SensorElement(below(1000000) + 1);
        mElement.felt = mBox.air;
        mBox.constants = BoxConstants();
        mBox.room = {55, 21};
        mBox.refill();
        mWifi = true;
        mClockError = 0;
        mClockAt = mTimeMs;
        // Not "refilled": a suspected tank must be found full by the test pulse.
        for (const char* line : {"inject off", "override fans auto", "override mister auto",
                                 "fans off", "mister off", "set defaults yes"})
            command(line);
        mOverride[0] = mOverride[1] = Held();
        for (uint64_t until = mTimeMs + 30 * kMinute; mTimeMs < until && mError.empty();) step();
        if (!mBoard->control.grow) command("grow start calm");
        for (uint64_t until = mTimeMs + 3 * kHour; mTimeMs < until && mError.empty();) step();
        const uint32_t before = mFreshRuns;
        for (uint64_t until = mTimeMs + 2 * kHour; mTimeMs < until && mError.empty();) step();
        Board& b = *mBoard;
        expect(b.control.grow && !b.lifecycle.finishing(), "stuck: no grow, or still finishing");
        expect(b.control.decision().sensor == SensorPhase::Ok, "stuck: sensor not ok");
        expect(!b.control.decision().tankSuspected, "stuck: tank still suspected");
        expect(mBox.air.humidity > 80, "stuck: box not humid");
        expect(mFreshRuns >= before + 2, "stuck: no fresh air");
        expect(b.grows_.diaryIdle() && !b.lifecycle.clearPending(), "stuck: diary busy");
        expect(!b.worker.working() && b.grows_.job() == GrowStore::Job::None,
               "stuck: flash work never ends");
        expect(b.persistence.stored(b.control), "stuck: state not saved");
        checkHistory();
    }

    // ---- one turn

    uint64_t uptimeMs() const { return mBaseMs + mTimeMs - mBootMs; }
    uint32_t uptimeS() const { return static_cast<uint32_t>(uptimeMs() / 1000); }
    uint32_t millis() const { return static_cast<uint32_t>(uptimeMs()); }
    GrowLifecycle::Now growNow() const
    {
        return {uptimeS(), mBoard->net.unixNow(), mBoard->mounted ? mBoard->history.boot() : 0};
    }
    ClimateSettings sanitized() const
    {
        return Climate::sanitized(mBoard->control.settings, mBoard->control.sensorTopTenths);
    }

    void world(bool fans, bool mister)
    {
        const double seconds = kStepMs / 1000.0;
        mBox.step(seconds, fans, mister);
        mElement.step(seconds, mBox.air);
        mTimeMs += kStepMs;
    }

    void step()
    {
        Board& b = *mBoard;
        const uint32_t nowMs = millis();
        const bool quiet = mTimeMs % 2000 == 0;
        const uint32_t boot = b.mounted ? b.history.boot() : 0;

        const GuardResult out = b.control.update(nowMs);
        check(out);

        b.crashes.update(uptimeS());
        mCrashNote = b.crashes.note();
        if (b.crashes.looping())
            b.control.faults |= Condition::kCrashLoop;
        else
            b.control.faults &= static_cast<uint8_t>(~Condition::kCrashLoop);
        const uint32_t unixS = b.net.unixNow();
        b.outage.update(b.control, b.mounted ? &b.past : nullptr, unixS, uptimeS());
        b.persistence.update(b.control, {uptimeS(), unixS, boot,
                                         b.past.unixS != 0 ? b.past.unixS + b.past.poweredS : 0});
        // As Persistence takes it, every turn: not from fake readings.
        if (!b.control.grow)
            mTankLast = false;
        else if (!b.control.tankFake())
            mTankLast = b.control.tankSuspected();
        b.lifecycle.update();

        b.recorder.update(uptimeMs(), b.control.sensor.reading(), b.control.sensor.injected(),
                          b.control.outputs().fans, b.control.outputs().mister,
                          [&](Tier tier, uint32_t startS, const Sample& sample)
                          { mSamples.push_back({tier, startS, sample}); });
        b.events.update(uptimeMs(), b.control,
                        [&](const Event& event) { mEvents.push_back(event); });
        if (quiet) window();

        network(nowMs);
        if (quiet)
        {
            const bool saved = b.persistence.save(b.control);
            wrote(saved);
        }
        if (!mPower.dead) observe();
        world(out.fans, out.mister);
        if (mPower.dead)
        {
            ++totals.cutsInWrite;
            cut(chance(2) ? 500 + below(5000) : kMinute * (1 + below(90)), "in a write");
        }
    }

    // What the history task does when the sensor is quiet.
    void window()
    {
        Board& b = *mBoard;
        if (!b.mounted)
        {
            mMedia.boots = b.history.mount(mMedia.boots);
            b.past = pastTime(b.history);
            b.mounted = true;
            checkHistory();
            return;
        }
        if (b.clearAsked) b.worker.startClear(), b.clearAsked = false;
        const bool first = !b.grows_.mounted();
        b.grows_.window(b.worker.window());
        // Unless the power went in this very window.
        if (first && !mPower.dead) checkDiary();
        if (b.worker.working()) mCleared = true;
        for (const Sampled& s : mSamples)
            if (b.history.append(s.tier, s.startS, s.sample))
                mLast[static_cast<uint32_t>(s.tier)] = {b.history.boot(), s.startS};
        for (const Event& event : mEvents)
            if (b.history.append(event)) mLast[kTiers] = {b.history.boot(), event.uptimeS};
        mSamples.clear();
        mEvents.clear();
        if (mClockOwed && b.history.clockKnown(b.net.unixNow(), uptimeS()))
            b.grows_.clockKnown(b.history.boot(), b.history.offset());
        mClockOwed = false;
    }

    void network(uint32_t nowMs)
    {
        Board& b = *mBoard;
        const NetCore::Orders orders = b.net.tick(nowMs, uptimeS());
        if (b.net.networks.count == 0) b.net.addNetwork("Home", "password-of-home");
        if (orders.join >= 0 && mWifi) b.net.radio.linked = true;
        if (!mWifi) b.net.radio.linked = false;
        if (mWifi && mTimeMs >= mClockAt)
        {
            b.net.ntpTime(kUnix + static_cast<uint32_t>(mTimeMs / 1000) + mClockError);
            mClockAt = mTimeMs + kHour;
        }
        if (b.net.clockDirty) mClockOwed = true, b.net.clockDirty = false;

        const AlertText::Facts facts{b.control.alerts, b.control.settings, b.net.localSeconds()};
        TelegramWire::Job job;
        const auto answer = [&](Telegram::Command& c, uint32_t part, Explain::Text& out)
        { return TelegramCommands::answer(c, b.control, b.net.localSeconds(), part, out); };
        const auto live = [&](Explain::Text& out)
        { TelegramCommands::live(b.control, b.net.localSeconds(), out); };
        if (b.telegram.next(nowMs, b.net.status().connected, b.net.unixNow(), facts, job, answer,
                            live))
        {
            TelegramWire::Result result;
            result.net = chance(10) ? TelegramWire::Result::Net::Unclear
                                    : TelegramWire::Result::Net::Replied;
            result.epoch = job.epoch;
            result.status = chance(20) ? 400 + below(200) : 200;
            result.ok = result.status == 200;
            result.messageId = ++mUpdate;
            if (job.kind == TelegramWire::Job::Kind::GetMe) std::strcpy(result.bot, "soak_bot");
            const char* code = b.telegram.code(nowMs);
            const bool chat = b.telegram.chat() != 0 && chance(40);
            if (job.kind == TelegramWire::Job::Kind::Poll && (code != nullptr || chat))
            {
                result.hasUpdate = true;
                result.update.id = ++mUpdate;
                result.update.chat = -1001;
                result.update.date = b.net.unixNow();
                constexpr const char* kChat[] = {"/status",       "/set target 87",   "/settings",
                                                 "/set rest 45s", "/set cooling off", "/help",
                                                 "/live",         "/live off"};
                if (code != nullptr)
                    std::snprintf(result.update.text, sizeof(result.update.text), "/connect %s",
                                  code);
                else
                    std::snprintf(result.update.text, sizeof(result.update.text), "%s",
                                  kChat[below(8)]);
            }
            b.telegram.done(result, nowMs, b.control.alerts);
        }
        if (mTimeMs % 2000 == 0 && b.telegram.dirty()) { b.telegram.save(b.store); }
    }

    // ---- invariants

    void check(const GuardResult& out)
    {
        Board& b = *mBoard;
        const Control& c = b.control;
        const ClimateDecision& d = c.decision();
        const ClimateSettings s = sanitized();
        const uint32_t nowMs = millis();
        const bool finishing = c.finishing;

        if (mFirstStep) mRestMs = 1000U * s.misterRest;
        if (mFirstStep) expect(!out.mister && !out.fans, "an output is on right after boot");
        mFirstStep = false;

        if (out.mister != mMister)
        {
            if (out.mister)
            {
                expect(mTimeMs - mOffSinceMs >= mRestMs, "the mister did not rest");
                mRunLimitMs = 1000U * s.misterMaxRun;
                if (d.sensor == SensorPhase::Gone && d.misterReason == MisterReason::FallbackPulse)
                {
                    if (mBlindStartMs != UINT64_MAX)
                        expect(mTimeMs - mBlindStartMs + kStepMs >=
                                   30000ULL * static_cast<uint32_t>(s.fallbackPulse),
                               "blind pulses too close");
                    mBlindStartMs = mTimeMs;
                }
                mOnSinceMs = mTimeMs;
            }
            else
            {
                mOffSinceMs = mTimeMs;
                mRestMs = 1000U * s.misterRest;
            }
            mMister = out.mister;
        }
        if (mMister)
            expect(mTimeMs - mOnSinceMs < mRunLimitMs && mTimeMs - mOnSinceMs < 120000,
                   "the mister ran longer than its limit");

        const ManualOverride states[2] = {c.misterOverride.state(nowMs),
                                          c.fansOverride.state(nowMs)};
        if (!c.grow || finishing)
        {
            expect(!c.requested().mister || states[0].mode == Override::On || c.mister.running(),
                   "misting without a grow, unasked");
            expect(!c.requested().fans || states[1].mode == Override::On || c.fans.running(),
                   "fans without a grow, unasked");
        }
        expect(!(c.requested().mister && d.fanReason == FanReason::FreshAir) ||
                   states[0].mode != Override::Auto || c.mister.running(),
               "misting during fresh air");
        for (uint32_t i = 0; i < 2; ++i)
        {
            Held& held = mOverride[i];
            if (states[i].mode == Override::Auto) continue;
            expect(held.on, "an override nobody set, or one that outlived a restart");
            // "on" for the mister counts from when the guard first lets it through.
            if (i == 0 && held.output && !held.served && out.mister)
                held.served = true, held.sinceMs = mTimeMs;
            const uint64_t grace = i == 0 && held.output && !held.served ? 3 * kHour : 0;
            expect(mTimeMs - held.sinceMs <= held.forMs + kStepMs + grace,
                   "an override outlived its time");
        }

        if (c.grow)
            expect(d.fallbackEveryMs == 0 ||
                       d.fallbackEveryMs >= 30000U * static_cast<uint32_t>(s.fallbackPulse),
                   "blind misting above its cap");

        // Fresh air: by the maximum gap, plus what may rightly hold it back a moment: a pulse that
        // waits out the mister's rest, runs and settles.
        if (out.fans != mFans) mFans = out.fans, mFansSinceMs = mTimeMs, mCounted = false;
        if (mFans && mTimeMs + kStepMs - mFansSinceMs >= 1000ULL * s.freshRun)
        {
            if (!mCounted) ++mFreshRuns;
            mCounted = true;
            mFreshMarkMs = mTimeMs;
        }
        const bool allowed = c.grow && !finishing && states[1].mode == Override::Auto &&
                             d.sensor != SensorPhase::Waiting && d.fanReason != FanReason::Cooling;
        if (!allowed || std::memcmp(&s, &mFreshSettings, sizeof(s)) != 0) mFreshMarkMs = mTimeMs;
        mFreshSettings = s;
        const uint64_t late =
            1000ULL * (s.freshMaxGap + s.freshRun + s.settle + 2 * s.misterMaxRun + s.misterRest +
                       s.spreadDelay + s.spread) +
            kMinute;
        expect(mTimeMs - mFreshMarkMs <= late, "fresh air overdue");

        if (b.lifecycle.finishing())
        {
            if (mFinishingSinceMs == 0) mFinishingSinceMs = mTimeMs;
            expect(mTimeMs - mFinishingSinceMs < kHour, "finishing never ends");
        }
        else
            mFinishingSinceMs = 0;
    }

    // What the box holds now, as the model of what a power cut may leave.
    struct Grow
    {
        bool on = false;
        uint32_t id = 0;
        std::string name;
        bool operator==(const Grow& o) const { return on == o.on && id == o.id && name == o.name; }
    };
    using Entries = std::map<uint16_t, std::string>;

    Grow growNowHeld() const
    {
        const Control& c = mBoard->control;
        return {c.grow, c.grow ? c.growInfo.id : 0, c.grow ? c.growInfo.name : ""};
    }
    Entries entries() const
    {
        const Diary& diary = mBoard->grows_.diary();
        Entries all;
        char text[kNoteSize];
        for (uint32_t i = 0; i < diary.count(); ++i)
        {
            const DiaryEntry& e = diary.at(i);
            if (e.type == DiaryType::FinalNote) continue;
            const bool read = diary.readText(e, text);
            all[e.id] = std::to_string(static_cast<uint32_t>(e.type)) + " " +
                        std::to_string(e.grams) + " " + (read ? text : "UNREADABLE");
        }
        return all;
    }
    std::map<uint32_t, ReportInfo> reports() const
    {
        std::map<uint32_t, ReportInfo> all;
        for (uint32_t i = 0; i < kReportSlots; ++i)
        {
            const ReportInfo& r = mBoard->grows_.reports().info(i);
            if (r.valid) all[r.seq] = r;
        }
        return all;
    }

    // A save was tried: after a good one only what is there now can come back.
    void wrote(bool ok)
    {
        if (ok) mSettingsMay.clear(), mGrowMay.clear(), mTankMay.clear(), mLearnedMay.clear();
        remember();
    }
    void remember()
    {
        const ClimateSettings& s = mBoard->control.settings;
        bool known = false;
        for (const ClimateSettings& o : mSettingsMay)
            known = known || std::memcmp(&o, &s, sizeof(s)) == 0;
        if (!known) mSettingsMay.push_back(s);
        // As Persistence takes it: not from fake readings.
        mTankMay.insert(mTankLast);
        mLearnedMay.insert(mBoard->persistence.reserved.learnedMistS);
        const Grow grow = growNowHeld();
        mStopped.erase(grow.on ? grow.id : 0);
        // A grow is saved once it has its id.
        if (grow.on && grow.id == 0) return;
        for (const Grow& o : mGrowMay)
            if (o == grow) return;
        mGrowMay.push_back(grow);
    }

    void observe()
    {
        Board& b = *mBoard;
        const Grow grow = growNowHeld();
        // Only what is saved counts: a grow still in RAM may be lost with the power.
        if (!b.persistence.stored(b.control) || !b.grows_.mounted()) return;
        if (!(grow == mGrowSeen))
        {
            // A grow that ends without "stop" has been finished, with its report.
            if (mGrowSeen.on && !mStopped.count(mGrowSeen.id)) finished(mGrowSeen);
            mGrowSeen = grow;
            mDiaryHeld.clear();
        }
        if (grow.on && !b.lifecycle.clearPending() && !b.lifecycle.finishing() &&
            b.grows_.job() == GrowStore::Job::None)
        {
            if (b.grows_.diaryIdle())
            {
                Entries now = entries();
                // What was taken is there, unless it failed after all.
                if (mDiaryAdd && b.grows_.editError() == nullptr)
                    expect(now.size() == mDiaryHeld.size() + 1, "an added diary entry is missing");
                mDiaryBusy = mDiaryAdd = false;
                if (now != mDiaryHeld)
                {
                    expect(differences(mDiaryHeld, now) <= 1, "the diary changed by more than one");
                    ++totals.edits;
                    mDiaryHeld = std::move(now);
                }
            }
        }
        const auto now = reports();
        for (const auto& [seq, r] : mReports)
        {
            if (now.count(seq) || mDeleted.count(seq)) continue;
            // Removed only to make room, ten newer ones being safe, or as this grow's own half
            // finished one.
            const bool oldest = now.size() >= kMaxReports && seq < now.begin()->first;
            expect(oldest || r.growId == mGrowSeen.id, "a report was lost");
        }
        for (const auto& [seq, r] : now)
            // A number is used again after the newest is deleted.
            if (!mReports.count(seq)) ++totals.reports, mDeleted.erase(seq);
        std::set<uint32_t> grows;
        for (const auto& [seq, r] : now)
            expect(grows.insert(r.growId).second, "a grow has two reports");
        mReports = now;
    }

    static uint32_t differences(const Entries& a, const Entries& b)
    {
        uint32_t n = 0;
        for (const auto& [id, value] : a) n += !b.count(id) || b.at(id) != value ? 1 : 0;
        for (const auto& [id, value] : b) n += !a.count(id) ? 1 : 0;
        return n;
    }

    void finished(const Grow& grow)
    {
        const ReportStore& store = mBoard->grows_.reports();
        for (uint32_t i = 0; i < kReportSlots; ++i)
        {
            const ReportInfo& info = store.info(i);
            if (!info.valid || info.growId != grow.id || mDeleted.count(info.seq)) continue;
            ReportSummary summary;
            expect(store.readSummary(i, summary), "a report cannot be read");
            expect(grow.name == summary.name, "a report has the wrong name");
            uint32_t pickings = 0;
            uint32_t notes = 0;
            for (const auto& [id, value] : mDiaryHeld) (value[0] == '2' ? pickings : notes) += 1;
            expect(summary.pickings == pickings && summary.notes == notes,
                   "a report does not match the diary");
            return;
        }
        expect(false, "a grow ended without its report");
    }

    void checkRestored()
    {
        Board& b = *mBoard;
        expect((b.control.faults & Condition::kDamaged) == 0, "saved data reads as damaged");
        if (mSettingsMay.empty()) return;
        bool known = false;
        for (const ClimateSettings& o : mSettingsMay)
            known = known || std::memcmp(&o, &b.control.settings, sizeof(o)) == 0;
        expect(known, "settings are neither old nor new");
        const Grow grow = growNowHeld();
        bool found = mGrowMay.empty();
        for (const Grow& o : mGrowMay) found = found || o == grow;
        expect(found, "the grow is neither old nor new");

        expect(!grow.on || mTankMay.count(b.control.tankSuspected()), "the tank's state was lost");
        // Restoring spreads it over the hours and rounds each down.
        const uint32_t mist = b.control.learner.mistS();
        bool kept = !grow.on;
        for (const uint32_t saved : mLearnedMay)
            kept = kept || (mist <= saved && saved - mist <= MistLearner::kBuckets);
        expect(kept, "the learned misting was lost");
        mSettingsMay.clear();
        mSettingsMay.push_back(b.control.settings);
        mGrowMay.clear();
        mGrowMay.push_back(grow);
        mTankLast = b.control.tankSuspected();
        mTankMay = {mTankLast};
        mLearnedMay = {b.persistence.reserved.learnedMistS};
    }

    // What a cut left of the diary and the reports, once they are read.
    void checkDiary()
    {
        Board& b = *mBoard;
        const Grow grow = growNowHeld();
        if (grow == mGrowSeen && grow.on && !b.lifecycle.clearPending() && !b.control.finishing)
        {
            Entries now = entries();
            expect(differences(mDiaryHeld, now) <= (mDiaryBusy ? 1U : 0U),
                   "the diary lost more than the edit cut");
            mDiaryHeld = std::move(now);
        }
        mDiaryBusy = mDiaryAdd = false;
        // A delete the cut undid is excused no longer.
        for (const auto& [seq, r] : reports()) mDeleted.erase(seq);
    }

    struct Seen
    {
        uint32_t boot = 0;
        uint32_t uptimeS = 0;
    };

    // Readable, in order, sane, and with the last record that was written whole.
    void checkHistory()
    {
        const History& history = mBoard->history;
        for (uint32_t i = 0; i < kTiers; ++i)
        {
            const Tier tier = static_cast<Tier>(i);
            HistoryReader reader(history, tier);
            HistoryEntry e;
            Seen at;
            bool found = false;
            for (HistoryReader::Step step; (step = reader.next(e)) != HistoryReader::Step::End;)
            {
                if (step != HistoryReader::Step::Entry) continue;
                expect(e.boot > at.boot || (e.boot == at.boot && e.uptimeS > at.uptimeS),
                       "history goes backwards");
                at = {e.boot, e.uptimeS};
                found = found || (e.boot == mLast[i].boot && e.uptimeS == mLast[i].uptimeS);
                const Sample& s = e.sample;
                expect(s.fansS <= spec(tier).periodS && s.misterS <= spec(tier).periodS,
                       "history: on for longer than the period");
                expect(!s.valid || (s.humidityMin <= s.humidity && s.humidity <= s.humidityMax &&
                                    s.humidityMax <= 1000 && s.temperatureMin <= s.temperature &&
                                    s.temperature <= s.temperatureMax),
                       "history: nonsense reading");
                expect(e.unixS == 0 || e.unixS >= History::kMinUnix, "history: nonsense date");
            }
            expect(mCleared || mLast[i].boot == 0 || found, "a written reading is gone");
        }
        EventReader reader(history);
        EventEntry e;
        uint32_t boot = 0;
        bool found = false;
        for (EventReader::Step step; (step = reader.next(e)) != EventReader::Step::End;)
        {
            if (step != EventReader::Step::Entry) continue;
            expect(e.boot >= boot, "events go backwards");
            boot = e.boot;
            found =
                found || (e.boot == mLast[kTiers].boot && e.event.uptimeS == mLast[kTiers].uptimeS);
        }
        expect(mCleared || mLast[kTiers].boot == 0 || found, "a written event is gone");
        mCleared = false;
        for (Seen& last : mLast) last = Seen();
    }

    struct Sampled
    {
        Tier tier;
        uint32_t startS;
        Sample sample;
    };
    struct Held
    {
        bool on = false;
        bool output = false;  // forced on, not off
        bool served = false;
        uint64_t sinceMs = 0;
        uint64_t forMs = 0;
    };

    std::mt19937 mRandom;
    BoxModel mBox;
    SensorElement mElement;
    GrowRig::Media mMedia;
    GrowRig::Power mPower;
    std::unique_ptr<Board> mBoard;
    CrashLog::Note mCrashNote{};
    std::string mError;
    std::vector<std::string> mLog;
    std::vector<Sampled> mSamples;
    std::vector<Event> mEvents;
    Seen mLast[kLogs];
    bool mCleared = false;
    bool mClockOwed = false;
    bool mWifi = true;
    bool mOk = false;
    int32_t mClockError = 0;
    int64_t mUpdate = 0;
    uint64_t mTimeMs = 0;
    uint64_t mBootMs = 0;
    uint64_t mBaseMs = 0;
    uint64_t mClockAt = 0;
    uint32_t mBoots = 0;
    uint32_t mTexts = 0;
    uint32_t mGrowNames = 0;

    bool mFirstStep = true;
    bool mMister = false;
    bool mFans = false;
    bool mCounted = false;
    uint64_t mOnSinceMs = 0;
    uint64_t mOffSinceMs = 0;
    uint64_t mRestMs = 0;
    uint64_t mRunLimitMs = 0;
    uint64_t mFansSinceMs = 0;
    uint64_t mFreshMarkMs = 0;
    uint64_t mBlindStartMs = 0;
    uint64_t mFinishingSinceMs = 0;
    uint32_t mFreshRuns = 0;
    ClimateSettings mFreshSettings;
    Held mOverride[2];

    std::vector<ClimateSettings> mSettingsMay;
    std::vector<Grow> mGrowMay;
    Grow mGrowSeen;
    Entries mDiaryHeld;
    bool mDiaryBusy = false;  // an edit was taken and not yet seen written
    bool mDiaryAdd = false;
    std::map<uint32_t, ReportInfo> mReports;
    std::set<uint32_t> mDeleted;
    std::set<uint32_t> mStopped;
    std::set<bool> mTankMay;
    std::set<uint32_t> mLearnedMay;
    bool mTankLast = false;
};
}  // namespace Soak
