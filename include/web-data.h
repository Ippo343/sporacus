#pragma once

// What the app asks to read, each written as the tail of one reply: the settings table, the rules,
// the networks, the diary and the reports. A list that does not fit carries on from "next".
// Returns why not, or nullptr. Holds no secret: of a network only its name is read.

#include <cinttypes>
#include <cstdint>
#include <cstring>

#include "web-json.h"

namespace WebData
{
using Console::Reply;
using Console::detail::addSetting;
using Console::detail::addTenths;
using WebJson::boolean;
using WebJson::quoted;
using WebJson::text;

// Room the longest item and the reply's end need.
constexpr uint32_t kSettingRoom = 320;
constexpr uint32_t kDiaryRoom = 800;
constexpr uint32_t kReportRoom = 600;

inline void next(Reply& reply, bool more, uint32_t from)
{
    if (more)
        reply.add(",\"next\":%" PRIu32, from);
    else
        reply.add(",\"next\":null");
}

inline const char* settings(const ClimateSettings& values, uint32_t from, Reply& reply)
{
    uint32_t i = from;
    reply.add(",\"settings\":[");
    for (; i < kSettingsCount && reply.left() > kSettingRoom; ++i)
    {
        const SettingDef& def = kSettings[i];
        reply.add("%s{\"name\":\"%s\",\"group\":\"%s\",\"unit\":\"%s\"", i == from ? "" : ",",
                  def.name, kSettingGroups[i], Console::detail::unitName(def.unit));
        addSetting(reply, def, "value", values.*def.field);
        addSetting(reply, def, "default", def.def);
        addSetting(reply, def, "min", def.min);
        addSetting(reply, def, "max", def.max);
        addSetting(reply, def, "step", def.step);
        text(reply, "meaning", kSettingMeanings[i]);
        reply.add("}");
    }
    reply.add("]");
    next(reply, i < kSettingsCount, i);
    return nullptr;
}

inline const char* rules(const Explain::Facts& facts, uint32_t section, Reply& reply)
{
    if (section >= Explain::kRuleSections) return "no such section";
    reply.add(",\"sections\":%" PRIu32, Explain::kRuleSections);
    text(reply, "title", Explain::kRuleTitles[section]);
    const char* separator = "";
    reply.add(",\"items\":[");
    Explain::rules(facts, section,
                   [&](const Explain::Rule& rule)
                   {
                       reply.add("%s{\"kind\":\"%s\"", separator,
                                 rule.kind == Explain::RuleKind::Band     ? "band"
                                 : rule.kind == Explain::RuleKind::Bullet ? "bullet"
                                                                          : "text");
                       text(reply, "text", rule.text);
                       if (rule.kind == Explain::RuleKind::Band)
                       {
                           text(reply, "name", rule.name);
                           text(reply, "does", rule.action);
                           reply.add(",\"now\":%s", boolean(rule.now));
                       }
                       reply.add("}");
                       separator = ",";
                   });
    reply.add("]");
    return nullptr;
}

inline const char* wifi(const NetCore& net, Reply& reply)
{
    NetConsole::status(net, reply);
    reply.add(",\"scanning\":%s", boolean(net.scanState() == NetCore::Scan::Running));
    NetConsole::scanResults(net, reply);
    return nullptr;
}

// Entries with an id above `after`, lowest first; the first page also sums up the harvest.
inline const char* diary(const GrowStore& store, uint32_t after, uint32_t startUnix,
                         uint32_t unixNow, Reply& reply)
{
    const Diary& d = store.diary();
    if (after == 0)
    {
        uint32_t total = 0;
        uint32_t previous = startUnix;
        const char* separator = "";
        // [flush, grams, days since the start or the flush before]
        reply.add(",\"flushes\":[");
        for (uint32_t flush = 1; flush <= kMaxFlush && reply.left() > 2 * kDiaryRoom; ++flush)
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
        reply.add("],\"total_g\":%" PRIu32 ",\"suggested_flush\":%u", total,
                  d.suggestFlush(unixNow));
    }
    const char* separator = "";
    reply.add(",\"entries\":[");
    for (;;)
    {
        const DiaryEntry* found = nullptr;
        for (uint32_t i = 0; i < d.count(); ++i)
        {
            const DiaryEntry& e = d.at(i);
            if (e.id > after && (found == nullptr || e.id < found->id)) found = &e;
        }
        if (found == nullptr || reply.left() < kDiaryRoom)
        {
            reply.add("]");
            next(reply, found != nullptr, after);
            return nullptr;
        }
        char words[kNoteSize];
        if (!d.readText(*found, words)) return "flash error";
        after = found->id;
        reply.add("%s{\"entry\":%u,\"type\":\"%s\",\"date\":%" PRIu32, separator,
                  static_cast<unsigned>(found->id),
                  found->type == DiaryType::Picking     ? "picking"
                  : found->type == DiaryType::FinalNote ? "final"
                                                        : "note",
                  found->unixS);
        if (found->type == DiaryType::Picking)
            reply.add(",\"flush\":%u,\"grams\":%u", static_cast<unsigned>(found->flush),
                      static_cast<unsigned>(found->grams));
        text(reply, "text", words);
        reply.add("}");
        separator = ",";
    }
}

inline uint32_t daysOf(const ReportSummary& s)
{
    if (s.startUnix == 0 || s.endUnix < s.startUnix) return 0;  // unknown
    return (s.endUnix - s.startUnix + 86399) / 86400;
}

// All of them, oldest first: there are at most kMaxReports and one.
inline const char* reports(const GrowStore& store, Reply& reply)
{
    const ReportStore& all = store.reports();
    reply.add(",\"max\":%" PRIu32 ",\"reports\":[", kMaxReports);
    const char* separator = "";
    uint32_t seq = 0;
    for (uint32_t slot; (slot = all.next(seq)) != kUnknown && reply.left() > kReportRoom;)
    {
        ReportSummary s;
        if (!all.readSummary(slot, s)) return "flash error";
        seq = all.info(slot).seq;
        reply.add("%s{\"n\":%" PRIu32 ",\"start\":%" PRIu32 ",\"end\":%" PRIu32 ",\"days\":%" PRIu32
                  ",\"grams\":%" PRIu32 ",\"flushes\":%u",
                  separator, seq, s.startUnix, s.endUnix, daysOf(s), s.grams,
                  static_cast<unsigned>(s.flushes));
        text(reply, "name", s.name);
        reply.add("}");
        separator = ",";
    }
    reply.add("]");
    return nullptr;
}

inline void addTenthsValue(Reply& reply, int32_t value)
{
    const int32_t size = value < 0 ? -value : value;
    reply.add("%s%" PRId32 ".%" PRId32, value < 0 ? "-" : "", size / 10, size % 10);
}

// A setting as the app shows it.
inline void addValue(Reply& reply, uint8_t index, int32_t value)
{
    if (index < kSettingsCount && Console::detail::inTenths(kSettings[index].unit))
        addTenthsValue(reply, value);
    else
        reply.add("%" PRId32, value);
}

namespace detail
{
// [t min, t, t max, rh min, rh, rh max, mist s, fan s, % at target, hours recorded]
inline void day(Reply& reply, const DayLine& d)
{
    if (d.validS == 0)
        reply.add("null,null,null,null,null,null");
    else
        reply.add("%d,%d,%d,%u,%u,%u", d.temperatureMin, d.temperature, d.temperatureMax,
                  d.humidityMin, d.humidity, d.humidityMax);
    reply.add(",%" PRIu32 ",%" PRIu32 ",", d.misterS, d.fansS);
    if (d.validS == 0)
        reply.add("null");
    else
        reply.add("%" PRIu32, static_cast<uint32_t>(uint64_t{d.aboveS} * 100 / d.validS));
    reply.add(",%" PRIu32, (d.coveredS + 1800) / 3600);
}

inline void settingName(Reply& reply, uint8_t index)
{
    quoted(reply, index < kSettingsCount ? kSettings[index].name : "?");
}
}  // namespace detail

// One part of report `n`: "summary", or a list from item `from`.
inline const char* report(const GrowStore& store, uint32_t n, const char* part, uint32_t from,
                          Reply& reply)
{
    const ReportStore& all = store.reports();
    const uint32_t slot = all.find(n);
    ReportSummary s;
    if (slot == kUnknown) return "no such report";
    if (!all.readSummary(slot, s)) return "flash error";
    reply.add(",\"n\":%" PRIu32, n);
    text(reply, "part", part);
    uint8_t raw[DayLine::kBytes];
    const auto body = [&](uint32_t at, uint32_t size) { return all.readBody(slot, at, raw, size); };

    if (std::strcmp(part, "summary") == 0)
    {
        text(reply, "name", s.name);
        reply.add(",\"start\":%" PRIu32 ",\"start_approx\":%s,\"end\":%" PRIu32 ",\"days\":%" PRIu32
                  ",\"grams\":%" PRIu32 ",\"flushes\":%u,\"target\":",
                  s.startUnix, boolean(s.startApprox), s.endUnix, daysOf(s), s.grams,
                  static_cast<unsigned>(s.flushes));
        addTenthsValue(reply, s.target);
        for (uint32_t i = 0; i < 2; ++i)
        {
            if (!body(s.totalsAt() + DayLine::kBytes * i, DayLine::kBytes)) return "flash error";
            reply.add(",\"%s\":[", i == 0 ? "total" : "undated");
            detail::day(reply, DayLine::decode(raw));
            reply.add("]");
        }
        char words[kNoteSize] = {};
        if (s.finalLength >= kNoteSize || !all.readBody(slot, s.finalAt(), words, s.finalLength))
            return "flash error";
        text(reply, "final_note", words);
        return nullptr;
    }

    constexpr const char* kParts[] = {"flushes",  "pickings", "notes", "days",
                                      "settings", "changes",  "faults"};
    const uint32_t counts[] = {s.flushes,  s.pickings, s.notes, s.lines,
                               s.settings, s.changes,  s.faults};
    uint32_t which = 0;
    while (which < 7 && std::strcmp(part, kParts[which]) != 0) ++which;
    if (which == 7) return "no such part";
    if (which == 3) reply.add(",\"days_per_item\":%u", static_cast<unsigned>(s.daysPerLine));

    uint32_t noteAt = s.notesAt();
    if (which == 2)
        for (uint32_t i = 0; i < from && i < s.notes; ++i)
        {
            if (!body(noteAt, 8)) return "flash error";
            noteAt += 8U + get16le(raw + 4);
        }

    uint32_t i = from;
    reply.add(",\"items\":[");
    for (; i < counts[which] && reply.left() > kReportRoom; ++i)
    {
        reply.add(i == from ? "[" : ",[");
        switch (which)
        {
            case 0:  // [flush, grams, days since the one before]
                if (!body(s.flushesAt() + 8 * i, 8)) return "flash error";
                reply.add("%u,%" PRIu32 ",", raw[0], get32(raw + 4));
                if (get16le(raw + 2) == 0xFFFF)
                    reply.add("null");
                else
                    reply.add("%u", get16le(raw + 2));
                break;
            case 1:  // [date, grams, flush]
                if (!body(s.pickingsAt() + 8 * i, 8)) return "flash error";
                reply.add("%" PRIu32 ",%u,%u", get32(raw), get16le(raw + 4), raw[6]);
                break;
            case 2:  // [date, text]
            {
                if (!body(noteAt, 8)) return "flash error";
                const uint32_t length = get16le(raw + 4);
                char words[kNoteSize] = {};
                if (length >= kNoteSize || !all.readBody(slot, noteAt + 8, words, length))
                    return "flash error";
                reply.add("%" PRIu32 ",", get32(raw));
                quoted(reply, words);
                noteAt += 8U + length;
                break;
            }
            case 3:  // [day, then as `total`]
            {
                if (!body(s.linesAt() + DayLine::kBytes * i, DayLine::kBytes)) return "flash error";
                const DayLine line = DayLine::decode(raw);
                reply.add("%u,", line.day);
                detail::day(reply, line);
                break;
            }
            case 4:  // [name, value]
                if (!body(s.settingsAt() + 6 * i, 6)) return "flash error";
                detail::settingName(reply, raw[0]);
                reply.add(",");
                addValue(reply, raw[0], static_cast<int32_t>(get32(raw + 2)));
                break;
            case 5:  // [date, name, before, after, by]
                if (!body(s.changesAt() + 10 * i, 10)) return "flash error";
                reply.add("%" PRIu32 ",", get32(raw));
                detail::settingName(reply, raw[4]);
                reply.add(",");
                addValue(reply, raw[4], static_cast<int16_t>(get16le(raw + 6)));
                reply.add(",");
                addValue(reply, raw[4], static_cast<int16_t>(get16le(raw + 8)));
                reply.add(",\"%s\"", sourceName(static_cast<SettingSource>(raw[5])));
                break;
            default:  // [date, fault, seconds, ongoing]
                if (!body(s.faultsAt() + 12 * i, 12)) return "flash error";
                reply.add("%" PRIu32 ",\"%s\",", get32(raw),
                          raw[8] < kFaultCount ? AlertConsole::kFaultNames[raw[8]] : "?");
                if (get32(raw + 4) == kUnknown)
                    reply.add("null");
                else
                    reply.add("%" PRIu32, get32(raw + 4));
                reply.add(",%s", boolean(raw[9] != 0));
                break;
        }
        reply.add("]");
    }
    reply.add("]");
    next(reply, i < counts[which], i);
    return nullptr;
}
}  // namespace WebData
