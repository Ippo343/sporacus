#pragma once

// The diary of the current grow: notes and pickings in a ring of 16-byte slots (ring-log.h), only
// ever appended. An edit is a new record with the same id, a deletion a tombstone; the newest
// wins. Nothing is compacted: new entries are refused long before the area is full, and the live
// ones are limited to what a harvest report holds. Clearing is one small write.
//
// A record is two header slots and the text in whole slots, all in one sector: magic, type, id,
// unix, boot, uptime, grams, flush, length, text CRC, header CRC. A torn one is passed over.

#include <cstdint>
#include <cstring>

#include "flash-layout.h"
#include "ring-log.h"

constexpr uint32_t kNoteSize = 241;  // 240 bytes of UTF-8 and the end
constexpr uint32_t kMaxNotes = 100;
constexpr uint32_t kMaxNoteBytes = 8192;  // all live notes together
constexpr uint32_t kMaxPickings = 128;
constexpr uint32_t kMaxGrams = 60000;
constexpr uint32_t kMaxFlush = 99;
constexpr uint32_t kFlushGapDays = 5;

enum class DiaryType : uint8_t  // on flash: only ever add
{
    Note = 1,
    Picking,
    Delete,
    FinalNote,
    Clock,  // boot `boot` began at unix time `unixS`
};

struct DiaryEntry
{
    uint16_t id = 0;
    DiaryType type = DiaryType::Note;
    uint8_t flush = 0;
    uint16_t grams = 0;
    uint16_t length = 0;
    uint32_t unixS = 0;  // 0 while unknown
    uint32_t boot = 0;
    uint32_t uptimeS = 0;
    uint32_t seq = 0;  // where it is
    uint16_t slot = 0;
};

// One change to the diary.
struct DiaryOp
{
    enum class Kind : uint8_t
    {
        Add,
        Edit,
        Remove,
    };
    Kind kind = Kind::Add;
    DiaryType type = DiaryType::Note;  // of one added or edited
    uint16_t id = 0;                   // of one edited or removed
    uint32_t unixS = 0;                // the date given; 0: none
    uint8_t flush = 0;                 // 0: suggested, or unchanged
    uint32_t grams = 0;                // 0 in an edit: unchanged
    char text[kNoteSize] = {};         // empty in an edit: unchanged
    uint32_t boot = 0;                 // when it was asked for
    uint32_t uptimeS = 0;
};

// The pickings of one flush.
struct FlushSum
{
    static constexpr uint32_t kNoDays = UINT32_MAX;
    uint8_t flush;
    uint32_t grams;
    uint32_t days;  // since the start or the flush before; kNoDays if a date is missing
};

// Whether `text` is UTF-8 without control characters.
inline bool validText(const char* text)
{
    const uint8_t* c = reinterpret_cast<const uint8_t*>(text);
    while (*c != 0)
    {
        if (*c < 0x20 || *c == 0x7F) return false;
        if (*c < 0x80)
        {
            ++c;
            continue;
        }
        const uint32_t more = (*c & 0xE0) == 0xC0   ? 1
                              : (*c & 0xF0) == 0xE0 ? 2
                              : (*c & 0xF8) == 0xF0 ? 3
                                                    : 0;
        if (more == 0 || *c == 0xC0 || *c == 0xC1 || *c > 0xF4) return false;
        const uint8_t first = *c++;
        if ((first == 0xE0 && *c < 0xA0) || (first == 0xED && *c > 0x9F) ||
            (first == 0xF0 && *c < 0x90) || (first == 0xF4 && *c > 0x8F))
            return false;
        for (uint32_t i = 0; i < more; ++i, ++c)
            if ((*c & 0xC0) != 0x80) return false;
    }
    return true;
}

class Diary
{
   public:
    static constexpr uint8_t kTierId = 4;
    static constexpr uint32_t kSlot = 16;
    static constexpr uint32_t kHeaderSlots = 2;
    static constexpr uint32_t kSlotsPerSector = RingLog::slotsPerSector(kSlot);
    static constexpr uint32_t kSectors = FlashLayout::kDiary.size / Flash::kSectorSize;
    // Two sectors of the ring stay free: the one erased ahead and one for the next clearing.
    static constexpr uint32_t kUsableSectors = kSectors - 2;
    // Of those, one is kept for deletions and the final note.
    static constexpr uint32_t kMaxEntries = kMaxNotes + kMaxPickings + 1;

    explicit Diary(Flash& flash) : mLog(flash, FlashLayout::kDiary, kTierId, kSlot) {}

    // Reads the whole area.
    void mount()
    {
        mLog.mount();
        mCount = 0;
        mNextId = 1;
        mClockBoot = mClockUnix = 0;
        mClearPending = false;
        if (mLog.newestSeq() == 0) return;
        for (uint32_t seq = mLog.oldestSeq(); seq <= mLog.newestSeq(); ++seq)
        {
            if (!mLog.holds(seq)) continue;
            const uint32_t end = seq == mLog.newestSeq() ? mLog.head() : kSlotsPerSector;
            for (uint32_t slot = 0; slot + kHeaderSlots <= end;)
            {
                DiaryEntry e;
                uint16_t textCrc = 0;
                if (!readHeader(seq, slot, e, textCrc))
                {
                    ++slot;
                    continue;
                }
                char text[kNoteSize];
                if (!readText(e, text) || crc16(bytes(text), e.length) != textCrc)
                {
                    ++slot;
                    continue;
                }
                index(e);
                slot += kHeaderSlots + textSlots(e.length);
            }
        }
    }

    // Why `op` cannot be done, or nullptr.
    const char* check(const DiaryOp& op) const
    {
        const DiaryEntry* old = nullptr;
        if (op.kind != DiaryOp::Kind::Add)
        {
            old = find(op.id);
            if (old == nullptr) return "no such entry";
            if (op.kind == DiaryOp::Kind::Edit && old->type != op.type)
                return "that entry is of another kind";
        }
        if (op.kind == DiaryOp::Kind::Remove)
            return slotsUsed() + kHeaderSlots <= kUsableSectors * kSlotsPerSector ? nullptr : kFull;
        const DiaryType type = old != nullptr ? old->type : op.type;
        const uint32_t length = static_cast<uint32_t>(strnlen(op.text, kNoteSize));
        if (length >= kNoteSize) return "text too long (240 bytes)";
        if (!validText(op.text)) return "text is not UTF-8 or has control characters";
        if (op.unixS != 0 && (op.unixS < 1767225600U || op.unixS >= 4102444800U))
            return "date must be a unix time from 2026 to 2099";
        const bool picking = type == DiaryType::Picking;
        if (picking)
        {
            if (op.grams > kMaxGrams || (op.grams == 0 && old == nullptr))
                return "grams must be 1 to 60000";
            if (op.flush > kMaxFlush) return "flush must be 1 to 99";
        }
        else if (old == nullptr && length == 0 && type != DiaryType::FinalNote)
            return "a note needs text";

        uint32_t notes = 0;
        uint32_t noteBytes = 0;
        uint32_t pickings = 0;
        for (uint32_t i = 0; i < mCount; ++i)
        {
            const DiaryEntry& e = mEntries[i];
            if (&e == old) continue;
            if (e.type == DiaryType::Picking) ++pickings;
            if (e.type != DiaryType::Note) continue;
            ++notes;
            noteBytes += e.length;
        }
        if (old == nullptr && picking && pickings >= kMaxPickings)
            return "diary full: 128 pickings";
        const uint32_t newLength = old != nullptr && length == 0 ? old->length : length;
        if (type == DiaryType::Note &&
            (notes >= kMaxNotes || noteBytes + newLength > kMaxNoteBytes))
            return "diary full: delete or shorten notes (100 notes, 8 KB of text)";
        const uint32_t spare = type == DiaryType::FinalNote ? 0 : kSlotsPerSector;
        if (slotsUsed() + kHeaderSlots + textSlots(newLength) >
            kUsableSectors * kSlotsPerSector - spare)
            return kFull;
        return nullptr;
    }

    // `offset`: unix time at boot `op.boot`, 0 while unknown. `added` receives the new entry.
    const char* apply(const DiaryOp& op, uint32_t offset, DiaryEntry* added = nullptr)
    {
        const char* error = check(op);
        if (error != nullptr) return error;
        char text[kNoteSize] = {};
        DiaryEntry e;
        const DiaryEntry* old = op.kind == DiaryOp::Kind::Add ? nullptr : find(op.id);
        if (old != nullptr)
        {
            e = *old;
            if (!readText(*old, text)) return "flash error";
        }
        else
        {
            if (mNextId == UINT16_MAX) return kFull;
            e.id = mNextId;
            e.type = op.type;
            e.boot = op.boot;
            e.uptimeS = op.uptimeS;
            e.unixS = offset == 0 ? 0 : offset + op.uptimeS;
        }
        if (op.kind == DiaryOp::Kind::Remove)
        {
            const uint16_t id = e.id;
            e = DiaryEntry();
            e.type = DiaryType::Delete;
            e.id = id;
            text[0] = '\0';
        }
        else
        {
            if (op.text[0] != '\0') std::memcpy(text, op.text, kNoteSize);
            if (op.unixS != 0) e.unixS = op.unixS;
            if (e.type == DiaryType::Picking)
            {
                if (op.grams != 0) e.grams = static_cast<uint16_t>(op.grams);
                if (op.flush != 0) e.flush = op.flush;
                if (e.flush == 0) e.flush = suggestFlush(e.unixS);
            }
        }
        e.length = static_cast<uint16_t>(std::strlen(text));
        if (!write(e, text)) return "flash error";
        index(e);
        if (added != nullptr) *added = e;
        return nullptr;
    }

    // Records when `boot` began, so that its undated entries can be dated. False to try again.
    bool clockKnown(uint32_t boot, uint32_t offset)
    {
        if (boot == mClockBoot && offset == mClockUnix) return true;
        bool undated = false;
        for (uint32_t i = 0; i < mCount; ++i)
            undated = undated || (mEntries[i].unixS == 0 && mEntries[i].boot == boot);
        if (!undated) return true;
        DiaryEntry e;
        e.type = DiaryType::Clock;
        e.boot = boot;
        e.unixS = offset;
        if (slotsUsed() + kHeaderSlots > kUsableSectors * kSlotsPerSector) return true;
        if (!write(e, "")) return false;
        index(e);
        return true;
    }

    // False if it could not yet: call again, with prepare() in between.
    bool clear()
    {
        mClearPending = true;
        if (!mLog.clear()) return false;
        mClearPending = false;
        mCount = 0;
        mNextId = 1;
        mClockBoot = mClockUnix = 0;
        return true;
    }
    // The clearing waits for a sector that will not erase.
    bool stuck() const { return mClearPending && mLog.stuck(); }
    // At most one try at an erase. True if a sector was erased.
    bool prepare() { return mLog.prepare() && !mLog.stuck(); }

    // Live notes, pickings and the final note, oldest id first.
    uint32_t count() const { return mCount; }
    const DiaryEntry& at(uint32_t i) const { return mEntries[i]; }
    const DiaryEntry* find(uint16_t id) const
    {
        for (uint32_t i = 0; i < mCount; ++i)
            if (mEntries[i].id == id) return &mEntries[i];
        return nullptr;
    }

    // `to` holds kNoteSize.
    bool readText(const DiaryEntry& e, char* to) const
    {
        to[0] = '\0';
        if (e.length >= kNoteSize) return false;
        uint8_t raw[(kNoteSize + kSlot - 1) / kSlot * kSlot];
        const uint32_t slots = textSlots(e.length);
        if (slots != 0 && !mLog.readSlots(mLog.sectorOf(e.seq), e.slot + kHeaderSlots, raw, slots))
            return false;
        std::memcpy(to, raw, e.length);
        to[e.length] = '\0';
        return true;
    }

    // use(FlushSum) for each flush picked from, in order, until it returns false. `startUnix`: when
    // the grow began, 0 if unknown.
    template <typename Use>
    void flushes(uint32_t startUnix, Use&& use) const
    {
        uint32_t previous = startUnix;
        for (uint32_t flush = 1; flush <= kMaxFlush; ++flush)
        {
            uint32_t grams = 0;
            uint32_t first = 0;
            for (uint32_t i = 0; i < mCount; ++i)
            {
                const DiaryEntry& e = mEntries[i];
                if (e.type != DiaryType::Picking || e.flush != flush) continue;
                grams += e.grams;
                if (e.unixS != 0 && (first == 0 || e.unixS < first)) first = e.unixS;
            }
            if (grams == 0) continue;
            const bool known = first != 0 && previous != 0 && first >= previous;
            const uint32_t days = known ? (first - previous) / 86400 : FlushSum::kNoDays;
            if (!use(FlushSum{static_cast<uint8_t>(flush), grams, days})) return;
            previous = first;
        }
    }

    // The flush a picking at `unixS` (0: unknown) would belong to: that of the latest picking,
    // or the next one if it was more than kFlushGapDays before.
    uint8_t suggestFlush(uint32_t unixS) const
    {
        const DiaryEntry* latest = nullptr;
        for (uint32_t i = 0; i < mCount; ++i)
        {
            const DiaryEntry& e = mEntries[i];
            if (e.type != DiaryType::Picking) continue;
            if (latest == nullptr || e.flush > latest->flush ||
                (e.flush == latest->flush && e.unixS > latest->unixS))
                latest = &e;
        }
        if (latest == nullptr) return 1;
        const bool next =
            unixS != 0 && latest->unixS != 0 && unixS > latest->unixS + kFlushGapDays * 86400;
        return static_cast<uint8_t>(next && latest->flush < kMaxFlush ? latest->flush + 1
                                                                      : latest->flush);
    }

    uint32_t slotsUsed() const
    {
        return mLog.newestSeq() == 0
                   ? 0
                   : (mLog.newestSeq() - mLog.oldestSeq()) * kSlotsPerSector + mLog.head();
    }

   private:
    static constexpr uint8_t kMagic = 0xB7;
    static constexpr const char* kFull = "diary area full: finish the grow";

    static const uint8_t* bytes(const char* text) { return reinterpret_cast<const uint8_t*>(text); }
    static uint32_t textSlots(uint32_t length) { return (length + kSlot - 1) / kSlot; }

    bool write(DiaryEntry& e, const char* text)
    {
        uint8_t raw[(kHeaderSlots + (kNoteSize + kSlot - 1) / kSlot) * kSlot] = {};
        raw[0] = kMagic;
        raw[1] = static_cast<uint8_t>(e.type);
        raw[2] = static_cast<uint8_t>(e.id);
        raw[3] = static_cast<uint8_t>(e.id >> 8);
        put32(raw + 4, e.unixS);
        put32(raw + 8, e.boot);
        put32(raw + 12, e.uptimeS);
        raw[16] = static_cast<uint8_t>(e.grams);
        raw[17] = static_cast<uint8_t>(e.grams >> 8);
        raw[18] = e.flush;
        raw[20] = static_cast<uint8_t>(e.length);
        raw[21] = static_cast<uint8_t>(e.length >> 8);
        const uint16_t textCrc = crc16(bytes(text), e.length);
        raw[22] = static_cast<uint8_t>(textCrc);
        raw[23] = static_cast<uint8_t>(textCrc >> 8);
        const uint16_t crc = crc16(raw, kHeaderSlots * kSlot - 2);
        raw[30] = static_cast<uint8_t>(crc);
        raw[31] = static_cast<uint8_t>(crc >> 8);
        std::memcpy(raw + kHeaderSlots * kSlot, text, e.length);
        const uint32_t slots = kHeaderSlots + textSlots(e.length);
        if (!mLog.append(raw, slots)) return false;
        e.seq = mLog.newestSeq();
        e.slot = static_cast<uint16_t>(mLog.head() - slots);
        return true;
    }

    bool readHeader(uint32_t seq, uint32_t slot, DiaryEntry& e, uint16_t& textCrc) const
    {
        uint8_t raw[kHeaderSlots * kSlot];
        if (!mLog.readSlots(mLog.sectorOf(seq), slot, raw, kHeaderSlots) || raw[0] != kMagic)
            return false;
        const uint16_t crc = static_cast<uint16_t>(raw[30] | raw[31] << 8);
        if (crc16(raw, sizeof(raw) - 2) != crc) return false;
        e.type = static_cast<DiaryType>(raw[1]);
        e.id = static_cast<uint16_t>(raw[2] | raw[3] << 8);
        e.unixS = get32(raw + 4);
        e.boot = get32(raw + 8);
        e.uptimeS = get32(raw + 12);
        e.grams = static_cast<uint16_t>(raw[16] | raw[17] << 8);
        e.flush = raw[18];
        e.length = static_cast<uint16_t>(raw[20] | raw[21] << 8);
        textCrc = static_cast<uint16_t>(raw[22] | raw[23] << 8);
        e.seq = seq;
        e.slot = static_cast<uint16_t>(slot);
        return e.length < kNoteSize && slot + kHeaderSlots + textSlots(e.length) <= kSlotsPerSector;
    }

    // Applies one record, in the order written.
    void index(const DiaryEntry& e)
    {
        if (e.type == DiaryType::Clock)
        {
            mClockBoot = e.boot;
            mClockUnix = e.unixS;
            for (uint32_t i = 0; i < mCount; ++i)
            {
                DiaryEntry& old = mEntries[i];
                if (old.unixS == 0 && old.boot == e.boot) old.unixS = e.unixS + old.uptimeS;
            }
            return;
        }
        if (e.id >= mNextId) mNextId = static_cast<uint16_t>(e.id + 1);
        uint32_t i = 0;
        while (i < mCount && mEntries[i].id != e.id) ++i;
        if (e.type == DiaryType::Delete)
        {
            if (i == mCount) return;
            for (--mCount; i < mCount; ++i) mEntries[i] = mEntries[i + 1];
            return;
        }
        // Only one final note: the newest.
        if (e.type == DiaryType::FinalNote)
            for (uint32_t j = 0; j < mCount; ++j)
                if (mEntries[j].type == DiaryType::FinalNote && mEntries[j].id != e.id)
                {
                    for (--mCount; j < mCount; ++j) mEntries[j] = mEntries[j + 1];
                    index(e);
                    return;
                }
        if (i == mCount)
        {
            if (mCount == kMaxEntries) return;
            ++mCount;
        }
        DiaryEntry dated = e;
        // A record written without a date, after its boot's clock record.
        if (dated.unixS == 0 && dated.boot == mClockBoot && mClockBoot != 0)
            dated.unixS = mClockUnix + dated.uptimeS;
        mEntries[i] = dated;
    }

    RingLog mLog;
    DiaryEntry mEntries[kMaxEntries];
    uint32_t mCount = 0;
    uint16_t mNextId = 1;
    uint32_t mClockBoot = 0;
    uint32_t mClockUnix = 0;
    bool mClearPending = false;
};
