#pragma once

// The serial console's commands: one line in, one line of JSON out. To add a verb, write a handler
// and give it a row in kVerbs (and in docs/console.md).

#include <cinttypes>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "control.h"

namespace Console
{
constexpr uint32_t kReplySize = 768;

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
    uint32_t nowMs;
    Control& control;
    const DeviceInfo& info;
    Reply& reply;
    Action action;
};

// Returns why the command is rejected, or nullptr.
using Handler = const char* (*)(Call&);

struct Verb
{
    const char* name;
    const char* usage;
    Handler run;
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
                   call.info.version, call.nowMs, call.info.resetReason);
    call.reply.add(",\"free_heap\":%" PRIu32 ",\"sensor_source\":\"%s\",\"inject_left_s\":%" PRIu32,
                   call.info.freeHeap, call.control.sensor.injected() ? "injected" : "real",
                   wholeSeconds(call.control.sensor.leftMs(call.nowMs)));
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
    call.reply.add(",\"fans\":{\"requested\":%s,\"on\":%s,\"reason\":\"%s\",\"left_s\":%" PRIu32
                   "}",
                   asked.fans ? "true" : "false", got.fans ? "true" : "false",
                   reasonName(got.fansReason), wholeSeconds(call.control.fans.leftMs(call.nowMs)));
    call.reply.add(
        ",\"mister\":{\"requested\":%s,\"on\":%s,\"reason\":\"%s\",\"left_s\":%" PRIu32 "}",
        asked.mister ? "true" : "false", got.mister ? "true" : "false",
        reasonName(got.misterReason), wholeSeconds(call.control.mister.leftMs(call.nowMs)));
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

inline const char* inject(Call& call)
{
    if (call.argCount == 1 && is(call.args[0], "off"))
    {
        call.control.sensor.clear();
        return nullptr;
    }
    const bool reading = call.argCount >= 1 && is(call.args[0], "reading");
    const bool failure = call.argCount >= 1 && is(call.args[0], "fail");
    const uint32_t fixed = reading ? 3 : 1;  // arguments before the optional seconds
    if ((!reading && !failure) || call.argCount < fixed || call.argCount > fixed + 1)
        return "expected: reading <C> <%RH> [seconds] | fail [seconds] | off";
    uint32_t seconds = kMaxInjectS;
    if (call.argCount > fixed && !parseSeconds(call.args[fixed], kMaxInjectS, seconds))
        return "seconds must be 1 to 600";
    if (failure)
    {
        call.control.sensor.injectFailure(call.nowMs, seconds * 1000);
        return nullptr;
    }
    int32_t temperature = 0;
    int32_t humidity = 0;
    if (!parseTenths(call.args[1], temperature) || temperature < -400 || temperature > 800)
        return "temperature must be -40 to 80";
    if (!parseTenths(call.args[2], humidity) || humidity < 0 || humidity > 1000)
        return "humidity must be 0 to 100";
    call.control.sensor.injectReading(call.nowMs, seconds * 1000, static_cast<int16_t>(temperature),
                                      static_cast<uint16_t>(humidity));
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
    {"help", "help", help},
    {"status", "status", status},
    {"banner", "banner", banner},
    {"sensor", "sensor", sensor},
    {"outputs", "outputs", outputs},
    {"fans", "fans on <1-600 s> | off", fans},
    {"mister", "mister on <1-120 s> | off", mister},
    {"inject", "inject reading <C> <%RH> [1-600 s] | fail [1-600 s] | off", inject},
    {"reboot", "reboot", reboot},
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
    constexpr uint32_t kMaxWords = 6;  // id, verb and four arguments
    char text[128];
    out[0] = '\0';
    if (std::strlen(line) >= sizeof(text))
    {
        reject("line too long", out, outSize);
        return Action::None;
    }
    std::strcpy(text, line);

    const char* words[kMaxWords];
    uint32_t count = 0;
    for (char* c = text; *c != '\0';)
    {
        if (*c == ' ' || *c == '\t')
        {
            *c++ = '\0';
            continue;
        }
        if (count == kMaxWords)
        {
            reject("too many words", out, outSize);
            return Action::None;
        }
        words[count++] = c;
        while (*c != '\0' && *c != ' ' && *c != '\t') ++c;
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
        detail::Call call{words + first + 1, count - first - 1, nowMs, control, info, reply,
                          Action::None};
        error = verb->run(call);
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
