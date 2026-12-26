#pragma once

// The console's `history` command (docs/console-history.md). A reply holds one page of a log, read
// without waiting: a bounded number of slots, and nothing at all while flash is being written.

#include <cinttypes>
#include <cstdint>
#include <cstring>

#include "climate-settings.h"
#include "history-port.h"

namespace HistoryConsole
{
constexpr uint32_t kMaxFill = 10000;
constexpr uint32_t kStepsPerPage = 10;  // of LogWalker::kSlotsPerStep slots each
// Characters: the longest entry, and what follows the last one.
constexpr uint32_t kMaxEntry = 160;
constexpr uint32_t kPageEnd = 80;

constexpr const char* kLogNames[kLogs] = {"fine", "medium", "coarse", "events"};

inline const char* kindName(EventKind kind)
{
    constexpr const char* kNames[] = {
        "?",    "pulse", "fan-run",  "override",   "override-end", "fault", "fault-end", "setting",
        "boot", "clock", "refilled", "grow-start", "grow-finish",  "note",  "harvest",   "outage"};
    static_assert(sizeof(kNames) / sizeof(*kNames) == static_cast<uint32_t>(EventKind::Outage) + 1);
    const uint32_t i = static_cast<uint32_t>(kind);
    return i < sizeof(kNames) / sizeof(*kNames) ? kNames[i] : kNames[0];
}

inline bool number(const char*& text, char end, uint32_t& value)
{
    uint64_t sum = 0;
    const char* const start = text;
    for (; *text >= '0' && *text <= '9' && sum <= UINT32_MAX; ++text)
        sum = sum * 10 + static_cast<uint32_t>(*text - '0');
    value = static_cast<uint32_t>(sum);
    if (text == start || sum > UINT32_MAX || *text != end) return false;
    if (end != '\0') ++text;
    return true;
}

// "seq:slot:boot:uptime", as a page's "next" gives it.
inline bool parsePosition(const char* text, HistoryPosition& at)
{
    return number(text, ':', at.seq) && number(text, ':', at.slot) && number(text, ':', at.boot) &&
           number(text, '\0', at.uptimeS);
}

template <typename Reply>
void addEntry(Reply& reply, const char* separator, Tier tier, const HistoryEntry& e)
{
    const Sample& s = e.sample;
    reply.add("%s[%" PRIu32 ",%" PRIu32 ",%" PRIu32 ",%d", separator, e.boot, e.uptimeS, e.unixS,
              e.gap ? 1 : 0);
    if (!s.valid)
        reply.add(",null,null,%u,%u]", s.fansS, s.misterS);
    else if (spec(tier).extremes)
        reply.add(",%d,%u,%u,%u,%d,%d,%u,%u]", s.temperature, s.humidity, s.fansS, s.misterS,
                  s.temperatureMin, s.temperatureMax, s.humidityMin, s.humidityMax);
    else
        reply.add(",%d,%u,%u,%u]", s.temperature, s.humidity, s.fansS, s.misterS);
}

template <typename Reply>
void addEntry(Reply& reply, const char* separator, const EventEntry& e)
{
    const Event& event = e.event;
    reply.add("%s[%" PRIu32 ",%" PRIu32 ",%" PRIu32 ",%d,\"%s\",", separator, e.boot, event.uptimeS,
              e.unixS, event.fake ? 1 : 0, kindName(event.kind));
    if (event.kind == EventKind::Setting)
    {
        const bool known = event.code < sizeof(kSettings) / sizeof(*kSettings);
        reply.add("\"%s\",%d,%d", known ? kSettings[event.code].name : "?", event.before,
                  event.after);
        // The name is clean of quotes, backslashes and control characters.
        if (event.source == SettingSource::Telegram)
            reply.add(",\"telegram\",\"%s\"]", event.who);
        else
            reply.add(event.source == SettingSource::Web ? ",\"web\"]" : ",\"console\"]");
    }
    else
        reply.add("%u,%u]", event.code, event.value);
}

template <typename Reader, typename Entry, typename Reply, typename Add>
void addPage(Reply& reply, Reader& reader, Entry& entry, const HistoryPosition& from, Add&& add)
{
    // Resuming rereads its sector from the start: go on until past where it left off.
    const auto moved = [&]()
    { return reader.position().seq != from.seq || reader.position().slot != from.slot; };
    reply.add(",\"entries\":[");
    const char* separator = "";
    bool end = false;
    for (uint32_t steps = 0;
         (steps < kStepsPerPage || !moved()) && !end && reply.left() >= kMaxEntry + kPageEnd;)
    {
        const LogWalker::Step step = reader.next(entry);
        if (step == LogWalker::Step::Entry)
        {
            add(separator);
            separator = ",";
            continue;
        }
        end = step == LogWalker::Step::End;
        ++steps;
    }
    const HistoryPosition at = reader.position();
    reply.add("],\"next\":\"%" PRIu32 ":%" PRIu32 ":%" PRIu32 ":%" PRIu32 "\",\"end\":%s", at.seq,
              at.slot, at.boot, at.uptimeS, end ? "true" : "false");
}

template <typename Reply>
void addStatus(Reply& reply, const History& history, HistoryPort& port)
{
    reply.add(",\"boot\":%" PRIu32 ",\"clock_offset\":%" PRIu32 ",\"working\":%s", history.boot(),
              history.offset(), port.working() ? "true" : "false");
    reply.add(",\"dropped\":%" PRIu32 ",\"errors\":%" PRIu32, port.dropped(), port.errors());
    // Per log: oldest and newest sector number, slots used in the newest.
    for (uint32_t i = 0; i < kLogs; ++i)
    {
        const RingLog& log = i < kTiers ? history.log(static_cast<Tier>(i)) : history.events();
        reply.add(",\"%s\":[%" PRIu32 ",%" PRIu32 ",%" PRIu32 "]", kLogNames[i],
                  log.newestSeq() == 0 ? 0 : log.oldestSeq(), log.newestSeq(), log.head());
    }
}

// The words after "history". Returns why they are rejected, or nullptr.
template <typename Reply>
const char* run(const char* const* args, uint32_t count, uint32_t uptimeS, HistoryPort* port,
                Reply& reply)
{
    const char* const usage =
        "expected: [status] | read <log> [from] | fill <log> <count> | clear yes";
    const char* const busy = "history is busy or unavailable, try again";
    const auto is = [&](uint32_t i, const char* word)
    { return i < count && std::strcmp(args[i], word) == 0; };
    const bool status = count == 0 || (count == 1 && is(0, "status"));
    const bool read = is(0, "read") && (count == 2 || count == 3);
    const bool fill = is(0, "fill") && count == 3;
    if (is(0, "clear"))
    {
        if (count != 2 || !is(1, "yes")) return "this erases the history: history clear yes";
        return port != nullptr && port->clear() ? nullptr : busy;
    }
    if (!status && !read && !fill) return usage;

    uint32_t log = 0;
    if (read || fill)
    {
        while (log < kLogs && !is(1, kLogNames[log])) ++log;
        if (log == kLogs) return "log must be fine, medium, coarse or events";
    }
    if (fill)
    {
        const char* text = args[2];
        uint32_t records = 0;
        if (!number(text, '\0', records) || records < 1 || records > kMaxFill)
            return "count must be 1 to 10000";
        return port != nullptr && port->fill(log, records, uptimeS) ? nullptr : busy;
    }
    HistoryPosition from;
    if (read && count == 3 && !parsePosition(args[2], from))
        return "from must be the next of an earlier page";

    History* const history = port == nullptr ? nullptr : port->acquire();
    if (history == nullptr) return busy;
    if (status)
        addStatus(reply, *history, *port);
    else if (log < kTiers)
    {
        const Tier tier = static_cast<Tier>(log);
        HistoryReader reader(*history, tier, from);
        HistoryEntry entry;
        addPage(reply, reader, entry, from,
                [&](const char* separator) { addEntry(reply, separator, tier, entry); });
    }
    else
    {
        EventReader reader(*history, from);
        EventEntry entry;
        addPage(reply, reader, entry, from,
                [&](const char* separator) { addEntry(reply, separator, entry); });
    }
    port->release();
    return nullptr;
}
}  // namespace HistoryConsole
