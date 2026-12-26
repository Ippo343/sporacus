#pragma once

// Writes the harvest report of a finishing grow, a bounded step at a time: it frees a slot, sums
// the coarse tier into days, collects setting changes and faults from the event log, then writes
// the body with the diary and reads it back. Safe to start again after a power cut: a report of
// this very finish that is already there is accepted, any other of the same grow removed.
//
// A day is 24 h from the grow's start. Undated time counts in the totals. Past kMaxLines days,
// neighbouring lines are merged. The newest, unfinished 10 min of the coarse tier are not in it,
// nor is what the tiers no longer hold (coarse: about 6 months, events: 60 days of busy ones).

#include <cstdint>
#include <cstring>

#include "history.h"
#include "report.h"

// The grow being finished, as it was saved when finishing began.
struct GrowFacts
{
    uint32_t growId = 0;
    uint32_t startBoot = 0;
    uint32_t startUptimeS = 0;
    uint32_t endBoot = 0;
    uint32_t endUptimeS = 0;
    uint32_t startUnix = 0;
    uint32_t endUnix = 0;
    bool startApprox = false;
    char name[33] = {};
    ClimateSettings settings;
};

inline bool sameGrow(const ReportInfo& r, const GrowFacts& f)
{
    return r.valid && r.growId == f.growId && r.startBoot == f.startBoot &&
           r.startUptimeS == f.startUptimeS;
}
// The report of this finish, or kUnknown.
inline uint32_t findReport(const ReportStore& store, const GrowFacts& f)
{
    for (uint32_t i = 0; i < kReportSlots; ++i)
    {
        const ReportInfo& r = store.info(i);
        if (sameGrow(r, f) && r.endBoot == f.endBoot && r.endUptimeS == f.endUptimeS) return i;
    }
    return kUnknown;
}

class ReportBuilder
{
   public:
    static constexpr uint32_t kStepsPerCall = 100;  // of the readers, 32 slots each

    enum class Result : uint8_t
    {
        Running,
        Done,
        Failed,
    };

    ReportBuilder(const History& history, const Diary& diary, ReportStore& store,
                  const GrowFacts& facts)
        : mDiary(diary),
          mStore(store),
          mFacts(facts),
          mSamples(history, Tier::Coarse),
          mEvents(history)
    {
    }

    // `erased`: a sector has already been erased in this window; set if this call erases one.
    Result step(bool& erased)
    {
        switch (mPhase)
        {
            case Phase::Free:
                return freeSlot(erased);
            case Phase::Erase:
                if (erased) return Result::Running;
                erased = true;
                if (!mStore.erase(mSlot, mSector)) return Result::Failed;
                if (++mSector == kReportSize / Flash::kSectorSize) mPhase = Phase::Samples;
                return Result::Running;
            case Phase::Samples:
                samples();
                return Result::Running;
            case Phase::Events:
                events();
                return Result::Running;
            case Phase::Write:
                break;
        }
        return write();
    }

    const char* phase() const
    {
        constexpr const char* kNames[] = {"erasing", "erasing", "days", "events", "writing"};
        return kNames[static_cast<uint8_t>(mPhase)];
    }

   private:
    enum class Phase : uint8_t
    {
        Free,
        Erase,
        Samples,
        Events,
        Write,
    };

    struct Change
    {
        uint32_t unixS;
        uint8_t setting;
        uint8_t source;
        int16_t before;
        int16_t after;
    };
    struct FaultSpan
    {
        uint32_t unixS;
        uint32_t seconds;
        uint8_t fault;
        bool ongoing;
    };
    struct Open
    {
        bool on = false;
        uint32_t boot = 0;
        uint32_t uptimeS = 0;
        uint32_t unixS = 0;
        bool restarted = false;  // there was a restart since
    };
    static constexpr uint32_t kFaults = 7;
    static bool climate(uint32_t fault)
    {
        return fault == static_cast<uint32_t>(Fault::TooCold) ||
               fault == static_cast<uint32_t>(Fault::TooHot) ||
               fault == static_cast<uint32_t>(Fault::TooDry);
    }

    Result freeSlot(bool& erased)
    {
        if (findReport(mStore, mFacts) != kUnknown) return Result::Done;
        for (uint32_t i = 0; i < kReportSlots; ++i)
        {
            if (!sameGrow(mStore.info(i), mFacts)) continue;
            if (erased) return Result::Running;
            erased = true;
            return mStore.erase(i) ? Result::Running : Result::Failed;
        }
        mSlot = mStore.freeSlot();
        if (mSlot == kUnknown) return Result::Failed;
        mPhase = Phase::Erase;
        return Result::Running;
    }

    bool after(uint32_t boot, uint32_t uptimeS, uint32_t fromBoot, uint32_t fromS) const
    {
        return boot > fromBoot || (boot == fromBoot && uptimeS >= fromS);
    }
    // [uptimeS, uptimeS + lengthS) of `boot` overlaps the grow.
    bool within(uint32_t boot, uint32_t uptimeS, uint32_t lengthS) const
    {
        return after(boot, uptimeS + lengthS - 1, mFacts.startBoot, mFacts.startUptimeS) &&
               !after(boot, uptimeS, mFacts.endBoot, mFacts.endUptimeS);
    }

    void dateEnd(uint32_t boot, uint32_t uptimeS, uint32_t unixS)
    {
        if (mFacts.endUnix == 0 && unixS != 0 && boot == mFacts.endBoot)
            mFacts.endUnix = unixS - uptimeS + mFacts.endUptimeS;
    }

    void samples()
    {
        HistoryEntry e;
        for (uint32_t i = 0; i < kStepsPerCall; ++i)
        {
            const LogWalker::Step step = mSamples.next(e);
            if (step == LogWalker::Step::End)
            {
                mPhase = Phase::Events;
                return;
            }
            if (step != LogWalker::Step::Entry) continue;
            dateEnd(e.boot, e.uptimeS, e.unixS);
            const uint32_t period = spec(Tier::Coarse).periodS;
            if (!within(e.boot, e.uptimeS, period)) continue;
            add(e, period);
        }
    }

    void add(const HistoryEntry& e, uint32_t period)
    {
        DayLine one;
        one.coveredS = period;
        one.misterS = e.sample.misterS;
        one.fansS = e.sample.fansS;
        if (e.sample.valid)
        {
            const Sample& s = e.sample;
            one.validS = period;
            one.temperatureSum = static_cast<int64_t>(s.temperature) * period;
            one.humiditySum = static_cast<int64_t>(s.humidity) * period;
            one.temperatureMin = s.temperatureMin;
            one.temperatureMax = s.temperatureMax;
            one.humidityMin = s.humidityMin;
            one.humidityMax = s.humidityMax;
            if (s.humidity >= mFacts.settings.target) one.aboveS = period;
        }
        mTotals.add(one);

        uint32_t day = 0;
        if (e.unixS != 0 && mFacts.startUnix != 0)
            day = e.unixS > mFacts.startUnix ? (e.unixS - mFacts.startUnix) / 86400 + 1 : 1;
        else if (e.boot == mFacts.startBoot)
            day =
                e.uptimeS > mFacts.startUptimeS ? (e.uptimeS - mFacts.startUptimeS) / 86400 + 1 : 1;
        if (day == 0)
        {
            mUndated.add(one);
            return;
        }
        // Nonsense far ahead would only be merged away.
        if (day > 3650) day = 3650;
        while ((day - 1) / mSpan >= kMaxLines) thin();
        const uint32_t at = (day - 1) / mSpan;
        mLines[at].add(one);
        if (at + 1 > mUsed) mUsed = at + 1;
    }

    void thin()
    {
        for (uint32_t i = 0; i < kMaxLines; ++i)
        {
            DayLine merged;
            if (2 * i < kMaxLines) merged = mLines[2 * i];
            if (2 * i + 1 < kMaxLines) merged.add(mLines[2 * i + 1]);
            mLines[i] = merged;
        }
        mSpan *= 2;
        mUsed = (mUsed + 1) / 2;
    }

    void events()
    {
        EventEntry e;
        for (uint32_t i = 0; i < kStepsPerCall; ++i)
        {
            const LogWalker::Step step = mEvents.next(e);
            if (step == LogWalker::Step::End)
            {
                for (uint32_t f = 0; f < kFaults; ++f)
                {
                    if (!mOpen[f].on) continue;
                    if (mOpen[f].restarted)
                        close(f, kUnknown, 0, 0, false);
                    else
                        close(f, mFacts.endBoot, mFacts.endUptimeS, 0, true);
                }
                mPhase = Phase::Write;
                return;
            }
            if (step != LogWalker::Step::Entry) continue;
            const Event& event = e.event;
            dateEnd(e.boot, event.uptimeS, e.unixS);
            if (event.fake || after(e.boot, event.uptimeS, mFacts.endBoot, mFacts.endUptimeS))
                continue;
            fault(e);
            if (!within(e.boot, event.uptimeS, 1)) continue;
            if (event.kind == EventKind::Setting && event.code < kSettingsCount)
            {
                if (mChanged == kMaxChanges)
                    ++mChangesOmitted;
                else
                    mChanges[mChanged++] = {e.unixS, event.code, static_cast<uint8_t>(event.source),
                                            event.before, event.after};
            }
        }
    }

    // Faults are followed from before the grow: one already on at its start counts from there.
    void fault(const EventEntry& e)
    {
        const Event& event = e.event;
        const bool before = !within(e.boot, event.uptimeS, 1);
        if (event.kind == EventKind::Boot)
        {
            // Faults are raised again after a restart if still so, except a climate alert that
            // was told: whether such a one goes on only a later event can say.
            for (uint32_t f = 0; f < kFaults; ++f)
            {
                if (!mOpen[f].on) continue;
                if (before)
                    mOpen[f].on = false;
                else if (climate(f))
                    mOpen[f].restarted = true;
                else
                    close(f, kUnknown, 0, 0, false);
            }
            return;
        }
        if (event.code >= kFaults) return;
        Open& open = mOpen[event.code];
        // Raised again: the one from before the restart had ended at some unknown time.
        if (event.kind == EventKind::FaultRaised && open.on && open.restarted)
            close(event.code, kUnknown, 0, 0, false);
        if (event.kind == EventKind::FaultRaised && !open.on)
        {
            if (before)
                open = {true, mFacts.startBoot, mFacts.startUptimeS, mFacts.startUnix};
            else
                open = {true, e.boot, event.uptimeS, e.unixS};
        }
        if (event.kind == EventKind::FaultCleared && open.on)
        {
            if (before)
                open.on = false;
            else
                close(event.code, e.boot, event.uptimeS, e.unixS, false);
        }
    }

    void close(uint32_t fault, uint32_t boot, uint32_t uptimeS, uint32_t unixS, bool ongoing)
    {
        Open& open = mOpen[fault];
        open.on = false;
        if (mFaulted == kMaxFaults)
        {
            ++mFaultsOmitted;
            return;
        }
        if (ongoing) unixS = mFacts.endUnix;
        uint32_t seconds = kUnknown;
        if (boot == open.boot && uptimeS >= open.uptimeS)
            seconds = uptimeS - open.uptimeS;
        else if (unixS != 0 && open.unixS != 0 && unixS >= open.unixS)
            seconds = unixS - open.unixS;
        mFaults[mFaulted++] = {open.unixS, seconds, static_cast<uint8_t>(fault), ongoing};
    }

    // The entries of `type`, by date, undated last.
    uint32_t sorted(DiaryType type, uint8_t* to) const
    {
        uint32_t n = 0;
        const auto key = [&](uint8_t i)
        {
            const uint32_t unixS = mDiary.at(i).unixS;
            return unixS == 0 ? UINT32_MAX : unixS;
        };
        for (uint32_t i = 0; i < mDiary.count(); ++i)
        {
            if (mDiary.at(i).type != type) continue;
            uint32_t at = n++;
            for (; at > 0 && key(to[at - 1]) > key(static_cast<uint8_t>(i)); --at)
                to[at] = to[at - 1];
            to[at] = static_cast<uint8_t>(i);
        }
        return n;
    }

    Result write()
    {
        static_assert(Diary::kMaxEntries <= 256);
        uint8_t pickings[Diary::kMaxEntries];
        uint8_t notes[Diary::kMaxEntries];
        const uint32_t pickingCount = sorted(DiaryType::Picking, pickings);
        const uint32_t noteCount = sorted(DiaryType::Note, notes);

        struct Flush
        {
            uint32_t grams;
            uint32_t first;
            bool any;
        };
        Flush flushes[kMaxFlush + 1] = {};
        ReportSummary s;
        for (uint32_t i = 0; i < pickingCount; ++i)
        {
            const DiaryEntry& e = mDiary.at(pickings[i]);
            Flush& f = flushes[e.flush <= kMaxFlush ? e.flush : kMaxFlush];
            if (!f.any) ++s.flushes;
            f.any = true;
            f.grams += e.grams;
            if (f.first == 0) f.first = e.unixS;
            s.grams += e.grams;
        }
        const DiaryEntry* final = nullptr;
        for (uint32_t i = 0; i < mDiary.count(); ++i)
        {
            const DiaryEntry& e = mDiary.at(i);
            // Only the one written for this finish.
            if (e.type == DiaryType::FinalNote && e.boot == mFacts.endBoot &&
                e.uptimeS == mFacts.endUptimeS)
                final = &e;
        }
        for (uint32_t i = 0; i < noteCount; ++i)
            s.noteBytes = static_cast<uint16_t>(s.noteBytes + 8 + mDiary.at(notes[i]).length);

        s.growId = mFacts.growId;
        s.startBoot = mFacts.startBoot;
        s.startUptimeS = mFacts.startUptimeS;
        s.endBoot = mFacts.endBoot;
        s.endUptimeS = mFacts.endUptimeS;
        s.startUnix = mFacts.startUnix;
        s.endUnix = mFacts.endUnix;
        s.startApprox = mFacts.startApprox;
        s.target = static_cast<uint16_t>(mFacts.settings.target);
        std::memcpy(s.name, mFacts.name, sizeof(s.name));
        s.pickings = static_cast<uint16_t>(pickingCount);
        s.notes = static_cast<uint16_t>(noteCount);
        s.finalLength = final != nullptr ? final->length : 0;
        s.lines = static_cast<uint16_t>(mUsed);
        s.daysPerLine = static_cast<uint16_t>(mSpan);
        s.settings = kSettingsCount;
        s.changes = static_cast<uint16_t>(mChanged);
        s.faults = static_cast<uint16_t>(mFaulted);
        s.changesOmitted = static_cast<uint16_t>(mChangesOmitted);
        s.faultsOmitted = static_cast<uint16_t>(mFaultsOmitted);

        ReportStore::Writer out(mStore.flash(), mSlot);
        uint8_t raw[ReportSummary::kBytes];
        s.encode(raw);
        out.put(raw, ReportSummary::kBytes);
        mTotals.encode(raw);
        out.put(raw, DayLine::kBytes);
        mUndated.encode(raw);
        out.put(raw, DayLine::kBytes);

        char text[kNoteSize];
        if (final != nullptr)
        {
            if (!mDiary.readText(*final, text)) return Result::Failed;
            out.put(text, final->length);
        }
        for (uint32_t i = 0; i < pickingCount; ++i)
        {
            const DiaryEntry& e = mDiary.at(pickings[i]);
            put32(raw, e.unixS);
            put16le(raw + 4, e.grams);
            raw[6] = e.flush;
            raw[7] = 0;
            out.put(raw, 8);
        }
        uint32_t previous = mFacts.startUnix;
        for (uint32_t i = 0; i <= kMaxFlush; ++i)
        {
            const Flush& f = flushes[i];
            if (!f.any) continue;
            raw[0] = static_cast<uint8_t>(i);
            raw[1] = 0;
            const bool known = f.first != 0 && previous != 0 && f.first >= previous;
            put16le(raw + 2, known ? (f.first - previous) / 86400 : 0xFFFF);
            put32(raw + 4, f.grams);
            out.put(raw, 8);
            previous = f.first;
        }
        for (uint32_t i = 0; i < noteCount; ++i)
        {
            const DiaryEntry& e = mDiary.at(notes[i]);
            if (!mDiary.readText(e, text)) return Result::Failed;
            put32(raw, e.unixS);
            put16le(raw + 4, e.length);
            put16le(raw + 6, 0);
            out.put(raw, 8);
            out.put(text, e.length);
        }
        for (uint32_t i = 0; i < mUsed; ++i)
        {
            mLines[i].day = static_cast<uint16_t>(i * mSpan + 1);
            mLines[i].encode(raw);
            out.put(raw, DayLine::kBytes);
        }
        for (uint32_t i = 0; i < kSettingsCount; ++i)
        {
            raw[0] = static_cast<uint8_t>(i);
            raw[1] = 0;
            put32(raw + 2, static_cast<uint32_t>(mFacts.settings.*kSettings[i].field));
            out.put(raw, 6);
        }
        for (uint32_t i = 0; i < mChanged; ++i)
        {
            const Change& c = mChanges[i];
            put32(raw, c.unixS);
            raw[4] = c.setting;
            raw[5] = c.source;
            put16le(raw + 6, static_cast<uint16_t>(c.before));
            put16le(raw + 8, static_cast<uint16_t>(c.after));
            out.put(raw, 10);
        }
        for (uint32_t i = 0; i < mFaulted; ++i)
        {
            const FaultSpan& f = mFaults[i];
            put32(raw, f.unixS);
            put32(raw + 4, f.seconds);
            raw[8] = f.fault;
            raw[9] = f.ongoing ? 1 : 0;
            put16le(raw + 10, 0);
            out.put(raw, 12);
        }
        // At least the grow's id, which only goes up: a deleted report's number stays unused.
        const uint32_t next = mStore.newestSeq() + 1;
        const uint32_t seq = next > mFacts.growId ? next : mFacts.growId;
        if (out.length() != s.size() || !out.commit(seq)) return Result::Failed;
        // Read back from flash: only this lets anything be cleared.
        if (!mStore.scan(mSlot) || findReport(mStore, mFacts) != mSlot) return Result::Failed;
        return Result::Done;
    }

    const Diary& mDiary;
    ReportStore& mStore;
    GrowFacts mFacts;
    HistoryReader mSamples;
    EventReader mEvents;
    Phase mPhase = Phase::Free;
    uint32_t mSlot = 0;
    uint32_t mSector = 0;
    DayLine mTotals;
    DayLine mUndated;
    DayLine mLines[kMaxLines];
    uint32_t mUsed = 0;
    uint32_t mSpan = 1;
    Change mChanges[kMaxChanges];
    uint32_t mChanged = 0;
    uint32_t mChangesOmitted = 0;
    FaultSpan mFaults[kMaxFaults];
    uint32_t mFaulted = 0;
    uint32_t mFaultsOmitted = 0;
    Open mOpen[kFaults];
};
