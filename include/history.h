#pragma once

// The three tiers and the event log on flash: writing them, and reading them back oldest first. Not
// thread safe: a reader in another task needs one lock around every call of both.

#include <cstdint>

#include "event-record.h"
#include "history-record.h"
#include "ring-log.h"

constexpr uint8_t kEventTierId = 3;
constexpr uint32_t kLogs = kTiers + 1;  // the tiers, then the events
constexpr uint32_t kEventMarkSlots = kMarkSize / kEventSlot;
// What is surely there, in one-slot events.
constexpr uint32_t kEventCapacity = (FlashLayout::kEvents.size / Flash::kSectorSize - 2) *
                                    (RingLog::slotsPerSector(kEventSlot) - kEventMarkSlots);
static_assert(kEventCapacity >= 60 * 540, "events hold less than 60 days at 540 a day");

class History
{
   public:
    // Nothing earlier than 2026-01-01 is a real time.
    static constexpr uint32_t kMinUnix = 1767225600;
    // A source that only jitters does not earn a new mark.
    static constexpr uint32_t kClockToleranceS = 2;

    explicit History(Flash& flash)
        : mLogs{{flash, spec(Tier::Fine).area, 0, spec(Tier::Fine).slotSize},
                {flash, spec(Tier::Medium).area, 1, spec(Tier::Medium).slotSize},
                {flash, spec(Tier::Coarse).area, 2, spec(Tier::Coarse).slotSize},
                {flash, FlashLayout::kEvents, kEventTierId, kEventSlot}}
    {
    }

    // `storedBoot` is the last boot number saved outside this partition. Returns this boot's, which
    // the caller saves before appending anything.
    uint32_t mount(uint32_t storedBoot)
    {
        uint32_t last = storedBoot;
        for (uint32_t i = 0; i < kLogs; ++i)
        {
            mLogs[i].mount();
            mWriters[i] = Writer();
            const uint32_t found = newestBoot(mLogs[i], markSlots(i));
            if (found > last) last = found;
        }
        mBoot = last + 1;
        mOffset = 0;
        mClearing = 0;
        return mBoot;
    }

    // `startS` is the uptime at which the period began, a multiple of the tier's period.
    bool append(Tier tier, uint32_t startS, const Sample& sample)
    {
        const uint32_t i = static_cast<uint32_t>(tier);
        const TierSpec& s = kTierSpecs[i];
        RingLog& log = mLogs[i];
        Writer& writer = mWriters[i];

        uint8_t buffer[kMarkSize + 16];
        uint32_t used = 0;
        // Every sector starts with a mark, and so does every break in the run of periods.
        if (!writer.open || startS != writer.nextS || !log.fits(1))
        {
            writer.seed = HistoryRecord::encodeMark(buffer, {mBoot, startS, mOffset});
            used = kMarkSize;
        }
        HistoryRecord::encodeData(buffer + used, s, sample, writer.seed);
        used += s.slotSize;
        writer.open = log.append(buffer, used / s.slotSize);
        writer.nextS = startS + s.periodS;
        return writer.open;
    }

    // `event.uptimeS` is when it happened: now, for events in the order they happen.
    bool append(const Event& event)
    {
        Writer& writer = mWriters[kTiers];
        RingLog& log = mLogs[kTiers];
        const uint32_t slots = EventRecord::slotsOf(event);

        uint8_t buffer[kMarkSize + EventRecord::kMaxSlots * kEventSlot];
        uint32_t used = 0;
        // nextS holds the mark's uptime.
        if (!writer.open || event.uptimeS < writer.nextS ||
            event.uptimeS - writer.nextS > kEventMaxDelta || !log.fits(slots))
        {
            writer.seed = HistoryRecord::encodeMark(buffer, {mBoot, event.uptimeS, mOffset});
            writer.nextS = event.uptimeS;
            used = kMarkSize;
        }
        EventRecord::encode(buffer + used, event, writer.nextS, writer.seed);
        used += slots * kEventSlot;
        writer.open = log.append(buffer, used / kEventSlot);
        return writer.open;
    }

    // Dates everything this boot has written or will write. False if the time cannot be real.
    bool clockKnown(uint32_t unixS, uint32_t uptimeS)
    {
        if (unixS < kMinUnix || unixS <= uptimeS) return false;
        const uint32_t offset = unixS - uptimeS;
        const uint32_t change = offset > mOffset ? offset - mOffset : mOffset - offset;
        if (mOffset != 0 && change <= kClockToleranceS) return true;
        mOffset = offset;
        // Written at once: the power may go before the next record.
        for (uint32_t i = 0; i < kTiers; ++i)
        {
            Writer& writer = mWriters[i];
            uint8_t mark[kMarkSize];
            const uint16_t seed =
                HistoryRecord::encodeMark(mark, {mBoot, writer.open ? writer.nextS : 0, mOffset});
            const bool written = mLogs[i].append(mark, kTierSpecs[i].markSlots());
            writer.seed = seed;
            writer.open = writer.open && written;
        }
        mWriters[kTiers].open = false;  // a new mark, with the offset
        Event event;
        event.uptimeS = uptimeS;
        event.kind = EventKind::ClockSet;
        append(event);
        return true;
    }

    // Forgets all readings and events: startClear(), then clearStep() until it returns true,
    // with prepare() in between. After a power cut each log is as before or cleared; start again.
    void startClear() { mClearing = (1U << kLogs) - 1; }
    bool clearStep()
    {
        for (uint32_t i = 0; i < kLogs; ++i)
        {
            if ((mClearing & (1U << i)) == 0 || !mLogs[i].clear()) continue;
            mClearing &= ~(1U << i);
            mWriters[i].open = false;  // the new sector starts with a mark
        }
        return mClearing == 0;
    }
    bool clearing() const { return mClearing != 0; }
    // All that is left to clear waits for sectors that will not erase.
    bool clearStuck() const
    {
        for (uint32_t i = 0; i < kLogs; ++i)
            if ((mClearing & (1U << i)) != 0 && !mLogs[i].stuck()) return false;
        return mClearing != 0;
    }

    // At most one try at an erase a call. True if a sector was erased: a failed try leaves the
    // caller's window free, so that a bad sector holds nobody else up. The tiers take turns.
    bool prepare()
    {
        for (uint32_t i = 0; i < kLogs; ++i)
        {
            const uint32_t log = (mNextPrepare + i) % kLogs;
            if (!mLogs[log].prepare()) continue;
            mNextPrepare = (log + 1) % kLogs;
            return !mLogs[log].stuck();
        }
        return false;
    }

    uint32_t boot() const { return mBoot; }
    uint32_t offset() const { return mOffset; }
    const RingLog& log(Tier tier) const { return mLogs[static_cast<uint32_t>(tier)]; }
    const RingLog& events() const { return mLogs[kTiers]; }

   private:
    struct Writer
    {
        bool open = false;  // the next period can follow without a new mark
        uint32_t nextS = 0;
        uint16_t seed = 0;
    };

    // The boot of the last mark in the newest sector that has one.
    static uint32_t newestBoot(const RingLog& log, uint32_t markSlots)
    {
        for (uint32_t back = 0; back < log.sectors() && back < log.newestSeq(); ++back)
        {
            const uint32_t seq = log.newestSeq() - back;
            if (!log.holds(seq)) continue;
            uint32_t boot = 0;
            const uint32_t sector = log.sectorOf(seq);
            for (uint32_t slot = 0; slot + markSlots <= log.slots(); ++slot)
            {
                uint8_t bytes[kMarkSize];
                HistoryRecord::Mark mark;
                uint16_t seed;
                if (log.readSlots(sector, slot, bytes, 1) && bytes[0] == HistoryRecord::kMark &&
                    log.readSlots(sector, slot, bytes, markSlots) &&
                    HistoryRecord::decodeMark(bytes, mark, seed))
                    boot = mark.boot;
            }
            if (boot != 0) return boot;
        }
        return 0;
    }

    static uint32_t markSlots(uint32_t log)
    {
        return log < kTiers ? kTierSpecs[log].markSlots() : kEventMarkSlots;
    }

    RingLog mLogs[kLogs];
    Writer mWriters[kLogs];
    uint32_t mBoot = 0;
    uint32_t mOffset = 0;
    uint32_t mClearing = 0;     // a bit per log still to clear
    uint32_t mNextPrepare = 0;  // the log prepare() looks at first
};

struct HistoryEntry
{
    uint32_t boot;
    uint32_t uptimeS;  // start of the period
    uint32_t unixS;    // 0 while unknown
    bool gap;          // does not follow the previous entry
    Sample sample;
};

struct HistoryPosition
{
    uint32_t seq = 0;  // 0: the oldest there is
    uint32_t slot = 0;
    uint32_t boot = 0;  // of the entry before it, to see a gap; 0: none
    uint32_t uptimeS = 0;
};

struct EventEntry
{
    uint32_t boot;
    uint32_t unixS;  // 0 while unknown
    Event event;
};

// Walks a log oldest to newest, a little per call, while the History goes on writing.
class LogWalker
{
   public:
    using Position = HistoryPosition;

    enum class Step : uint8_t
    {
        Entry,  // `entry` is filled in
        More,   // nothing yet, call again
        End,    // caught up; calling again later finds what was written since
    };

    static constexpr uint32_t kSlotsPerStep = 32;

    // Where to continue from.
    Position position() const
    {
        if (mAt.seq == mFrom.seq && mAt.slot < mFrom.slot) return mFrom;
        return {mAt.seq, mAt.slot, mAny ? mBoot : 0, mUptimeS};
    }

   protected:
    LogWalker(const History& history, const RingLog& log, uint32_t markSlots, const Position& from)
        : mAny(from.boot != 0),
          mBoot(from.boot),
          mUptimeS(from.uptimeS),
          mHistory(history),
          mLog(log),
          mMarkSlots(markSlots),
          mFrom(from),
          mAt{from.seq, 0}
    {
    }

    // Calls `record(sector, slot, bytes)` for each slot after a mark, until it returns true.
    template <typename Record>
    Step walk(Record&& record)
    {
        const uint32_t newest = mLog.newestSeq();
        if (newest == 0) return Step::End;
        const uint32_t oldest = mLog.oldestSeq();
        if (mAt.seq < oldest) enter(oldest);
        if (mAt.seq > newest) return Step::End;
        if (!mLog.holds(mAt.seq)) return leave(newest);

        const uint32_t sector = mLog.sectorOf(mAt.seq);
        const uint32_t limit = mAt.seq == newest ? mLog.head() : mLog.slots();
        for (uint32_t examined = 0; mAt.slot < limit; ++examined)
        {
            if (examined == kSlotsPerStep) return Step::More;
            uint8_t bytes[kMarkSize];
            const uint32_t slot = mAt.slot++;
            if (!mLog.readSlots(sector, slot, bytes, 1)) continue;
            if (bytes[0] == HistoryRecord::kMark)
            {
                HistoryRecord::Mark mark;
                uint16_t seed;
                if (slot + mMarkSlots <= mLog.slots() &&
                    mLog.readSlots(sector, slot, bytes, mMarkSlots) &&
                    HistoryRecord::decodeMark(bytes, mark, seed))
                {
                    mMarked = true;
                    mMark = mark;
                    mSeed = seed;
                    mFirst = slot + mMarkSlots;
                    mAt.slot = mFirst;
                }
                continue;
            }
            if (!mMarked || (mAt.seq == mFrom.seq && slot < mFrom.slot)) continue;
            if (record(sector, slot, bytes)) return Step::Entry;
        }
        if (mAt.seq == newest) return Step::End;
        return leave(newest);
    }

    // The latest offset any mark of that boot carries: from here on, the last sector that starts
    // with the boot holds it. At most one short read per sector and one sector.
    uint32_t offsetOf(uint32_t boot)
    {
        if (boot == mHistory.boot()) return mHistory.offset();
        if (boot == mDatedBoot) return mDatedOffset;
        uint32_t last = mAt.seq;
        HistoryRecord::Mark mark;
        uint32_t slot = 0;
        for (uint32_t seq = mAt.seq + 1; seq <= mLog.newestSeq(); ++seq)
        {
            slot = 0;
            if (!findMark(seq, slot, mark)) continue;
            if (mark.boot != boot) break;
            last = seq;
        }
        mDatedBoot = boot;
        mDatedOffset = 0;
        for (slot = 0; findMark(last, slot, mark);)
            if (mark.boot == boot && mark.offset != 0) mDatedOffset = mark.offset;
        return mDatedOffset;
    }

    void passed(uint32_t uptimeS)
    {
        mAny = true;
        mBoot = mMark.boot;
        mUptimeS = uptimeS;
    }

    void skip(uint32_t slots) { mAt.slot += slots; }

    HistoryRecord::Mark mMark{};  // of the sector being read
    uint16_t mSeed = 0;
    uint32_t mFirst = 0;  // slot of the first record after the mark
    bool mAny;
    uint32_t mBoot;
    uint32_t mUptimeS;

   private:
    void enter(uint32_t seq)
    {
        mAt = {seq, 0};
        mMarked = false;
    }

    Step leave(uint32_t newest)
    {
        if (mAt.seq >= newest) return Step::End;
        enter(mAt.seq + 1);
        return Step::More;
    }

    // The next sound mark at or after `slot`, which ends up behind it.
    bool findMark(uint32_t seq, uint32_t& slot, HistoryRecord::Mark& mark) const
    {
        if (!mLog.holds(seq)) return false;
        const uint32_t sector = mLog.sectorOf(seq);
        for (; slot + mMarkSlots <= mLog.slots(); ++slot)
        {
            uint8_t bytes[kMarkSize];
            uint16_t seed;
            if (!mLog.readSlots(sector, slot, bytes, 1) || bytes[0] != HistoryRecord::kMark)
                continue;
            if (mLog.readSlots(sector, slot, bytes, mMarkSlots) &&
                HistoryRecord::decodeMark(bytes, mark, seed))
            {
                slot += mMarkSlots;
                return true;
            }
        }
        return false;
    }

    const History& mHistory;

   protected:
    const RingLog& mLog;

   private:
    const uint32_t mMarkSlots;
    const Position mFrom;
    Position mAt;          // seq and slot only
    bool mMarked = false;  // mMark is this sector's
    uint32_t mDatedBoot = 0;
    uint32_t mDatedOffset = 0;
};

// Walks one tier.
class HistoryReader : public LogWalker
{
   public:
    HistoryReader(const History& history, Tier tier, const Position& from = Position())
        : LogWalker(history, history.log(tier), spec(tier).markSlots(), from), mTier(spec(tier))
    {
    }

    Step next(HistoryEntry& entry)
    {
        return walk(
            [&](uint32_t, uint32_t slot, uint8_t* bytes)
            {
                Sample sample;
                if (!HistoryRecord::decodeData(bytes, mTier, mSeed, sample)) return false;
                const uint32_t uptimeS = mMark.uptimeS + (slot - mFirst) * mTier.periodS;
                const uint32_t offset = offsetOf(mMark.boot);
                entry = {mMark.boot, uptimeS, offset == 0 ? 0 : offset + uptimeS,
                         mAny && (mMark.boot != mBoot || uptimeS != mUptimeS + mTier.periodS),
                         sample};
                passed(uptimeS);
                return true;
            });
    }

   private:
    const TierSpec& mTier;
};

// Walks the event log.
class EventReader : public LogWalker
{
   public:
    EventReader(const History& history, const Position& from = Position())
        : LogWalker(history, history.events(), kEventMarkSlots, from)
    {
    }

    Step next(EventEntry& entry)
    {
        return walk(
            [&](uint32_t sector, uint32_t slot, uint8_t* bytes)
            {
                Event event;
                if (!EventRecord::decode(bytes, mMark.uptimeS, mSeed, event)) return false;
                if (event.kind == EventKind::Setting)
                {
                    uint8_t extra[kEventSlot];
                    uint32_t length = 0;
                    if (slot + 1 >= mLog.slots() || !mLog.readSlots(sector, slot + 1, extra, 1) ||
                        !EventRecord::decodeExtra(extra, mSeed, event, length))
                        return false;
                    // Only what was read is passed over: after a power cut the rest may hold the
                    // next boot's records. A name that cannot be read whole is dropped.
                    const uint32_t more = EventRecord::whoSlots(length);
                    uint32_t got = 0;
                    while (got < more && slot + 2 + got < mLog.slots() &&
                           mLog.readSlots(sector, slot + 2 + got, extra, 1) &&
                           EventRecord::decodeName(extra, mSeed, got, length, event))
                        ++got;
                    if (got < more) std::memset(event.who, 0, sizeof(event.who));
                    skip(1 + got);
                }
                const uint32_t offset = offsetOf(mMark.boot);
                entry = {mMark.boot, offset == 0 ? 0 : offset + event.uptimeS, event};
                passed(event.uptimeS);
                return true;
            });
    }
};
