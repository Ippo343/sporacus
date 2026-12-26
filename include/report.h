#pragma once

// Harvest reports on flash: 11 slots of 16 KB for the last 10 and one spare, so that the oldest is
// only destroyed once its successor is written and read back. A slot: a 32-byte header, written
// last, and the body it covers with a CRC.
//
// Body, format 1, little endian: Summary (below), total and undated DayLine, the final note,
// pickings {unix u32, grams u16, flush u8, 0}, flushes {flush u8, 0, days u16, grams u32}, notes
// {unix u32, length u16, 0, text}, DayLines, settings {index u8, 0, value i32}, setting changes
// {unix u32, index u8, source u8, before i16, after i16}, faults {unix u32, seconds u32, fault u8,
// ongoing u8, 0 0}. A unix time of 0, days of 0xFFFF and seconds of 0xFFFFFFFF mean unknown.

#include <cstdint>
#include <cstring>

#include "climate-settings.h"
#include "diary.h"
#include "flash-layout.h"
#include "flash.h"
#include "ring-log.h"

constexpr uint32_t kReportSize = 16 * 1024;
constexpr uint32_t kReportSlots = FlashLayout::kReports.size / kReportSize;
constexpr uint32_t kMaxReports = kReportSlots - 1;
constexpr uint32_t kReportHeader = 32;
constexpr uint32_t kMaxLines = 100;
constexpr uint32_t kMaxChanges = 56;
constexpr uint32_t kMaxFaults = 64;
constexpr uint32_t kUnknown = UINT32_MAX;

// A day, or with more than kMaxLines days, several. Also the totals and the undated time.
struct DayLine
{
    static constexpr uint32_t kBytes = 36;

    uint16_t day = 0;            // the first it covers, from 1; 0: totals or undated
    uint32_t coveredS = 0;       // there are records
    uint32_t validS = 0;         // with a reading
    int64_t temperatureSum = 0;  // while gathering: tenths x seconds
    int64_t humiditySum = 0;
    int16_t temperatureMin = INT16_MAX;
    int16_t temperature = 0;  // averages
    int16_t temperatureMax = INT16_MIN;
    uint16_t humidityMin = UINT16_MAX;
    uint16_t humidity = 0;
    uint16_t humidityMax = 0;
    uint32_t aboveS = 0;  // at or above the target
    uint32_t misterS = 0;
    uint32_t fansS = 0;

    void add(const DayLine& other)
    {
        coveredS += other.coveredS;
        validS += other.validS;
        temperatureSum += other.temperatureSum;
        humiditySum += other.humiditySum;
        if (other.temperatureMin < temperatureMin) temperatureMin = other.temperatureMin;
        if (other.temperatureMax > temperatureMax) temperatureMax = other.temperatureMax;
        if (other.humidityMin < humidityMin) humidityMin = other.humidityMin;
        if (other.humidityMax > humidityMax) humidityMax = other.humidityMax;
        aboveS += other.aboveS;
        misterS += other.misterS;
        fansS += other.fansS;
    }

    // Of the time with a reading, at or above the target. validS is not 0.
    uint32_t abovePercent() const { return static_cast<uint32_t>(uint64_t{aboveS} * 100 / validS); }

    void encode(uint8_t* to) const
    {
        const auto average = [&](int64_t sum)
        { return validS == 0 ? 0 : sum / static_cast<int64_t>(validS); };
        std::memset(to, 0, kBytes);
        put16(to, day);
        put32(to + 4, coveredS);
        put32(to + 8, validS);
        const bool any = validS != 0;
        put16(to + 12, static_cast<uint16_t>(any ? temperatureMin : 0));
        put16(to + 14, static_cast<uint16_t>(average(temperatureSum)));
        put16(to + 16, static_cast<uint16_t>(any ? temperatureMax : 0));
        put16(to + 18, any ? humidityMin : 0);
        put16(to + 20, static_cast<uint16_t>(average(humiditySum)));
        put16(to + 22, humidityMax);
        put32(to + 24, aboveS);
        put32(to + 28, misterS);
        put32(to + 32, fansS);
    }

    static DayLine decode(const uint8_t* from)
    {
        DayLine line;
        line.day = get16(from);
        line.coveredS = get32(from + 4);
        line.validS = get32(from + 8);
        line.temperatureMin = static_cast<int16_t>(get16(from + 12));
        line.temperature = static_cast<int16_t>(get16(from + 14));
        line.temperatureMax = static_cast<int16_t>(get16(from + 16));
        line.humidityMin = get16(from + 18);
        line.humidity = get16(from + 20);
        line.humidityMax = get16(from + 22);
        line.aboveS = get32(from + 24);
        line.misterS = get32(from + 28);
        line.fansS = get32(from + 32);
        return line;
    }
};

struct ReportSummary
{
    static constexpr uint32_t kBytes = 92;

    uint32_t growId = 0;
    uint32_t startBoot = 0;  // with the id, which grow this is
    uint32_t startUptimeS = 0;
    uint32_t endBoot = 0;  // and which finish of it
    uint32_t endUptimeS = 0;
    uint32_t startUnix = 0;
    uint32_t endUnix = 0;
    bool startApprox = false;
    uint16_t target = 0;
    char name[33] = {};
    uint32_t grams = 0;
    uint16_t pickings = 0;
    uint16_t flushes = 0;
    uint16_t notes = 0;
    uint16_t finalLength = 0;
    uint16_t lines = 0;
    uint16_t daysPerLine = 1;
    uint16_t settings = 0;
    uint16_t changes = 0;
    uint16_t faults = 0;
    uint16_t changesOmitted = 0;
    uint16_t faultsOmitted = 0;
    uint16_t noteBytes = 0;  // of the notes section

    void encode(uint8_t* to) const
    {
        std::memset(to, 0, kBytes);
        put32(to, growId);
        put32(to + 4, startBoot);
        put32(to + 8, startUptimeS);
        put32(to + 12, endBoot);
        put32(to + 16, endUptimeS);
        put32(to + 20, startUnix);
        put32(to + 24, endUnix);
        to[28] = startApprox ? 1 : 0;
        put16(to + 30, target);
        std::memcpy(to + 32, name, 32);
        put32(to + 64, grams);
        uint32_t at = 68;
        for (const uint16_t value :
             {pickings, flushes, notes, finalLength, lines, daysPerLine, settings, changes, faults,
              changesOmitted, faultsOmitted, noteBytes})
        {
            put16(to + at, value);
            at += 2;
        }
    }

    static ReportSummary decode(const uint8_t* from)
    {
        ReportSummary s;
        s.growId = get32(from);
        s.startBoot = get32(from + 4);
        s.startUptimeS = get32(from + 8);
        s.endBoot = get32(from + 12);
        s.endUptimeS = get32(from + 16);
        s.startUnix = get32(from + 20);
        s.endUnix = get32(from + 24);
        s.startApprox = from[28] != 0;
        s.target = get16(from + 30);
        std::memcpy(s.name, from + 32, 32);
        s.grams = get32(from + 64);
        uint32_t at = 68;
        for (uint16_t* value : {&s.pickings, &s.flushes, &s.notes, &s.finalLength, &s.lines,
                                &s.daysPerLine, &s.settings, &s.changes, &s.faults,
                                &s.changesOmitted, &s.faultsOmitted, &s.noteBytes})
        {
            *value = get16(from + at);
            at += 2;
        }
        return s;
    }

    // Offsets in the body.
    uint32_t totalsAt() const { return kBytes; }
    uint32_t finalAt() const { return kBytes + 2 * DayLine::kBytes; }
    uint32_t pickingsAt() const { return finalAt() + finalLength; }
    uint32_t flushesAt() const { return pickingsAt() + 8U * pickings; }
    uint32_t notesAt() const { return flushesAt() + 8U * flushes; }
    uint32_t linesAt() const { return notesAt() + noteBytes; }
    uint32_t settingsAt() const { return linesAt() + DayLine::kBytes * lines; }
    uint32_t changesAt() const { return settingsAt() + 6U * settings; }
    uint32_t faultsAt() const { return changesAt() + 10U * changes; }
    uint32_t size() const { return faultsAt() + 12U * faults; }
};

// The most a report can hold fits its slot.
static_assert(ReportSummary::kBytes + 2 * DayLine::kBytes + kNoteSize + 8 * kMaxPickings +
                      8 * kMaxFlush + 8 * kMaxNotes + kMaxNoteBytes + kMaxLines * DayLine::kBytes +
                      6 * kSettingsCount + 10 * kMaxChanges + 12 * kMaxFaults <=
                  kReportSize - kReportHeader,
              "a full report does not fit its slot");

struct ReportInfo
{
    bool valid = false;
    uint32_t seq = 0;  // the report's number: goes up with each
    uint32_t growId = 0;
    uint32_t startBoot = 0;
    uint32_t startUptimeS = 0;
    uint32_t endBoot = 0;
    uint32_t endUptimeS = 0;
};

class ReportStore
{
   public:
    explicit ReportStore(Flash& flash) : mFlash(flash) {}

    // Reads and checks every slot.
    void mount()
    {
        for (uint32_t i = 0; i < kReportSlots; ++i) scan(i);
    }

    // False if the slot holds no sound report.
    bool scan(uint32_t slot)
    {
        ReportInfo& info = mInfo[slot];
        info = ReportInfo();
        uint8_t header[kReportHeader];
        if (!mFlash.read(address(slot), header, sizeof(header))) return false;
        if (std::memcmp(header, "SREP", 4) != 0 || header[4] != kVersion) return false;
        const uint16_t crc = get16(header + kReportHeader - 2);
        if (crc16(header, kReportHeader - 2) != crc) return false;
        const uint32_t length = get32(header + 12);
        if (length < ReportSummary::kBytes || length > kReportSize - kReportHeader) return false;
        uint16_t bodyCrc = 0xFFFF;
        uint8_t chunk[256];
        for (uint32_t at = 0; at < length;)
        {
            const uint32_t n = length - at < sizeof(chunk) ? length - at : sizeof(chunk);
            if (!mFlash.read(address(slot) + kReportHeader + at, chunk, n)) return false;
            bodyCrc = crc16(chunk, n, bodyCrc);
            at += n;
        }
        if (bodyCrc != get16(header + 16)) return false;
        ReportSummary summary;
        if (!readSummary(slot, summary) || summary.size() != length) return false;
        info = {true,
                get32(header + 8),
                summary.growId,
                summary.startBoot,
                summary.startUptimeS,
                summary.endBoot,
                summary.endUptimeS};
        return true;
    }

    const ReportInfo& info(uint32_t slot) const { return mInfo[slot]; }
    uint32_t count() const
    {
        uint32_t n = 0;
        for (const ReportInfo& info : mInfo) n += info.valid ? 1 : 0;
        return n;
    }
    // The slot of report `seq`, or kUnknown.
    uint32_t find(uint32_t seq) const
    {
        for (uint32_t i = 0; i < kReportSlots; ++i)
            if (mInfo[i].valid && mInfo[i].seq == seq) return i;
        return kUnknown;
    }
    // The slot with the lowest number above `after`, or kUnknown.
    uint32_t next(uint32_t after) const
    {
        uint32_t found = kUnknown;
        for (uint32_t i = 0; i < kReportSlots; ++i)
            if (mInfo[i].valid && mInfo[i].seq > after &&
                (found == kUnknown || mInfo[i].seq < mInfo[found].seq))
                found = i;
        return found;
    }
    uint32_t newestSeq() const
    {
        uint32_t seq = 0;
        for (const ReportInfo& info : mInfo)
            if (info.valid && info.seq > seq) seq = info.seq;
        return seq;
    }
    uint32_t freeSlot() const
    {
        for (uint32_t i = 0; i < kReportSlots; ++i)
            if (!mInfo[i].valid) return i;
        return kUnknown;
    }

    // Erasing the first sector is what removes a report: its header is gone.
    bool erase(uint32_t slot, uint32_t sector = 0)
    {
        mInfo[slot] = ReportInfo();
        return mFlash.erase(address(slot) + sector * Flash::kSectorSize);
    }

    bool readBody(uint32_t slot, uint32_t at, void* to, uint32_t size) const
    {
        return at + size <= kReportSize - kReportHeader &&
               mFlash.read(address(slot) + kReportHeader + at, to, size);
    }
    bool readSummary(uint32_t slot, ReportSummary& summary) const
    {
        uint8_t raw[ReportSummary::kBytes];
        if (!readBody(slot, 0, raw, sizeof(raw))) return false;
        summary = ReportSummary::decode(raw);
        return true;
    }

    // `length` bytes of text at `at` in the body, ended. `to` holds kNoteSize.
    bool readText(uint32_t slot, uint32_t at, uint32_t length, char* to) const
    {
        const bool ok = length < kNoteSize && readBody(slot, at, to, length);
        to[ok ? length : 0] = '\0';
        return ok;
    }
    // Moves `at`, in the notes section, past `n` notes.
    bool skipNotes(uint32_t slot, uint32_t n, uint32_t& at) const
    {
        for (uint8_t raw[8]; n > 0; --n, at += 8U + get16(raw + 4))
            if (!readBody(slot, at, raw, sizeof(raw))) return false;
        return true;
    }
    // The note at `at`, which moves on to the next. `to` holds kNoteSize.
    bool readNote(uint32_t slot, uint32_t& at, uint32_t& unixS, char* to) const
    {
        uint8_t raw[8];
        if (!readBody(slot, at, raw, sizeof(raw)) || !readText(slot, at + 8, get16(raw + 4), to))
            return false;
        unixS = get32(raw);
        at += 8U + get16(raw + 4);
        return true;
    }

    // Fills an erased slot: put() the body in order, then commit().
    class Writer
    {
       public:
        Writer(Flash& flash, uint32_t slot) : mFlash(flash), mStart(address(slot)) {}

        void put(const void* data, uint32_t size)
        {
            const uint8_t* from = static_cast<const uint8_t*>(data);
            while (size > 0 && mOk)
            {
                const uint32_t n = size < sizeof(mBuffer) - mUsed ? size : sizeof(mBuffer) - mUsed;
                std::memcpy(mBuffer + mUsed, from, n);
                mUsed += n;
                from += n;
                size -= n;
                if (mUsed == sizeof(mBuffer)) flush();
            }
        }
        void put32le(uint32_t value)
        {
            uint8_t raw[4];
            put32(raw, value);
            put(raw, sizeof(raw));
        }

        bool commit(uint32_t seq)
        {
            flush();
            uint8_t header[kReportHeader] = {'S', 'R', 'E', 'P', kVersion};
            put32(header + 8, seq);
            put32(header + 12, mLength);
            put16(header + 16, mCrc);
            put16(header + kReportHeader - 2, crc16(header, kReportHeader - 2));
            return mOk && mFlash.program(mStart, header, sizeof(header));
        }
        uint32_t length() const { return mLength + mUsed; }

       private:
        void flush()
        {
            if (mUsed == 0 || !mOk) return;
            if (mLength + mUsed > kReportSize - kReportHeader)
            {
                mOk = false;
                return;
            }
            mOk = mFlash.program(mStart + kReportHeader + mLength, mBuffer, mUsed);
            mCrc = crc16(mBuffer, mUsed, mCrc);
            mLength += mUsed;
            mUsed = 0;
        }

        Flash& mFlash;
        const uint32_t mStart;
        uint8_t mBuffer[256];
        uint32_t mUsed = 0;
        uint32_t mLength = 0;
        uint16_t mCrc = 0xFFFF;
        bool mOk = true;
    };

    Flash& flash() { return mFlash; }

   private:
    static constexpr uint8_t kVersion = 1;

    static uint32_t address(uint32_t slot)
    {
        return FlashLayout::kReports.offset + slot * kReportSize;
    }

    Flash& mFlash;
    ReportInfo mInfo[kReportSlots];
};
