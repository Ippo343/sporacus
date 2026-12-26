#pragma once

// The serial console's commands: one line in, one line of JSON out. To add a verb, write a handler
// and give it a row in kVerbs (and in docs/console.md; the climate ones are in
// docs/console-climate.md).

#include <cinttypes>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "alert-console.h"
#include "control.h"
#include "explain.h"
#include "grow-console.h"
#include "history-console.h"
#include "line-reader.h"
#include "net-console.h"
#include "telegram-console.h"

namespace Console
{
constexpr uint32_t kReplySize = 1024;
static_assert(Explain::kSaySize + Explain::kWhySize + Explain::kNextSize + 2 * Explain::kLineSize +
                  128 <=
              kReplySize);

constexpr uint32_t kMaxFansS = 600;
constexpr uint32_t kMaxMisterS = 120;  // on top of the guard's run limit and rest
constexpr uint32_t kMaxInjectS = 600;

// What only the device knows.
struct DeviceInfo
{
    const char* version;
    const char* resetReason;
    uint32_t freeHeap;
    const char* sensorError;  // why the real sensor's last read failed
    HistoryPort* history = nullptr;
    NetCore* net = nullptr;
    Telegram* telegram = nullptr;
    uint32_t random = 0;  // for a connecting code
    GrowLifecycle* grows = nullptr;
    GrowLifecycle::Now now = {};  // of the grow: the history's boot and uptime
};

// What the caller has to do, after sending the reply.
enum class Action : uint8_t
{
    None,
    Banner,
    Reboot,
};

// A reply being built in the caller's buffer.
class Reply
{
   public:
    Reply(char* buffer, uint32_t size) : mBuffer(buffer), mSize(size) { mBuffer[0] = '\0'; }

    __attribute__((format(printf, 2, 3))) void add(const char* format, ...)
    {
        va_list args;
        va_start(args, format);
        const int32_t written =
            vsnprintf(mBuffer + mLength, mSize - mLength, format, args);  // NOLINT
        va_end(args);
        if (written < 0 || static_cast<uint32_t>(written) >= mSize - mLength)
            mOverflow = true;
        else
            mLength += static_cast<uint32_t>(written);
    }
    void clear()
    {
        mLength = 0;
        mOverflow = false;
        mBuffer[0] = '\0';
    }
    bool overflow() const { return mOverflow; }
    uint32_t left() const { return mSize - mLength; }

   private:
    char* const mBuffer;
    const uint32_t mSize;
    uint32_t mLength = 0;
    bool mOverflow = false;
};

inline const char* stateName(SensorState state)
{
    switch (state)
    {
        case SensorState::Ok:
            return "ok";
        case SensorState::Failed:
            return "failed";
        case SensorState::Waiting:
            break;
    }
    return "waiting";
}

inline const char* rangeName(HumidityRange range)
{
    switch (range)
    {
        case HumidityRange::Below:
            return "below";
        case HumidityRange::Above:
            return "above";
        case HumidityRange::Within:
            break;
    }
    return "within";
}

inline const char* reasonName(GuardReason reason)
{
    switch (reason)
    {
        case GuardReason::BootRest:
            return "boot-rest";
        case GuardReason::Rest:
            return "rest";
        case GuardReason::MaxRun:
            return "max-run";
        case GuardReason::MinSwitch:
            return "min-switch";
        case GuardReason::None:
            break;
    }
    return "none";
}

namespace detail
{
struct Call
{
    const char* const* args;  // after the verb
    uint32_t argCount;
    uint32_t nowMs;   // the control logic's
    uint32_t realMs;  // the board's
    Control& control;
    const DeviceInfo& info;
    Reply& reply;
    Action action;
};

// Returns why the command is rejected, or nullptr.
using Handler = const char* (*)(Call&);

// Cuts text into words in place. A word in double quotes may hold spaces, with \" and \\ for a
// quote and a backslash.
inline const char* split(char* text, const char** words, uint32_t max, uint32_t& count)
{
    const auto blank = [](char c) { return c == ' ' || c == '\t'; };
    count = 0;
    char* in = text;
    while (true)
    {
        while (blank(*in)) ++in;
        if (*in == '\0') return nullptr;
        if (count == max) return "too many words";
        const bool quoted = *in == '"';
        if (quoted) ++in;
        char* out = in;
        words[count++] = out;
        while (*in != '\0' && (quoted ? *in != '"' : !blank(*in)))
        {
            if (quoted && *in == '\\' && (in[1] == '"' || in[1] == '\\')) ++in;
            *out++ = *in++;
        }
        if (quoted && (*in != '"' || (in[1] != '\0' && !blank(in[1])))) return "unbalanced quotes";
        const bool more = *in != '\0';
        *out = '\0';
        if (!more) return nullptr;
        ++in;
    }
}

struct Verb
{
    const char* name;
    const char* usage;
    Handler run;
    int8_t fastArgs = -1;  // on the fast clock: the most arguments it takes; -1: it is refused
};

inline bool is(const char* a, const char* b) { return std::strcmp(a, b) == 0; }

// Digits only, at most 9 of them.
inline bool parseUint(const char* text, uint32_t& value)
{
    value = 0;
    uint32_t digits = 0;
    for (; *text >= '0' && *text <= '9' && digits < 9; ++text, ++digits)
        value = value * 10 + static_cast<uint32_t>(*text - '0');
    return digits > 0 && *text == '\0';
}

// "-12", "22.5": tenths, at most one decimal.
inline bool parseTenths(const char* text, int32_t& tenths)
{
    const bool negative = *text == '-';
    if (negative) ++text;
    int32_t whole = 0;
    uint32_t digits = 0;
    for (; *text >= '0' && *text <= '9' && digits < 4; ++text, ++digits)
        whole = whole * 10 + (*text - '0');
    if (digits == 0) return false;
    int32_t fraction = 0;
    if (*text == '.')
    {
        ++text;
        if (*text < '0' || *text > '9') return false;
        fraction = *text++ - '0';
    }
    tenths = (whole * 10 + fraction) * (negative ? -1 : 1);
    return *text == '\0';
}

inline bool parseSeconds(const char* text, uint32_t max, uint32_t& seconds)
{
    return parseUint(text, seconds) && seconds >= 1 && seconds <= max;
}

// Rounded up, so that something still running never reads 0.
inline uint32_t wholeSeconds(uint32_t ms) { return (ms + 999) / 1000; }

inline void addTenths(Reply& reply, const char* key, int32_t tenths)
{
    const int32_t size = tenths < 0 ? -tenths : tenths;
    reply.add(",\"%s\":%s%" PRId32 ".%" PRId32, key, tenths < 0 ? "-" : "", size / 10, size % 10);
}

inline const char* status(Call& call)
{
    if (call.argCount != 0) return "takes no arguments";
    call.reply.add(",\"version\":\"%s\",\"uptime_ms\":%" PRIu32 ",\"reset_reason\":\"%s\"",
                   call.info.version, call.realMs, call.info.resetReason);
    call.reply.add(",\"free_heap\":%" PRIu32 ",\"sensor_source\":\"%s\"", call.info.freeHeap,
                   call.control.sensor.injected() ? "injected" : "real");
    // On the fast clock it has no end.
    if (call.control.fast.on())
        call.reply.add(",\"inject_left_s\":null");
    else
        call.reply.add(",\"inject_left_s\":%" PRIu32,
                       wholeSeconds(call.control.sensor.leftMs(call.nowMs)));
    const uint8_t damaged = call.control.faults & Condition::kDamaged;
    const Outage& outage = call.control.outage;
    call.reply.add(",\"crashes\":%" PRIu32
                   ",\"crash_loop\":%s,\"storage\":\"%s\",\"outage\":\"%s\"",
                   call.control.recentCrashes,
                   (call.control.faults & Condition::kCrashLoop) != 0 ? "true" : "false",
                   damaged == 0                             ? "ok"
                   : damaged == Condition::kSettingsDamaged ? "settings-lost"
                   : damaged == Condition::kGrowDamaged     ? "grow-lost"
                                                            : "all-lost",
                   outage.state == OutageState::None      ? "none"
                   : outage.state == OutageState::Unknown ? "unknown"
                                                          : "known");
    if (outage.state == OutageState::Known)
        call.reply.add(",\"outage_s\":%" PRIu32, outage.seconds);
    if (call.control.fast.on()) call.reply.add(",\"fast\":true");
    return nullptr;
}

inline const char* sensor(Call& call)
{
    if (call.argCount != 0) return "takes no arguments";
    const SensorReading& reading = call.control.sensor.reading();
    const bool injected = call.control.sensor.injected();
    call.reply.add(",\"source\":\"%s\",\"state\":\"%s\"", injected ? "injected" : "real",
                   stateName(reading.state));
    // No values before the first good read, nor for an injected failure.
    if (reading.state == SensorState::Waiting || (injected && reading.state != SensorState::Ok) ||
        (reading.state == SensorState::Failed && reading.timeMs == 0))
        call.reply.add(",\"temperature_c\":null,\"humidity\":null,\"range\":null,\"age_ms\":null");
    else
    {
        addTenths(call.reply, "temperature_c", reading.temperatureTenths);
        addTenths(call.reply, "humidity", reading.humidityTenths);
        call.reply.add(",\"range\":\"%s\",\"age_ms\":%" PRIu32, rangeName(reading.range),
                       call.nowMs - reading.timeMs);
    }
    call.reply.add(",\"real_last_error\":\"%s\"", call.info.sensorError);
    return nullptr;
}

inline const char* outputs(Call& call)
{
    if (call.argCount != 0) return "takes no arguments";
    const OutputRequest& asked = call.control.requested();
    const GuardResult& got = call.control.outputs();
    const auto add = [&](const char* name, bool requested, bool on, GuardReason reason,
                         uint32_t leftMs, bool relay)
    {
        call.reply.add(",\"%s\":{\"requested\":%s,\"on\":%s,\"reason\":\"%s\",\"left_s\":%" PRIu32,
                       name, requested ? "true" : "false", on ? "true" : "false",
                       reasonName(reason), wholeSeconds(leftMs));
        // On the fast clock "on" is simulated.
        if (call.control.fast.on()) call.reply.add(",\"relay\":%s", relay ? "true" : "false");
        call.reply.add("}");
    };
    add("fans", asked.fans, got.fans, got.fansReason, call.control.fans.leftMs(call.nowMs),
        call.control.relays().fans);
    add("mister", asked.mister, got.mister, got.misterReason,
        call.control.mister.leftMs(call.nowMs), call.control.relays().mister);
    return nullptr;
}

// "on <seconds>" or "off". Off withdraws the console's request; it forbids nothing.
inline const char* request(Call& call, Countdown& countdown, uint32_t maxSeconds,
                           const char* badSeconds)
{
    if (call.argCount == 1 && is(call.args[0], "off"))
    {
        countdown.stop();
        return nullptr;
    }
    if (call.argCount != 2 || !is(call.args[0], "on")) return "expected: on <seconds> | off";
    uint32_t seconds = 0;
    if (!parseSeconds(call.args[1], maxSeconds, seconds)) return badSeconds;
    countdown.start(call.nowMs, seconds * 1000);
    return nullptr;
}

inline const char* fans(Call& call)
{
    return request(call, call.control.fans, kMaxFansS, "seconds must be 1 to 600");
}

inline const char* mister(Call& call)
{
    return request(call, call.control.mister, kMaxMisterS, "seconds must be 1 to 120");
}

inline const char* fanReasonName(FanReason reason)
{
    constexpr const char* kNames[] = {"idle",    "no-grow", "sensor-waiting", "override",
                                      "cooling", "spread",  "fresh-air"};
    static_assert(sizeof(kNames) / sizeof(*kNames) ==
                  static_cast<uint32_t>(FanReason::FreshAir) + 1);
    return kNames[static_cast<uint8_t>(reason)];
}

inline const char* misterReasonName(MisterReason reason)
{
    constexpr const char* kNames[] = {"no-grow",       "sensor-waiting", "override",
                                      "pulse",         "test-pulse",     "fallback-pulse",
                                      "fine",          "settling",       "awaiting-reading",
                                      "fresh-air",     "fresh-air-turn", "tank-empty",
                                      "fallback-wait", "dropout"};
    static_assert(sizeof(kNames) / sizeof(*kNames) ==
                  static_cast<uint32_t>(MisterReason::Dropout) + 1);
    return kNames[static_cast<uint8_t>(reason)];
}

inline const char* freshHoldName(FreshHold hold)
{
    constexpr const char* kNames[] = {"none",     "humidity",         "pulse",
                                      "settling", "awaiting-reading", "override",
                                      "cooling",  "dropout"};
    static_assert(sizeof(kNames) / sizeof(*kNames) ==
                  static_cast<uint32_t>(FreshHold::Dropout) + 1);
    return kNames[static_cast<uint8_t>(hold)];
}

inline const char* bandName(Band band)
{
    constexpr const char* kNames[] = {"unknown", "fine", "top-up", "dry", "emergency"};
    static_assert(sizeof(kNames) / sizeof(*kNames) == static_cast<uint32_t>(Band::Emergency) + 1);
    return kNames[static_cast<uint8_t>(band)];
}

inline const char* pulseName(PulseKind kind)
{
    constexpr const char* kNames[] = {"none", "control", "test", "fallback"};
    static_assert(sizeof(kNames) / sizeof(*kNames) ==
                  static_cast<uint32_t>(PulseKind::Fallback) + 1);
    return kNames[static_cast<uint8_t>(kind)];
}

// Seconds, or null where it does not apply.
inline void addSeconds(Reply& reply, const char* key, uint32_t ms)
{
    if (ms == Climate::kNever)
        reply.add(",\"%s\":null", key);
    else
        reply.add(",\"%s\":%" PRIu32, key, ms / 1000 + (ms % 1000 != 0));
}

inline const char* fallbackName(FallbackSource source)
{
    constexpr const char* kNames[] = {"timer", "learned", "most", "least"};
    static_assert(sizeof(kNames) / sizeof(*kNames) ==
                  static_cast<uint32_t>(FallbackSource::Least) + 1);
    return kNames[static_cast<uint8_t>(source)];
}

inline const char* phaseName(SensorPhase phase)
{
    constexpr const char* kNames[] = {"waiting", "ok", "holding", "gone"};
    static_assert(sizeof(kNames) / sizeof(*kNames) == static_cast<uint32_t>(SensorPhase::Gone) + 1);
    return kNames[static_cast<uint8_t>(phase)];
}

inline const char* climate(Call& call)
{
    if (call.argCount != 0) return "takes no arguments";
    const ClimateDecision& d = call.control.decision();
    Reply& reply = call.reply;
    reply.add(",\"grow\":%s,\"sensor\":\"%s\",\"band\":\"%s\"",
              call.control.grow ? "true" : "false", phaseName(d.sensor), bandName(d.band));
    if (d.sensor == SensorPhase::Ok)
    {
        addTenths(reply, "humidity", d.humidityTenths);
        addTenths(reply, "temperature_c", d.temperatureTenths);
    }
    addTenths(reply, "target", d.targetTenths);
    reply.add(",\"fans\":%s,\"fans_reason\":\"%s\",\"mister\":%s,\"mister_reason\":\"%s\"",
              d.fans ? "true" : "false", fanReasonName(d.fanReason), d.mister ? "true" : "false",
              misterReasonName(d.misterReason));
    reply.add(",\"fresh_hold\":\"%s\",\"forced\":%s,\"tank_empty\":%s", freshHoldName(d.freshHold),
              d.freshForced ? "true" : "false", d.tankSuspected ? "true" : "false");
    reply.add(",\"streak\":%u", static_cast<unsigned>(d.streakPulses));
    addSeconds(reply, "streak_s", d.streakMs);
    addSeconds(reply, "pulse_s", d.pulseLengthMs);
    addSeconds(reply, "pulse_left_s", d.pulseLeftMs);
    reply.add(",\"last\":\"%s\"", pulseName(d.lastPulseKind));
    addSeconds(reply, "last_s", d.lastPulseMs);
    addSeconds(reply, "last_ago_s", d.lastPulseAgoMs);
    addSeconds(reply, "check_in_s", d.nextCheckInMs);
    addSeconds(reply, "fresh_in_s", d.freshDueInMs);
    addSeconds(reply, "fresh_left_s", d.freshLeftMs);
    addSeconds(reply, "forced_in_s", d.forcedFreshInMs);
    addSeconds(reply, "test_in_s", d.testPulseInMs);
    addSeconds(reply, "fallback_in_s", d.fallbackPulseInMs);
    addSeconds(reply, "fallback_every_s", d.fallbackEveryMs);
    reply.add(",\"fallback_from\":\"%s\",\"learned_mist_s\":%" PRIu32 ",\"learned_s\":%" PRIu32,
              fallbackName(d.fallbackSource), call.control.learner.mistS(),
              call.control.learner.usableS());
    addSeconds(reply, "fans_override_s", d.fansOverrideLeftMs);
    addSeconds(reply, "mister_override_s", d.misterOverrideLeftMs);
    return nullptr;
}

inline Explain::Facts facts(const Control& control, const NetCore* net = nullptr)
{
    Explain::Facts f;
    if (net != nullptr && net->localSeconds() >= 0) f.clockS = net->localSeconds();
    f.decision = control.decision();
    f.settings = control.settings;
    f.learnedS = control.learner.usableS();
    f.sensor = control.trusted;
    f.outputs = control.outputs();
    f.fast = control.fast.on();
    f.console = {control.fans.running(), control.mister.running()};
    const Alerts& alerts = control.alerts;
    f.tooCold = alerts.active(Fault::TooCold) && !alerts.fake(Fault::TooCold);
    f.tooHot = alerts.active(Fault::TooHot) && !alerts.fake(Fault::TooHot);
    return f;
}

// The status in words. The texts have no quotes or backslashes, so they need no escaping.
inline const char* explain(Call& call)
{
    if (call.argCount != 0) return "takes no arguments";
    Explain::StatusBuffers buffers;
    Explain::Status status = buffers.status();
    Explain::status(facts(call.control, call.info.net), status);
    call.reply.add(",\"say\":\"%s\",\"why\":\"%s\",\"next\":\"%s\"", buffers.say, buffers.why,
                   buffers.next);
    call.reply.add(",\"fans\":\"%s\",\"mister\":\"%s\"", buffers.fans, buffers.mister);
    return nullptr;
}

// One section of the rules at a time: all of them would not fit a reply.
inline const char* rules(Call& call)
{
    if (call.argCount > 1) return "expected: [section]";
    if (call.argCount == 0)
    {
        const char* separator = ",\"sections\":[";
        for (const char* title : Explain::kRuleTitles)
        {
            call.reply.add("%s\"%s\"", separator, title);
            separator = ",";
        }
        call.reply.add("]");
        return nullptr;
    }
    uint32_t section = 0;
    if (!parseUint(call.args[0], section) || section < 1 || section > Explain::kRuleSections)
        return "section must be 1 to 7";
    static_assert(Explain::kRuleSections == 7, "update the usage and error texts");
    call.reply.add(",\"section\":\"%s\"", Explain::kRuleTitles[section - 1]);
    const char* separator = ",\"items\":[";
    Explain::rules(
        facts(call.control, call.info.net), section - 1,
        [&](const Explain::Rule& rule)
        {
            if (rule.kind == Explain::RuleKind::Band)
                call.reply.add("%s{\"range\":\"%s\",\"name\":\"%s\",\"does\":\"%s\",\"now\":%s}",
                               separator, rule.text, rule.name, rule.action,
                               rule.now ? "true" : "false");
            else
                call.reply.add("%s{\"%s\":\"%s\"}", separator,
                               rule.kind == Explain::RuleKind::Bullet ? "bullet" : "text",
                               rule.text);
            separator = ",";
        });
    call.reply.add("]");
    return nullptr;
}

// The grow as it stands; `start`, `stop` and `finish` change it. `on` starts one without a name.
inline const char* grow(Call& call)
{
    Control& control = call.control;
    GrowLifecycle* const grows = call.info.grows;
    if (call.argCount == 0)
    {
        const GrowInfo& info = control.growInfo;
        call.reply.add(",\"grow\":%s", control.grow ? "true" : "false");
        if (grows != nullptr)
        {
            call.reply.add(",\"finishing\":%s", grows->finishing() ? "true" : "false");
            if (grows->finishing())
                call.reply.add(",\"stage\":%u,\"step\":\"%s\"", grows->stage(), grows->step());
            if (grows->error() != nullptr) call.reply.add(",\"error\":\"%s\"", grows->error());
        }
        if (!control.grow) return nullptr;
        char name[6 * (kGrowNameSize - 1) + 1];
        NetConsole::quote(info.name, name);
        call.reply.add(",\"name\":\"%s\",\"grow_id\":%" PRIu32 ",\"day\":%" PRIu32
                       ",\"day_exact\":%s",
                       name, info.id, info.day, info.dayExact ? "true" : "false");
        if (info.startUnix == 0)
            call.reply.add(",\"start\":null");
        else
            call.reply.add(",\"start\":%" PRIu32, info.startUnix);
        return nullptr;
    }
    const char* const usage =
        "expected: [start <name> | stop [yes] | on | off [yes] | finish [replace] [note]]";
    const bool start = call.argCount == 2 && is(call.args[0], "start");
    const bool on = call.argCount == 1 && is(call.args[0], "on");
    const bool off = (call.argCount == 1 || (call.argCount == 2 && is(call.args[1], "yes"))) &&
                     (is(call.args[0], "off") || is(call.args[0], "stop"));
    const bool finish = call.argCount <= 3 && is(call.args[0], "finish");
    if (!start && !on && !off && !finish) return usage;
    if (start && (std::strlen(call.args[1]) == 0 || std::strlen(call.args[1]) >= kGrowNameSize))
        return "name must be 1 to 32 characters";
    if (finish)
    {
        const bool replace = call.argCount > 1 && is(call.args[1], "replace");
        const uint32_t at = replace ? 2 : 1;
        if (call.argCount > at + 1) return usage;
        if (grows == nullptr) return "no history";
        return grows->finish(call.argCount > at ? call.args[at] : "", replace, call.info.now);
    }
    if (grows != nullptr)
    {
        if (start) return grows->start(call.args[1]);
        if (off) return grows->stop(call.argCount == 2);
        if (grows->finishing()) return "the grow is being finished";
        if (!control.grow) return grows->start("");
        control.faults &= static_cast<uint8_t>(~Condition::kGrowDamaged);
        return nullptr;
    }
    // Without a history there is no diary to keep.
    if (start && control.grow) return "a grow is already on";
    control.faults &= static_cast<uint8_t>(~Condition::kGrowDamaged);  // somebody has said
    if (off || !control.grow) control.growInfo = GrowInfo();
    if (start) std::memcpy(control.growInfo.name, call.args[1], std::strlen(call.args[1]));
    control.grow = !off;
    return nullptr;
}

template <auto Run>
inline const char* diaryVerb(Call& call)
{
    if (call.info.grows == nullptr) return "no history";
    return Run(call);
}

inline const char* note(Call& call)
{
    return GrowConsole::note(call.args, call.argCount, *call.info.grows, call.info.now,
                             call.control.grow);
}

inline const char* picking(Call& call)
{
    return GrowConsole::picking(call.args, call.argCount, *call.info.grows, call.info.now,
                                call.control.grow);
}

inline const char* diary(Call& call)
{
    return GrowConsole::diary(call.args, call.argCount, *call.info.grows, call.info.now,
                              call.control.grow, call.reply);
}

inline const char* flushes(Call& call)
{
    return GrowConsole::flushes(call.argCount, *call.info.grows, call.info.now,
                                call.control.growInfo.startUnix, call.reply);
}

inline const char* report(Call& call)
{
    return GrowConsole::report(call.args, call.argCount, *call.info.grows, call.reply);
}

inline const char* overrideOutput(Call& call)
{
    const char* const usage = "expected: fans|mister on <seconds> | off <seconds> | auto";
    if (call.argCount < 2) return usage;
    const bool fans = is(call.args[0], "fans");
    if (!fans && !is(call.args[0], "mister")) return usage;
    OverrideTimer& timer = fans ? call.control.fansOverride : call.control.misterOverride;
    if (call.argCount == 2 && is(call.args[1], "auto"))
    {
        timer.stop();
        return nullptr;
    }
    const bool on = is(call.args[1], "on");
    if (call.argCount != 3 || (!on && !is(call.args[1], "off"))) return usage;
    uint32_t seconds = 0;
    const int32_t max =
        Climate::sanitized(call.control.settings, call.control.sensorTopTenths).overrideMax;
    if (!parseSeconds(call.args[2], static_cast<uint32_t>(max), seconds))
        return "seconds must be 1 to the override_max setting";
    timer.start(call.nowMs, on, seconds * 1000);
    return nullptr;
}

inline const char* refilled(Call& call)
{
    if (call.argCount != 0) return "takes no arguments";
    call.control.refilled();
    return nullptr;
}

inline const char* unitName(SettingUnit unit)
{
    constexpr const char* kNames[] = {"%RH", "C", "s", "count", "0/1", "%"};
    static_assert(sizeof(kNames) / sizeof(*kNames) ==
                  static_cast<uint32_t>(SettingUnit::Percent) + 1);
    return kNames[static_cast<uint8_t>(unit)];
}

inline bool inTenths(SettingUnit unit)
{
    return unit == SettingUnit::Humidity || unit == SettingUnit::Temperature;
}

inline const SettingDef* findSetting(const char* name)
{
    for (const SettingDef& def : kSettings)
        if (is(name, def.name)) return &def;
    return nullptr;
}

inline void addSetting(Reply& reply, const SettingDef& def, const char* key, int32_t value)
{
    if (inTenths(def.unit))
        addTenths(reply, key, value);
    else
        reply.add(",\"%s\":%" PRId32, key, value);
}

// All the values, or one setting's row.
inline const char* settings(Call& call)
{
    if (call.argCount > 1) return "expected: [name]";
    if (call.argCount == 0)
    {
        for (const SettingDef& def : kSettings)
            addSetting(call.reply, def, def.name, call.control.settings.*def.field);
        return nullptr;
    }
    const SettingDef* def = findSetting(call.args[0]);
    if (def == nullptr) return "unknown setting";
    call.reply.add(",\"name\":\"%s\",\"unit\":\"%s\"", def->name, unitName(def->unit));
    addSetting(call.reply, *def, "value", call.control.settings.*def->field);
    addSetting(call.reply, *def, "default", def->def);
    addSetting(call.reply, *def, "min", def->min);
    addSetting(call.reply, *def, "max", def->max);
    addSetting(call.reply, *def, "step", def->step);
    return nullptr;
}

// Takes a value as it is or not at all.
inline const char* set(Call& call)
{
    const uint8_t cleared = static_cast<uint8_t>(~Condition::kSettingsDamaged);
    if (call.argCount == 2 && is(call.args[0], "defaults"))
    {
        if (!is(call.args[1], "yes")) return "expected: defaults yes";
        call.control.settings = ClimateSettings();
        call.control.faults &= cleared;
        return nullptr;
    }
    if (call.argCount != 2) return "expected: <name> <value> | defaults yes";
    const SettingDef* def = findSetting(call.args[0]);
    if (def == nullptr) return "unknown setting";
    int32_t value = 0;
    if (inTenths(def->unit))
    {
        if (!parseTenths(call.args[1], value)) return "not a number";
    }
    else
    {
        uint32_t whole = 0;
        if (!parseUint(call.args[1], whole)) return "not a number";
        value = static_cast<int32_t>(whole);
    }
    return call.control.change(*def, value);
}

inline const char* inject(Call& call)
{
    const bool fast = call.control.fast.on();
    if (call.argCount == 1 && is(call.args[0], "off"))
    {
        if (fast) return "the fast clock needs a fake reading: clock normal first";
        call.control.sensor.clear();
        return nullptr;
    }
    const bool reading = call.argCount >= 1 && is(call.args[0], "reading");
    const bool failure = call.argCount >= 1 && is(call.args[0], "fail");
    const uint32_t fixed = reading ? 3 : 1;  // arguments before the optional seconds
    if ((!reading && !failure) || call.argCount < fixed || call.argCount > fixed + 1)
        return "expected: reading <C> <%RH> [seconds] | fail [seconds] | off";
    uint32_t seconds = kMaxInjectS;
    if (call.argCount > fixed && fast) return "on the fast clock it lasts until replaced";
    if (call.argCount > fixed && !parseSeconds(call.args[fixed], kMaxInjectS, seconds))
        return "seconds must be 1 to 600";
    const uint32_t durationMs = fast ? UINT32_MAX : seconds * 1000;
    if (failure)
    {
        call.control.sensor.injectFailure(call.nowMs, durationMs);
        return nullptr;
    }
    int32_t temperature = 0;
    int32_t humidity = 0;
    if (!parseTenths(call.args[1], temperature) || temperature < -400 || temperature > 800)
        return "temperature must be -40 to 80";
    if (!parseTenths(call.args[2], humidity) || humidity < 0 || humidity > 1000)
        return "humidity must be 0 to 100";
    call.control.sensor.injectReading(call.nowMs, durationMs, static_cast<int16_t>(temperature),
                                      static_cast<uint16_t>(humidity));
    return nullptr;
}

inline const char* history(Call& call)
{
    // The report is made from it.
    if (call.argCount > 0 && !is(call.args[0], "status") && !is(call.args[0], "read") &&
        call.info.grows != nullptr && call.info.grows->finishing())
        return "the grow is being finished";
    return HistoryConsole::run(call.args, call.argCount, call.realMs / 1000, call.info.history,
                               call.reply);
}

inline const char* alerts(Call& call)
{
    const int32_t clockS = call.info.net == nullptr ? -1 : call.info.net->localSeconds();
    return AlertConsole::alerts(call.args, call.argCount, call.control, clockS, call.reply);
}

inline const char* light(Call& call)
{
    const bool accessPoint = call.info.net != nullptr && call.info.net->status().accessPoint;
    return AlertConsole::light(call.args, call.argCount, call.nowMs, call.control, accessPoint,
                               call.reply);
}

inline const char* telegram(Call& call)
{
    if (call.info.telegram == nullptr) return "no telegram";
    return TelegramConsole::telegram(call.args, call.argCount, call.realMs, call.info.random,
                                     *call.info.telegram, call.reply);
}

template <auto Run>
inline const char* network(Call& call)
{
    if (call.info.net == nullptr) return "no network";
    return Run(call.args, call.argCount, *call.info.net, call.reply);
}

// God mode's fast clock. Leaving it is a restart.
inline const char* clock(Call& call)
{
    Control& control = call.control;
    const FastClock& fast = control.fast;
    if (call.argCount == 0)
    {
        call.reply.add(",\"fast\":%s", fast.on() ? "true" : "false");
        if (!fast.on()) return nullptr;
        const FastClock::Totals& t = fast.totals();
        call.reply.add(",\"factor\":%" PRIu32 ",\"reached\":%" PRIu32 ",\"control_s\":%" PRIu32
                       ",\"left_s\":%" PRIu32,
                       fast.factor(), fast.reached(), fast.elapsedMs() / 1000,
                       wholeSeconds(fast.leftMs()));
        call.reply.add(",\"mist_s\":%" PRIu32 ",\"pulses\":%" PRIu32 ",\"fan_s\":%" PRIu32
                       ",\"fresh_runs\":%" PRIu32,
                       t.mistMs / 1000, t.pulses, t.fanMs / 1000, t.freshRuns);
        call.reply.add(",\"relays\":{\"fans\":%s,\"mister\":%s}",
                       control.relays().fans ? "true" : "false",
                       control.relays().mister ? "true" : "false");
        return nullptr;
    }
    if (call.argCount == 1 && is(call.args[0], "normal"))
    {
        if (fast.on()) call.action = Action::Reboot;
        return nullptr;
    }
    const bool forced = call.argCount == 3 && is(call.args[2], "yes");
    if ((call.argCount != 2 && !forced) || !is(call.args[0], "fast"))
        return "expected: [fast <2-600> [yes] | normal]";
    static_assert(FastClock::kMinFactor == 2 && FastClock::kMaxFactor == 600,
                  "update the usage and error texts");
    uint32_t factor = 0;
    if (!parseUint(call.args[1], factor) || factor < FastClock::kMinFactor ||
        factor > FastClock::kMaxFactor)
        return "factor must be 2 to 600";
    if (fast.on()) return "the fast clock is already on: clock normal first";
    if (!control.sensor.injected()) return "inject a fake reading first";
    // Not even forced: the restart would lose a finishing that is not saved yet.
    if (control.finishing || (call.info.grows != nullptr && call.info.grows->finishing()))
        return "the grow is being finished";
    if (control.grow && !forced)
        return "a grow is on and would not be looked after: clock fast <factor> yes";
    control.startFast(call.realMs, factor);
    return nullptr;
}

inline const char* banner(Call& call)
{
    if (call.argCount != 0) return "takes no arguments";
    call.action = Action::Banner;
    return nullptr;
}

inline const char* reboot(Call& call)
{
    if (call.argCount != 0) return "takes no arguments";
    call.action = Action::Reboot;
    return nullptr;
}

inline const char* help(Call& call);

static_assert(kMaxFansS == 600 && kMaxMisterS == 120 && kMaxInjectS == 600,
              "update the usage and error texts");

constexpr Verb kVerbs[] = {
    {"help", "help", help, 0},
    {"status", "status", status, 0},
    {"banner", "banner", banner, 0},
    {"sensor", "sensor", sensor, 0},
    {"outputs", "outputs", outputs, 0},
    {"fans", "fans on <1-600 s> | off", fans, 8},
    {"mister", "mister on <1-120 s> | off", mister, 8},
    {"alerts", "alerts [<fault> | test <fault> [s] | test off]", alerts, 0},
    {"light", "light [<state> [1-30 s] | auto]", light, 0},
    {"inject", "inject reading <C> <%RH> [1-600 s] | fail [1-600 s] | off", inject, 8},
    {"climate", "climate", climate, 0},
    {"explain", "explain", explain, 0},
    {"rules", "rules [1-7]", rules, 1},
    {"grow", "grow [start <name>|stop|on|off|finish]", grow, 0},
    {"note", "note add <text> | set <id> <text>", diaryVerb<note>},
    {"picking", "picking add <g> | set <id> <g>", diaryVerb<picking>},
    {"diary", "diary [after] | delete <id>", diaryVerb<diary>},
    {"flushes", "flushes", diaryVerb<flushes>},
    {"report", "report [list] | read <n> | delete <n> yes", diaryVerb<report>},
    {"override", "override fans|mister on|off <s> | auto", overrideOutput, 8},
    {"refilled", "refilled", refilled, 0},
    {"settings", "settings [name]", settings, 1},
    {"set", "set <name> <value> | set defaults yes", set},
    {"history", "history [status] | read <log> [from] | fill <log> <n> | clear yes", history, 0},
    {"wifi", "wifi [add <ssid> [pw] | remove <ssid> | scan [results] | portal | loss <s>|off]",
     network<NetConsole::wifi<Reply>>, 0},
    {"name", "name [new]", network<NetConsole::name<Reply>>, 0},
    {"time", "time [set <unix>]", network<NetConsole::time<Reply>>, 0},
    {"timezone", "timezone [zone]", network<NetConsole::timezone<Reply>>, 0},
    {"telegram", "telegram [token <t> | code | test | commands on|off | off]", telegram},
    {"clock", "clock [fast <2-600> [yes] | normal]", clock, 8},
    {"reboot", "reboot", reboot, 0},
};

inline const char* help(Call& call)
{
    if (call.argCount != 0) return "takes no arguments";
    const char* separator = ",\"verbs\":[";
    for (const Verb& verb : kVerbs)
    {
        call.reply.add("%s\"%s\"", separator, verb.usage);
        separator = ",";
    }
    call.reply.add("]");
    return nullptr;
}
}  // namespace detail

// The reply for a line that never became a command.
inline void reject(const char* reason, char* out, uint32_t outSize)
{
    snprintf(out, outSize, "{\"ok\":false,\"error\":\"%s\"}", reason);
}

// Runs one line. `line` may start with "#<number> ", which the reply echoes as "id". out gets the
// reply, or stays empty for a blank line. outSize is at least kReplySize.
inline Action handle(const char* line, uint32_t nowMs, Control& control, const DeviceInfo& info,
                     char* out, uint32_t outSize)
{
    constexpr uint32_t kMaxWords = 8;  // id, verb and six arguments
    char text[LineReader::kCapacity];
    out[0] = '\0';
    if (std::strlen(line) >= sizeof(text))
    {
        reject("line too long", out, outSize);
        return Action::None;
    }
    std::strcpy(text, line);

    const char* words[kMaxWords];
    uint32_t count = 0;
    const char* broken = detail::split(text, words, kMaxWords, count);
    if (broken != nullptr)
    {
        reject(broken, out, outSize);
        return Action::None;
    }
    if (count == 0) return Action::None;

    uint32_t first = 0;
    uint32_t id = 0;
    const bool hasId = words[0][0] == '#';
    if (hasId)
    {
        if (!detail::parseUint(words[0] + 1, id))
        {
            reject("bad id", out, outSize);
            return Action::None;
        }
        first = 1;
    }

    const detail::Verb* verb = nullptr;
    for (const detail::Verb& candidate : detail::kVerbs)
        if (first < count && detail::is(words[first], candidate.name)) verb = &candidate;

    Reply reply(out, outSize);
    const auto begin = [&](bool ok)
    {
        reply.clear();
        reply.add("{\"ok\":%s", ok ? "true" : "false");
        if (hasId) reply.add(",\"id\":%" PRIu32, id);
        if (verb != nullptr) reply.add(",\"cmd\":\"%s\"", verb->name);
    };

    const char* error = "unknown command, try help";
    Action action = Action::None;
    if (verb != nullptr)
    {
        begin(true);
        detail::Call call{words + first + 1,
                          count - first - 1,
                          control.timeMs(nowMs),
                          nowMs,
                          control,
                          info,
                          reply,
                          Action::None};
        // On the fast clock only what reads, or acts on the simulation: nothing that is saved.
        const bool refused =
            control.fast.on() && static_cast<int32_t>(call.argCount) > verb->fastArgs;
        error = refused ? "not on the fast clock: clock normal first" : verb->run(call);
        if (error == nullptr)
        {
            reply.add("}");
            if (!reply.overflow()) return call.action;
            error = "reply too long";
            action = call.action;
        }
    }
    begin(false);
    reply.add(",\"error\":\"%s\"}", error);
    return action;
}
}  // namespace Console
