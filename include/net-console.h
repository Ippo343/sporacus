#pragma once

// The console's `wifi`, `name`, `time` and `timezone` commands (docs/console-wifi.md). A password
// is taken and never written into a reply.

#include <cinttypes>
#include <cstdint>
#include <cstring>

#include "net-core.h"

namespace NetConsole
{
// The length of the UTF-8 character at `text`, 0 if the bytes there are not one.
inline uint32_t utf8Length(const char* text)
{
    const uint8_t* const c = reinterpret_cast<const uint8_t*>(text);
    if (c[0] < 0x80) return 1;
    const uint32_t more = c[0] >= 0xC2 && c[0] <= 0xDF   ? 1
                          : c[0] >= 0xE0 && c[0] <= 0xEF ? 2
                          : c[0] >= 0xF0 && c[0] <= 0xF4 ? 3
                                                         : 0;
    if (more == 0) return 0;
    // Neither overlong, nor a surrogate, nor past U+10FFFF.
    const uint8_t low = c[0] == 0xE0 ? 0xA0 : c[0] == 0xF0 ? 0x90 : 0x80;
    const uint8_t high = c[0] == 0xED ? 0x9F : c[0] == 0xF4 ? 0x8F : 0xBF;
    if (c[1] < low || c[1] > high) return 0;
    for (uint32_t i = 2; i <= more; ++i)
        if (c[i] < 0x80 || c[i] > 0xBF) return 0;
    return more + 1;
}

// Network names are anyone's bytes.
inline void quote(const char* text, char* out)  // out holds 6 * 32 + 1
{
    for (; *text != '\0'; ++text)
    {
        const uint8_t byte = static_cast<uint8_t>(*text);
        if (byte == '"' || byte == '\\') *out++ = '\\';
        if (byte < 0x20 || byte == 0x7F || utf8Length(text) == 0)
            out += snprintf(out, 7, "\\u%04x", byte);
        else
        {
            for (uint32_t n = utf8Length(text); n > 1; --n) *out++ = *text++;
            *out++ = *text;
        }
    }
    *out = '\0';
}

template <class Reply>
void addText(Reply& reply, const char* format, const char* text)
{
    char quoted[6 * 32 + 1];
    quote(text, quoted);
    reply.add(format, quoted);
}

inline const char* failureName(JoinFailure failure)
{
    constexpr const char* kNames[] = {"", "not-found", "wrong-password", "timeout", "failed"};
    return kNames[static_cast<uint8_t>(failure)];
}

inline const char* sourceName(ClockSource source)
{
    constexpr const char* kNames[] = {"unknown", "phone", "ntp"};
    return kNames[static_cast<uint8_t>(source)];
}

template <class Reply>
void status(const NetCore& net, Reply& reply)
{
    const NetStatus s = net.status();
    reply.add(",\"state\":\"%s\",\"ap\":%s",
              s.connected    ? "connected"
              : s.connecting ? "connecting"
                             : "offline",
              s.accessPoint ? "true" : "false");
    addText(reply, ",\"network\":\"%s\"", s.network);
    reply.add(",\"ip\":\"%u.%u.%u.%u\",\"rssi\":%d", static_cast<unsigned>(s.ip & 255),
              static_cast<unsigned>(s.ip >> 8 & 255), static_cast<unsigned>(s.ip >> 16 & 255),
              static_cast<unsigned>(s.ip >> 24), s.rssi);
    reply.add(",\"next_try_s\":%" PRIu32 ",\"held\":%s", (net.nextTryMs() + 999) / 1000,
              net.connection().held() ? "true" : "false");
    const char* separator = ",\"saved\":[";
    for (uint32_t i = 0; i < net.networks.count; ++i)
    {
        reply.add("%s{", separator);
        addText(reply, "\"ssid\":\"%s\"", net.networks.list[i].ssid);
        reply.add(",\"open\":%s,\"failed\":\"%s\"}",
                  net.networks.list[i].password[0] == '\0' ? "true" : "false",
                  failureName(net.connection().result(i)));
        separator = ",";
    }
    reply.add(net.networks.count == 0 ? ",\"saved\":[]" : "]");
}

template <class Reply>
void scanResults(const NetCore& net, Reply& reply)
{
    if (net.scanState() != NetCore::Scan::Done)
    {
        reply.add(",\"found\":null");
        return;
    }
    reply.add(",\"found\":[");
    // Whole entries only: a long list is cut rather than lost.
    for (uint32_t i = 0; i < net.scanCount() && reply.left() > 260; ++i)
    {
        const NetCore::Found& found = net.scanned(i);
        reply.add(i == 0 ? "{" : ",{");
        addText(reply, "\"ssid\":\"%s\"", found.ssid);
        reply.add(",\"rssi\":%d,\"open\":%s}", found.rssi, found.open ? "true" : "false");
    }
    reply.add("]");
}

template <class Reply>
const char* wifi(const char* const* args, uint32_t count, NetCore& net, Reply& reply)
{
    const char* const usage =
        "expected: [add <ssid> [password] | remove <ssid> | scan [results] | portal | loss "
        "<s>|off]";
    if (count == 0)
    {
        status(net, reply);
        return nullptr;
    }
    const auto is = [&](const char* word) { return std::strcmp(args[0], word) == 0; };
    if (is("add") && (count == 2 || count == 3))
        return net.addNetwork(args[1], count == 3 ? args[2] : "");
    if (is("remove") && count == 2)
        return net.removeNetwork(args[1]) ? nullptr : "not a saved network";
    if (is("scan") && count == 1)
    {
        net.startScan();
        return nullptr;
    }
    if (is("scan") && count == 2 && std::strcmp(args[1], "results") == 0)
    {
        scanResults(net, reply);
        return nullptr;
    }
    if (is("portal") && count == 1)
    {
        net.portalActivity();
        return nullptr;
    }
    if (is("loss") && count == 2)
    {
        if (std::strcmp(args[1], "off") == 0)
        {
            net.simulateLoss(0);
            return nullptr;
        }
        uint32_t seconds = 0;
        for (const char* c = args[1]; seconds <= NetCore::kMaxLossS; ++c)
        {
            if (*c == '\0') break;
            if (*c < '0' || *c > '9') return "seconds must be 1 to 86400";
            seconds = seconds * 10 + static_cast<uint32_t>(*c - '0');
        }
        if (seconds < 1 || seconds > NetCore::kMaxLossS) return "seconds must be 1 to 86400";
        net.simulateLoss(seconds);
        return nullptr;
    }
    return usage;
}

template <class Reply>
const char* name(const char* const* args, uint32_t count, NetCore& net, Reply& reply)
{
    if (count > 1) return "expected: [name], in quotes if it has spaces";
    if (count == 1)
    {
        const char* error = net.setName(args[0]);
        if (error != nullptr) return error;
    }
    char label[DeviceName::kSize];
    DeviceName::hostLabel(net.name(), label);
    addText(reply, ",\"name\":\"%s\"", net.name());
    reply.add(",\"host\":\"%s.local\"", label);
    return nullptr;
}

template <class Reply>
void addTime(const NetCore& net, Reply& reply)
{
    const uint32_t unixS = net.unixNow();
    reply.add(",\"source\":\"%s\"", sourceName(net.clock().source()));
    if (unixS == 0)
        reply.add(",\"unix\":null");
    else
        reply.add(",\"unix\":%" PRIu32, unixS);
    reply.add(",\"timezone\":\"%s\"", net.zone());
    const int32_t local = net.localSeconds();
    if (local < 0)
        reply.add(",\"local\":null");
    else
        reply.add(",\"local\":\"%02d:%02d:%02d\",\"utc_offset_s\":%" PRId32,
                  static_cast<int>(local / 3600), static_cast<int>(local / 60 % 60),
                  static_cast<int>(local % 60), net.utcOffset());
}

template <class Reply>
const char* time(const char* const* args, uint32_t count, NetCore& net, Reply& reply)
{
    if (count == 2 && std::strcmp(args[0], "set") == 0)
    {
        uint64_t unixS = 0;
        for (const char* c = args[1]; *c != '\0'; ++c)
        {
            if (*c < '0' || *c > '9' || unixS > UINT32_MAX) return "not a Unix time in seconds";
            unixS = unixS * 10 + static_cast<uint32_t>(*c - '0');
        }
        if (unixS > UINT32_MAX || !net.phoneTime(static_cast<uint32_t>(unixS)))
            return "refused: not a real time, or NTP has set the clock";
    }
    else if (count != 0)
        return "expected: [set <unix seconds>]";
    addTime(net, reply);
    return nullptr;
}

template <class Reply>
const char* timezone(const char* const* args, uint32_t count, NetCore& net, Reply& reply)
{
    if (count > 1) return "expected: [zone]";
    if (count == 1 && !net.setZone(args[0])) return "unknown zone, see include/tz-table.h";
    addTime(net, reply);
    return nullptr;
}
}  // namespace NetConsole
