#pragma once

// One harvest report as CSV, a chunk at a time, for the console and the web server. Text fields
// are quoted, and one that a spreadsheet would take for a formula gets a leading apostrophe. Times
// are UTC; an unknown one is empty.

#include <cinttypes>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "event-record.h"
#include "report.h"

inline void formatDate(uint32_t unixS, char* out, uint32_t size)
{
    out[0] = '\0';
    if (unixS == 0) return;
    // Howard Hinnant's civil_from_days.
    const int32_t z = static_cast<int32_t>(unixS / 86400) + 719468;
    const int32_t era = z / 146097;
    const int32_t doe = z - era * 146097;
    const int32_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const int32_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const int32_t mp = (5 * doy + 2) / 153;
    const int32_t day = doy - (153 * mp + 2) / 5 + 1;
    const int32_t month = mp + (mp < 10 ? 3 : -9);
    const int32_t year = yoe + era * 400 + (month <= 2);
    snprintf(out, size, "%04" PRId32 "-%02" PRId32 "-%02" PRId32 " %02" PRIu32 ":%02" PRIu32, year,
             month, day, unixS % 86400 / 3600, unixS % 3600 / 60);
}

class CsvLine
{
   public:
    static constexpr uint32_t kSize = 600;  // a note with every byte a quote, and the rest

    void clear() { mLength = 0; }
    const char* data() const { return mText; }
    uint32_t length() const { return mLength; }

    void text(const char* value)
    {
        separate();
        push('"');
        if (*value != '\0' && std::strchr("=+-@\t\r", *value) != nullptr) push('\'');
        for (; *value != '\0'; ++value)
        {
            if (*value == '"') push('"');
            push(*value);
        }
        push('"');
    }
    __attribute__((format(printf, 2, 3))) void number(const char* format, ...)
    {
        separate();
        va_list args;
        va_start(args, format);
        const int32_t n = vsnprintf(mText + mLength, kSize - mLength, format, args);  // NOLINT
        va_end(args);
        if (n > 0) mLength += static_cast<uint32_t>(n);
        if (mLength >= kSize) mLength = kSize - 1;
    }
    void empty() { separate(); }
    void date(uint32_t unixS)
    {
        char value[24];
        formatDate(unixS, value, sizeof(value));
        text(value);
    }
    void tenths(int32_t value)
    {
        const int32_t size = value < 0 ? -value : value;
        number("%s%" PRId32 ".%" PRId32, value < 0 ? "-" : "", size / 10, size % 10);
    }
    void end()
    {
        push('\r');
        push('\n');
    }

   private:
    void push(char c)
    {
        if (mLength < kSize - 1) mText[mLength++] = c;
    }
    void separate()
    {
        if (mLength != 0) push(',');
    }

    char mText[kSize];
    uint32_t mLength = 0;
};

inline const char* sourceName(SettingSource source)
{
    return source == SettingSource::Web        ? "web"
           : source == SettingSource::Telegram ? "telegram"
                                               : "console";
}

class ReportCsv
{
   public:
    struct Cursor
    {
        uint32_t row = 0;
        uint32_t offset = 0;  // bytes of that row already read
    };

    ReportCsv(const ReportStore& store, uint32_t slot) : mStore(store), mSlot(slot)
    {
        mOk = store.info(slot).valid && store.readSummary(slot, mSummary);
    }

    // Up to `size` more bytes; 0 at the end. `cursor` moves on.
    uint32_t read(Cursor& cursor, char* out, uint32_t size)
    {
        uint32_t used = 0;
        CsvLine line;
        while (used < size)
        {
            line.clear();
            if (!row(cursor.row, line)) break;
            // An offset is anybody's input.
            if (cursor.offset >= line.length())
            {
                cursor = {cursor.row + 1, 0};
                continue;
            }
            const uint32_t left = line.length() - cursor.offset;
            uint32_t n = left < size - used ? left : size - used;
            // Not in the middle of a character, unless not one fits: 0 would be taken for the end.
            uint32_t whole = n;
            while (whole < left && whole > 0 && (line.data()[cursor.offset + whole] & 0xC0) == 0x80)
                --whole;
            if (whole != 0)
                n = whole;
            else if (used != 0)
                break;
            std::memcpy(out + used, line.data() + cursor.offset, n);
            used += n;
            cursor.offset += n;
            if (cursor.offset < line.length()) break;
            cursor = {cursor.row + 1, 0};
        }
        return used;
    }

   private:
    // False past the last row.
    bool row(uint32_t i, CsvLine& line) const
    {
        if (!mOk) return false;
        const ReportSummary& s = mSummary;
        // Each section: a heading, then its rows.
        const auto section = [&](uint32_t rows, auto&& write)
        {
            if (i < rows)
            {
                write(i);
                line.end();
                return true;
            }
            i -= rows;
            return false;
        };
        uint8_t raw[DayLine::kBytes];
        const auto body = [&](uint32_t at, uint32_t size)
        { return mStore.readBody(mSlot, at, raw, size); };

        if (section(5, [&](uint32_t n) { head(n, line); })) return true;
        if (section(1U + s.flushes,
                    [&](uint32_t n)
                    {
                        if (n == 0)
                            return heading(line,
                                           {"flush", "number", "grams", "days since previous"});
                        if (!body(s.flushesAt() + 8 * (n - 1), 8)) return;
                        line.text("flush");
                        line.number("%u", raw[0]);
                        line.number("%" PRIu32, get32(raw + 4));
                        if (get16le(raw + 2) == 0xFFFF)
                            line.empty();
                        else
                            line.number("%u", get16le(raw + 2));
                    }))
            return true;
        if (section(1U + s.pickings,
                    [&](uint32_t n)
                    {
                        if (n == 0) return heading(line, {"picking", "date", "grams", "flush"});
                        if (!body(s.pickingsAt() + 8 * (n - 1), 8)) return;
                        line.text("picking");
                        line.date(get32(raw));
                        line.number("%u", get16le(raw + 4));
                        line.number("%u", raw[6]);
                    }))
            return true;
        if (section(1U + s.notes,
                    [&](uint32_t n)
                    {
                        if (n == 0) return heading(line, {"note", "date", "text"});
                        uint32_t at = s.notesAt();
                        for (uint32_t k = 1; k < n; ++k)
                        {
                            if (!body(at, 8)) return;
                            at += 8U + get16le(raw + 4);
                        }
                        if (!body(at, 8)) return;
                        const uint32_t unixS = get32(raw);
                        char text[kNoteSize] = {};
                        const uint32_t length = get16le(raw + 4);
                        if (length >= kNoteSize || !mStore.readBody(mSlot, at + 8, text, length))
                            return;
                        line.text("note");
                        line.date(unixS);
                        line.text(text);
                    }))
            return true;
        if (section(
                1U + s.lines + 2U,
                [&](uint32_t n)
                {
                    if (n == 0)
                        return heading(line, {"days", "from day", "days", "date", "t min", "t avg",
                                              "t max", "rh min", "rh avg", "rh max", "mist s",
                                              "fan s", "at target %", "hours recorded"});
                    const bool undated = n == s.lines + 1U;
                    const bool total = n == s.lines + 2U;
                    const uint32_t at = total     ? s.totalsAt()
                                        : undated ? s.totalsAt() + DayLine::kBytes
                                                  : s.linesAt() + DayLine::kBytes * (n - 1);
                    if (!body(at, DayLine::kBytes)) return;
                    day(DayLine::decode(raw), total ? "total" : undated ? "undated" : "day", line);
                }))
            return true;
        if (section(1U + s.settings,
                    [&](uint32_t n)
                    {
                        if (n == 0) return heading(line, {"setting", "name", "value"});
                        if (!body(s.settingsAt() + 6 * (n - 1), 6) || raw[0] >= kSettingsCount)
                            return;
                        line.text("setting");
                        line.text(kSettings[raw[0]].name);
                        value(raw[0], static_cast<int32_t>(get32(raw + 2)), line);
                    }))
            return true;
        if (section(1U + s.changes,
                    [&](uint32_t n)
                    {
                        if (n == 0)
                            return heading(line,
                                           {"change", "date", "name", "before", "after", "by"});
                        if (!body(s.changesAt() + 10 * (n - 1), 10) || raw[4] >= kSettingsCount)
                            return;
                        line.text("change");
                        line.date(get32(raw));
                        line.text(kSettings[raw[4]].name);
                        value(raw[4], static_cast<int16_t>(get16le(raw + 6)), line);
                        value(raw[4], static_cast<int16_t>(get16le(raw + 8)), line);
                        line.text(sourceName(static_cast<SettingSource>(raw[5])));
                    }))
            return true;
        if (section(1U + s.faults,
                    [&](uint32_t n)
                    {
                        if (n == 0)
                            return heading(line, {"fault", "name", "date", "seconds", "ongoing"});
                        if (!body(s.faultsAt() + 12 * (n - 1), 12)) return;
                        line.text("fault");
                        line.text(faultName(raw[8]));
                        line.date(get32(raw));
                        if (get32(raw + 4) == kUnknown)
                            line.empty();
                        else
                            line.number("%" PRIu32, get32(raw + 4));
                        line.number("%u", raw[9]);
                    }))
            return true;
        if (s.changesOmitted == 0 && s.faultsOmitted == 0) return false;
        return section(1,
                       [&](uint32_t)
                       {
                           line.text("left out");
                           line.number("%u", s.changesOmitted);
                           line.number("%u", s.faultsOmitted);
                       });
    }

    static const char* faultName(uint8_t fault)
    {
        constexpr const char* kNames[] = {"sensor failed", "tank empty", "too cold",    "too hot",
                                          "too dry",       "crash loop", "storage lost"};
        return fault < sizeof(kNames) / sizeof(*kNames) ? kNames[fault] : "?";
    }

    static void heading(CsvLine& line, std::initializer_list<const char*> names)
    {
        for (const char* name : names) line.text(name);
    }

    void head(uint32_t n, CsvLine& line) const
    {
        const ReportSummary& s = mSummary;
        if (n == 0)
        {
            line.text("grow");
            line.text(s.name);
        }
        else if (n == 1)
        {
            line.text(s.startApprox ? "started, at the latest" : "started");
            line.date(s.startUnix);
        }
        else if (n == 2)
        {
            line.text("ended");
            line.date(s.endUnix);
        }
        else if (n == 3)
        {
            char text[kNoteSize] = {};
            if (s.finalLength < kNoteSize) mStore.readBody(mSlot, s.finalAt(), text, s.finalLength);
            line.text("final note");
            line.text(text);
        }
        else
        {
            line.text("total grams");
            line.number("%" PRIu32, s.grams);
        }
    }

    void day(const DayLine& d, const char* kind, CsvLine& line) const
    {
        line.text(kind);
        if (d.day == 0)
        {
            line.empty();
            line.empty();
            line.empty();
        }
        else
        {
            line.number("%u", d.day);
            line.number("%u", mSummary.daysPerLine);
            line.date(mSummary.startUnix == 0 ? 0 : mSummary.startUnix + (d.day - 1U) * 86400);
        }
        if (d.validS == 0)
            for (uint32_t k = 0; k < 6; ++k) line.empty();
        else
        {
            line.tenths(d.temperatureMin);
            line.tenths(d.temperature);
            line.tenths(d.temperatureMax);
            line.tenths(d.humidityMin);
            line.tenths(d.humidity);
            line.tenths(d.humidityMax);
        }
        line.number("%" PRIu32, d.misterS);
        line.number("%" PRIu32, d.fansS);
        if (d.validS == 0)
            line.empty();
        else
            line.number("%" PRIu32, static_cast<uint32_t>(uint64_t{d.aboveS} * 100 / d.validS));
        line.tenths(static_cast<int32_t>((d.coveredS + 180) / 360));
    }

    static void value(uint8_t setting, int32_t v, CsvLine& line)
    {
        const SettingUnit unit = kSettings[setting].unit;
        if (unit == SettingUnit::Humidity || unit == SettingUnit::Temperature)
            line.tenths(v);
        else
            line.number("%" PRId32, v);
    }

    const ReportStore& mStore;
    const uint32_t mSlot;
    ReportSummary mSummary;
    bool mOk = false;
};
