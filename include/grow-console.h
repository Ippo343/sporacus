#pragma once

// The diary and report console commands (docs/console-grow.md). One page or chunk per reply,
// read without waiting; changes are queued for the history task.

#include <cinttypes>
#include <cstdint>
#include <cstring>

#include "grow-lifecycle.h"
#include "history-console.h"
#include "report-csv.h"

namespace GrowConsole
{
constexpr uint32_t kChunk = 350;      // of CSV text
constexpr uint32_t kEntryRoom = 600;  // the longest diary entry, escaped, and the page's end

template <typename Reply>
void addString(Reply& reply, const char* text, uint32_t length)
{
    char out[2 * kChunk + 1];
    uint32_t n = 0;
    for (uint32_t i = 0; i < length && n + 2 < sizeof(out); ++i)
    {
        const char c = text[i];
        if (c == '"' || c == '\\' || c == '\r' || c == '\n') out[n++] = '\\';
        out[n++] = c == '\r' ? 'r' : c == '\n' ? 'n' : c;
    }
    out[n] = '\0';
    reply.add("\"%s\"", out);
}

// A unix time, or "-" for none given.
inline bool parseDate(const char* text, uint32_t& unixS)
{
    unixS = 0;
    if (std::strcmp(text, "-") == 0) return true;
    return HistoryConsole::number(text, '\0', unixS) && unixS != 0;
}

inline bool parseId(const char* text, uint32_t& value)
{
    return HistoryConsole::number(text, '\0', value);
}

inline const char* edit(GrowLifecycle& grows, DiaryOp& op, const GrowLifecycle::Now& now, bool grow)
{
    if (!grow) return "no grow is on";
    if (grows.finishing()) return "the grow is being finished";
    if (grows.clearPending() || now.boot == 0) return "not ready yet, try again";
    op.boot = now.boot;
    op.uptimeS = now.uptimeS;
    return grows.withStore([&](GrowStore& store) { return store.edit(op); });
}

// "note add <text> [date]" or "note set <id> <text|-> [date]".
inline const char* note(const char* const* args, uint32_t count, GrowLifecycle& grows,
                        const GrowLifecycle::Now& now, bool grow)
{
    const char* const usage = "expected: add <text> [unix] | set <id> <text|-> [unix|-]";
    DiaryOp op;
    uint32_t at = 0;  // of the text
    if (count >= 2 && std::strcmp(args[0], "add") == 0)
        at = 1;
    else if (count >= 3 && std::strcmp(args[0], "set") == 0)
    {
        uint32_t id = 0;
        if (!parseId(args[1], id) || id == 0 || id > UINT16_MAX) return "no such entry";
        op.kind = DiaryOp::Kind::Edit;
        op.id = static_cast<uint16_t>(id);
        at = 2;
    }
    if (at == 0 || count > at + 2) return usage;
    if (std::strlen(args[at]) >= kNoteSize) return "text too long (240 bytes)";
    if (op.kind == DiaryOp::Kind::Add || std::strcmp(args[at], "-") != 0)
        std::strcpy(op.text, args[at]);
    if (count == at + 2 && !parseDate(args[at + 1], op.unixS)) return "date must be a unix time";
    return edit(grows, op, now, grow);
}

// "picking add <grams> [date] [flush]" or "picking set <id> <grams|-> [date] [flush]".
inline const char* picking(const char* const* args, uint32_t count, GrowLifecycle& grows,
                           const GrowLifecycle::Now& now, bool grow)
{
    const char* const usage =
        "expected: add <grams> [unix|-] [flush] | set <id> <grams|-> [unix|-] [flush]";
    DiaryOp op;
    op.type = DiaryType::Picking;
    uint32_t at = 0;  // of the grams
    if (count >= 2 && std::strcmp(args[0], "add") == 0)
        at = 1;
    else if (count >= 3 && std::strcmp(args[0], "set") == 0)
    {
        uint32_t id = 0;
        if (!parseId(args[1], id) || id == 0 || id > UINT16_MAX) return "no such entry";
        op.kind = DiaryOp::Kind::Edit;
        op.id = static_cast<uint16_t>(id);
        at = 2;
    }
    if (at == 0 || count > at + 3) return usage;
    const bool keep = op.kind == DiaryOp::Kind::Edit && std::strcmp(args[at], "-") == 0;
    if (!keep && (!parseId(args[at], op.grams) || op.grams == 0 || op.grams > kMaxGrams))
        return "grams must be 1 to 60000";
    if (count > at + 1 && !parseDate(args[at + 1], op.unixS)) return "date must be a unix time";
    if (count > at + 2)
    {
        uint32_t flush = 0;
        if (!parseId(args[at + 2], flush) || flush < 1 || flush > kMaxFlush)
            return "flush must be 1 to 99";
        op.flush = static_cast<uint8_t>(flush);
    }
    return edit(grows, op, now, grow);
}

// "diary [after-id]" or "diary delete <id>".
template <typename Reply>
const char* diary(const char* const* args, uint32_t count, GrowLifecycle& grows,
                  const GrowLifecycle::Now& now, bool grow, Reply& reply)
{
    const char* const usage = "expected: [after-id] | delete <id>";
    if (count == 2 && std::strcmp(args[0], "delete") == 0)
    {
        uint32_t id = 0;
        if (!parseId(args[1], id) || id == 0 || id > UINT16_MAX) return "no such entry";
        DiaryOp op;
        op.kind = DiaryOp::Kind::Remove;
        op.id = static_cast<uint16_t>(id);
        return edit(grows, op, now, grow);
    }
    uint32_t after = 0;
    if (count > 1 || (count == 1 && !parseId(args[0], after))) return usage;
    return grows.withStore(
        [&](GrowStore& store) -> const char*
        {
            if (!store.mounted()) return "history is busy or unavailable, try again";
            const Diary& d = store.diary();
            reply.add(",\"busy\":%s", store.diaryIdle() ? "false" : "true");
            if (store.editError() != nullptr) reply.add(",\"failed\":\"%s\"", store.editError());
            reply.add(",\"entries\":[");
            const char* separator = "";
            uint32_t next = after;
            uint32_t i = 0;
            for (; i < d.count() && reply.left() > kEntryRoom; ++i)
            {
                const DiaryEntry& e = d.at(i);
                if (e.id <= after) continue;
                char text[kNoteSize];
                if (!d.readText(e, text)) return "flash error";
                constexpr const char* kNames[] = {"?", "note", "picking", "?", "final"};
                reply.add("%s[%u,\"%s\",%" PRIu32 ",%u,%u,", separator, e.id,
                          kNames[static_cast<uint8_t>(e.type) % 5], e.unixS, e.flush, e.grams);
                addString(reply, text, e.length);
                reply.add("]");
                separator = ",";
                next = e.id;
            }
            reply.add("],\"next\":%" PRIu32 ",\"end\":%s", next, i == d.count() ? "true" : "false");
            return nullptr;
        });
}

// The flushes of the current grow and which one a picking now would join.
template <typename Reply>
const char* flushes(uint32_t count, GrowLifecycle& grows, const GrowLifecycle::Now& now,
                    uint32_t startUnix, Reply& reply)
{
    if (count != 0) return "takes no arguments";
    return grows.withStore(
        [&](GrowStore& store) -> const char*
        {
            if (!store.mounted()) return "history is busy or unavailable, try again";
            const Diary& d = store.diary();
            uint32_t total = 0;
            uint32_t previous = startUnix;
            const char* separator = "";
            // [flush, grams, days since the start or the previous flush]
            reply.add(",\"flushes\":[");
            for (uint32_t flush = 1; flush <= kMaxFlush && reply.left() > 100; ++flush)
            {
                uint32_t grams = 0;
                uint32_t first = 0;
                for (uint32_t i = 0; i < d.count(); ++i)
                {
                    const DiaryEntry& e = d.at(i);
                    if (e.type != DiaryType::Picking || e.flush != flush) continue;
                    grams += e.grams;
                    if (e.unixS != 0 && (first == 0 || e.unixS < first)) first = e.unixS;
                }
                if (grams == 0) continue;
                total += grams;
                reply.add("%s[%" PRIu32 ",%" PRIu32 ",", separator, flush, grams);
                if (first != 0 && previous != 0 && first >= previous)
                    reply.add("%" PRIu32 "]", (first - previous) / 86400);
                else
                    reply.add("null]");
                previous = first;
                separator = ",";
            }
            reply.add("],\"total_g\":%" PRIu32 ",\"suggested\":%u", total,
                      d.suggestFlush(now.unixS));
            return nullptr;
        });
}

// "report", "report read <n> [row offset]", "report delete <n> yes".
template <typename Reply>
const char* report(const char* const* args, uint32_t count, GrowLifecycle& grows, Reply& reply)
{
    const char* const usage = "expected: [list [after]] | read <n> [row offset] | delete <n> yes";
    const auto is = [&](uint32_t i, const char* word)
    { return i < count && std::strcmp(args[i], word) == 0; };
    const bool list = count == 0 || (is(0, "list") && count <= 2);
    const bool read = is(0, "read") && (count == 2 || count == 4);
    const bool erase = is(0, "delete") && (count == 2 || count == 3);
    if (!list && !read && !erase) return usage;
    uint32_t seq = 0;
    if ((read || erase || count == 2) && !parseId(args[1], seq)) return usage;
    if (erase && !is(2, "yes")) return "this deletes a report: report delete <n> yes";
    ReportCsv::Cursor cursor;
    if (read && count == 4 && (!parseId(args[2], cursor.row) || !parseId(args[3], cursor.offset)))
        return usage;
    if (erase && grows.finishing()) return "the grow is being finished";

    return grows.withStore(
        [&](GrowStore& store) -> const char*
        {
            if (!store.mounted()) return "history is busy or unavailable, try again";
            const ReportStore& reports = store.reports();
            if (erase) return store.remove(seq);
            if (read)
            {
                const uint32_t slot = reports.find(seq);
                if (slot == kUnknown) return "no such report";
                ReportCsv csv(reports, slot);
                char chunk[kChunk];
                const uint32_t n = csv.read(cursor, chunk, sizeof(chunk));
                reply.add(",\"csv\":");
                addString(reply, chunk, n);
                reply.add(",\"row\":%" PRIu32 ",\"offset\":%" PRIu32 ",\"end\":%s", cursor.row,
                          cursor.offset, n == 0 ? "true" : "false");
                return nullptr;
            }
            // [n, name, start, end, grams], oldest first.
            reply.add(",\"count\":%" PRIu32 ",\"reports\":[", reports.count());
            const char* separator = "";
            uint32_t slot = reports.next(seq);
            for (; slot != kUnknown && reply.left() > 400; slot = reports.next(seq))
            {
                ReportSummary s;
                if (!reports.readSummary(slot, s)) return "flash error";
                seq = reports.info(slot).seq;
                reply.add("%s[%" PRIu32 ",", separator, seq);
                addString(reply, s.name, static_cast<uint32_t>(std::strlen(s.name)));
                reply.add(",%" PRIu32 ",%" PRIu32 ",%" PRIu32 "]", s.startUnix, s.endUnix, s.grams);
                separator = ",";
            }
            reply.add("],\"next\":%" PRIu32 ",\"end\":%s", seq,
                      slot == kUnknown ? "true" : "false");
            return nullptr;
        });
}
}  // namespace GrowConsole
