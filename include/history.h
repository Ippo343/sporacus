#pragma once

// The three tiers on flash: writing them, and reading them back oldest first. Not thread safe: a
// reader in another task needs one lock around every call of both.

#include <cstdint>

#include "history-record.h"
#include "ring-log.h"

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
                {flash, spec(Tier::Coarse).area, 2, spec(Tier::Coarse).slotSize}}
    {
    }

    // `storedBoot` is the last boot number saved outside this partition. Returns this boot's, which
    // the caller saves before appending anything.
    uint32_t mount(uint32_t storedBoot)
    {
        uint32_t last = storedBoot;
        for (uint32_t i = 0; i < kTiers; ++i)
        {
            mLogs[i].mount();
            mWriters[i] = Writer();
            const uint32_t found = newestBoot(mLogs[i], kTierSpecs[i]);
            if (found > last) last = found;
        }
        mBoot = last + 1;
        mOffset = 0;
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
        return true;
    }

    // At most one erase a call, so the caller can time it. True if it tried one. The tiers take
    // turns, so one that keeps failing does not keep the others from trying again.
    bool prepare()
    {
        for (uint32_t i = 0; i < kTiers; ++i)
        {
            const uint32_t tier = (mNextPrepare + i) % kTiers;
            if (!mLogs[tier].prepare()) continue;
            mNextPrepare = (tier + 1) % kTiers;
            return true;
        }
        return false;
    }

    uint32_t boot() const { return mBoot; }
    uint32_t offset() const { return mOffset; }
    const RingLog& log(Tier tier) const { return mLogs[static_cast<uint32_t>(tier)]; }

   private:
    struct Writer
    {
        bool open = false;  // the next period can follow without a new mark
        uint32_t nextS = 0;
        uint16_t seed = 0;
    };

    // The boot of the last mark in the newest sector that has one.
    static uint32_t newestBoot(const RingLog& log, const TierSpec& tier)
    {
        for (uint32_t back = 0; back < log.sectors() && back < log.newestSeq(); ++back)
        {
            const uint32_t seq = log.newestSeq() - back;
            if (!log.holds(seq)) continue;
            uint32_t boot = 0;
            const uint32_t sector = log.sectorOf(seq);
            for (uint32_t slot = 0; slot + tier.markSlots() <= log.slots(); ++slot)
            {
                uint8_t bytes[kMarkSize];
                HistoryRecord::Mark mark;
                uint16_t seed;
                if (log.readSlots(sector, slot, bytes, 1) && bytes[0] == HistoryRecord::kMark &&
                    log.readSlots(sector, slot, bytes, tier.markSlots()) &&
                    HistoryRecord::decodeMark(bytes, mark, seed))
                    boot = mark.boot;
            }
            if (boot != 0) return boot;
        }
        return 0;
    }

    RingLog mLogs[kTiers];
    Writer mWriters[kTiers];
    uint32_t mBoot = 0;
    uint32_t mOffset = 0;
    uint32_t mNextPrepare = 0;  // the tier prepare() looks at first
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

// Walks one tier oldest to newest, a little per call, while the History goes on writing.
class HistoryReader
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

    HistoryReader(const History& history, Tier tier, const Position& from = Position())
        : mHistory(history),
          mTier(spec(tier)),
          mLog(history.log(tier)),
          mFrom(from),
          mAt{from.seq, 0},
          mAny(from.boot != 0),
          mBoot(from.boot),
          mUptimeS(from.uptimeS)
    {
    }

    // Where to continue from.
    Position position() const
    {
        if (mAt.seq == mFrom.seq && mAt.slot < mFrom.slot) return mFrom;
        return {mAt.seq, mAt.slot, mAny ? mBoot : 0, mUptimeS};
    }

    Step next(HistoryEntry& entry)
    {
        const uint32_t newest = mLog.newestSeq();
        if (newest == 0) return Step::End;
        const uint32_t oldest = newest >= mLog.sectors() ? newest - mLog.sectors() + 1 : 1;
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
                if (slot + mTier.markSlots() <= mLog.slots() &&
                    mLog.readSlots(sector, slot, bytes, mTier.markSlots()) &&
                    HistoryRecord::decodeMark(bytes, mark, seed))
                {
                    mMarked = true;
                    mMark = mark;
                    mSeed = seed;
                    mFirst = slot + mTier.markSlots();
                    mAt.slot = mFirst;
                }
                continue;
            }
            Sample sample;
            if (!mMarked || !HistoryRecord::decodeData(bytes, mTier, mSeed, sample)) continue;
            if (mAt.seq == mFrom.seq && slot < mFrom.slot) continue;
            const uint32_t uptimeS = mMark.uptimeS + (slot - mFirst) * mTier.periodS;
            const uint32_t offset = offsetOf(mMark.boot);
            entry = {mMark.boot, uptimeS, offset == 0 ? 0 : offset + uptimeS,
                     mAny && (mMark.boot != mBoot || uptimeS != mUptimeS + mTier.periodS), sample};
            mAny = true;
            mBoot = mMark.boot;
            mUptimeS = uptimeS;
            return Step::Entry;
        }
        if (mAt.seq == newest) return Step::End;
        return leave(newest);
    }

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

    // The next sound mark at or after `slot`, which ends up behind it.
    bool findMark(uint32_t seq, uint32_t& slot, HistoryRecord::Mark& mark) const
    {
        if (!mLog.holds(seq)) return false;
        const uint32_t sector = mLog.sectorOf(seq);
        for (; slot + mTier.markSlots() <= mLog.slots(); ++slot)
        {
            uint8_t bytes[kMarkSize];
            uint16_t seed;
            if (!mLog.readSlots(sector, slot, bytes, 1) || bytes[0] != HistoryRecord::kMark)
                continue;
            if (mLog.readSlots(sector, slot, bytes, mTier.markSlots()) &&
                HistoryRecord::decodeMark(bytes, mark, seed))
            {
                slot += mTier.markSlots();
                return true;
            }
        }
        return false;
    }

    const History& mHistory;
    const TierSpec& mTier;
    const RingLog& mLog;
    const Position mFrom;
    Position mAt;          // seq and slot only
    bool mMarked = false;  // the mark below is this sector's
    HistoryRecord::Mark mMark{};
    uint16_t mSeed = 0;
    uint32_t mFirst = 0;  // slot of the first record after the mark
    bool mAny = false;
    uint32_t mBoot = 0;
    uint32_t mUptimeS = 0;
    uint32_t mDatedBoot = 0;
    uint32_t mDatedOffset = 0;
};
