#pragma once

// The console's `alerts` and `light` (docs/console-alerts.md). Each returns why it rejects the
// words, or nullptr.

#include <cinttypes>
#include <cstdint>
#include <cstring>

#include "alert-text.h"
#include "status-light.h"
#include "text-codec.h"

namespace AlertConsole
{
constexpr uint32_t kTestS = 60;
constexpr uint32_t kMaxTestS = 600;
constexpr uint32_t kMaxPreviewS = 30;

inline const char* kFaultNames[] = {"sensor", "tank", "cold", "hot", "dry", "crashes", "storage"};
static_assert(sizeof(kFaultNames) / sizeof(*kFaultNames) == kFaultCount);
inline const char* kKindNames[] = {"start", "reminder", "cleared", "summary", "outage"};
static_assert(sizeof(kKindNames) / sizeof(*kKindNames) ==
              static_cast<uint32_t>(AlertMessage::Kind::Outage) + 1);

inline bool findFault(const char* name, Fault& fault)
{
    for (uint32_t i = 0; i < kFaultCount; ++i)
        if (std::strcmp(name, kFaultNames[i]) == 0)
        {
            fault = static_cast<Fault>(i);
            return true;
        }
    return false;
}

// `seconds` stays as it is without a word; false if the word is not 1 to max.
inline bool optionalSeconds(const char* word, uint32_t max, uint32_t& seconds)
{
    if (word == nullptr) return true;
    uint32_t value = 0;
    if (!TextCodec::number(word, value) || value < 1 || value > max) return false;
    seconds = value;
    return true;
}

// A test of the fault of that name. Returns why not, or nullptr.
inline const char* startTest(Alerts& alerts, const char* name, uint32_t seconds)
{
    Fault fault = Fault::SensorFailed;
    if (!findFault(name, fault)) return "unknown fault";
    if (seconds < 1 || seconds > kMaxTestS) return "seconds must be 1 to 600";
    return alerts.startTest(fault, seconds * 1000) ? nullptr : "that fault, or another test, is on";
}

// The active faults and what is queued for Telegram.
template <typename Reply>
void list(const Alerts& alerts, Reply& reply)
{
    const char* separator = "";
    reply.add(",\"active\":[");
    for (uint32_t i = 0; i < kFaultCount; ++i)
    {
        const Fault fault = static_cast<Fault>(i);
        if (!alerts.active(fault)) continue;
        uint32_t since = 0;
        reply.add("%s{\"fault\":\"%s\"", separator, kFaultNames[i]);
        if (alerts.sinceS(fault, since))
            reply.add(",\"since_s\":%" PRIu32, since);
        else
            reply.add(",\"since_s\":null");  // before the last restart
        reply.add(",\"fake\":%s}", alerts.fake(fault) ? "true" : "false");
        separator = ",";
    }
    reply.add("],\"queued\":[");
    separator = "";
    AlertMessage m;
    for (uint32_t i = 0; i < Alerts::kOwedSlots; ++i)
    {
        if (!alerts.owed(i, m)) continue;
        reply.add("%s\"%s%s", separator, m.test ? "test " : "",
                  kKindNames[static_cast<uint8_t>(m.kind)]);
        if (m.kind != AlertMessage::Kind::Outage)
            reply.add(" %s", kFaultNames[static_cast<uint8_t>(m.fault)]);
        reply.add("\"");
        separator = ",";
    }
    reply.add("]");
}

// One fault's banner, and the message queued for it. Texts have nothing to escape.
template <typename Reply>
void show(const AlertText::Facts& facts, Fault fault, Reply& reply)
{
    if (facts.alerts.active(fault))
    {
        char text[AlertText::kBannerSize];
        Explain::Text out(text);
        AlertText::banner(facts, fault, out);
        reply.add(",\"title\":\"%s\",\"text\":\"%s\"", AlertText::title(facts.alerts, fault), text);
    }
    AlertMessage m;
    for (uint32_t i = 1; i < Alerts::kOwedSlots; ++i)
    {
        if (!facts.alerts.owed(i, m) || m.fault != fault) continue;
        char text[AlertText::kMessageSize];
        Explain::Text out(text);
        AlertText::message(facts, m, out);
        reply.add(",\"message\":\"%s\"", text);
        return;
    }
}

template <typename Reply>
const char* alerts(const char* const* args, uint32_t count, Control& control, int32_t clockS,
                   Reply& reply)
{
    Alerts& engine = control.alerts;
    Fault fault = Fault::SensorFailed;
    if (count == 0)
    {
        list(engine, reply);
        return nullptr;
    }
    if (count == 1 && findFault(args[0], fault))
    {
        const ClimateSettings limits =
            Climate::sanitized(control.settings, control.sensorTopTenths);
        show({engine, limits, clockS}, fault, reply);
        return nullptr;
    }
    const char* const usage = "expected: [<fault> | test <fault> [seconds] | test off]";
    if (std::strcmp(args[0], "test") != 0 || count < 2 || count > 3) return usage;
    if (count == 2 && std::strcmp(args[1], "off") == 0)
    {
        engine.stopTest();
        return nullptr;
    }
    uint32_t seconds = kTestS;
    if (!optionalSeconds(count == 3 ? args[2] : nullptr, kMaxTestS, seconds)) seconds = 0;
    return startTest(engine, args[1], seconds);
}

template <typename Reply>
const char* light(const char* const* args, uint32_t count, uint32_t nowMs, Control& control,
                  bool accessPoint, Reply& reply)
{
    if (count > 2) return "expected: [<state> [seconds] | auto]";
    if (count == 1 && std::strcmp(args[0], "auto") == 0)
        control.lightPreview.stop();
    else if (count > 0)
    {
        uint32_t i = 0;
        while (i <= static_cast<uint32_t>(Light::Good) &&
               std::strcmp(args[0], StatusLight::name(static_cast<Light>(i))) != 0)
            ++i;
        if (i > static_cast<uint32_t>(Light::Good)) return "unknown state";
        uint32_t seconds = 5;
        if (!optionalSeconds(count == 2 ? args[1] : nullptr, kMaxPreviewS, seconds))
            return "seconds must be 1 to 30";
        control.previewLight = static_cast<Light>(i);
        control.lightPreview.start(nowMs, seconds * 1000);
    }
    reply.add(",\"state\":\"%s\",\"preview\":%s,\"brightness\":%" PRId32,
              StatusLight::name(StatusLight::state(control, accessPoint)),
              control.lightPreview.running() ? "true" : "false", control.settings.light);
    return nullptr;
}
}  // namespace AlertConsole
