#pragma once

// The console's `wifi`, `name`, `time` and `timezone` commands (docs/console-wifi.md). A password
// is taken and never written into a reply.

#include <cinttypes>
#include <cstdint>
#include <cstring>

#include "net-core.h"
#include "text-codec.h"

namespace NetConsole
{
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

inline const char* stateName(const NetStatus& s)
{
    return s.connected ? "connected" : s.connecting ? "connecting" : "offline";
}

template <class Reply>
void status(const NetCore& net, Reply& reply)
{
    const NetStatus s = net.status();
    reply.add(",\"state\":\"%s\",\"ap\":%s", stateName(s), s.accessPoint ? "true" : "false");
    reply.add(",\"network\":");
    TextCodec::quoted(reply, s.network);
    reply.add(",\"ip\":\"%s\",\"rssi\":%d", TextCodec::Ip(s.ip).text, s.rssi);
    reply.add(",\"next_try_s\":%" PRIu32 ",\"held\":%s", (net.nextTryMs() + 999) / 1000,
              net.connection().held() ? "true" : "false");
    const char* separator = ",\"saved\":[";
    for (uint32_t i = 0; i < net.networks.count; ++i)
    {
        reply.add("%s{\"ssid\":", separator);
        TextCodec::quoted(reply, net.networks.list[i].ssid);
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
        reply.add("%s{\"ssid\":", i == 0 ? "" : ",");
        TextCodec::quoted(reply, found.ssid);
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
        const char* text = args[1];
        if (!TextCodec::number(text, '\0', seconds) || seconds < 1 || seconds > NetCore::kMaxLossS)
            return "seconds must be 1 to 86400";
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
    reply.add(",\"name\":");
    TextCodec::quoted(reply, net.name());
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
        uint32_t unixS = 0;
        const char* text = args[1];
        if (!TextCodec::number(text, '\0', unixS)) return "not a Unix time in seconds";
        if (!net.phoneTime(unixS)) return "refused: not a real time, or NTP has set the clock";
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
