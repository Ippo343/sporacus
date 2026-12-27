#pragma once

// Starting, abandoning and finishing a grow (docs/console-grow.md). Finishing is saved in the
// grow's state as it goes, and resumed after a power cut:
//
//   1 report  write the harvest report and read it back
//   2 clear   only with that report there: history, events, diary, the eleventh report
//   0         the grow is gone
//
// Nothing of a stage starts before the stage is saved. Misting and fans stop as finishing begins.
// If the report cannot be written, finishing is given up and the grow goes on. So it is after
// kNoHistoryS without a history, except that at stage 2 the report is safe: the grow ends.

#include <cstdint>
#include <cstring>

#include "grow-store.h"
#include "persistence.h"

class GrowLifecycle
{
   public:
    struct Now
    {
        uint32_t uptimeS = 0;
        uint32_t unixS = 0;  // 0 while unknown
        uint32_t boot = 0;   // the history's; 0 while unknown
    };

    GrowLifecycle(Control& control, Persistence& persistence, HistoryPort& port)
        : mControl(control), mPersistence(persistence), mPort(port)
    {
    }

    // Far beyond the slowest mount: the history task opens it within seconds.
    static constexpr uint32_t kNoHistoryS = 300;

    // All return why not, or nullptr.
    const char* start(const char* name)
    {
        if (finishing()) return kFinishing;
        if (mControl.grow) return "a grow is already on";
        if (!mControl.wired) return kNotWired;
        const size_t length = std::strlen(name);
        if (length >= kGrowNameSize || !validText(name)) return "name must be 1 to 32 characters";
        mControl.faults &= static_cast<uint8_t>(~Condition::kGrowDamaged);  // somebody has said
        mControl.growInfo = GrowInfo();
        std::memcpy(mControl.growInfo.name, name, length);
        mPersistence.reserved.finishStage = 0;
        mControl.grow = true;
        mControl.forgetTank();
        mPersistence.reserved.staleDiary = 1;
        mError = nullptr;
        return nullptr;
    }

    // Ends the grow without a report, throwing its diary away.
    const char* stop(bool confirmed)
    {
        if (finishing()) return kFinishing;
        if (mControl.grow && !confirmed && mEntries != 0)
            return mEntries == kNotRead
                       ? "diary not read yet: try again, or grow stop yes"
                       : "the grow has a diary: grow finish, or grow stop yes to abandon it";
        mControl.faults &= static_cast<uint8_t>(~Condition::kGrowDamaged);
        if (mControl.grow) mPersistence.reserved.staleDiary = 1;
        mControl.grow = false;
        mControl.growInfo = GrowInfo();
        return nullptr;
    }

    // `replace`: with 10 reports kept, the oldest may go.
    const char* finish(const char* note, bool replace, const Now& now)
    {
        if (finishing()) return kFinishing;
        if (!mControl.grow) return "no grow is on";
        if (now.boot == 0 || mControl.growInfo.id == 0 || clearPending())
            return "not ready yet, try again";
        const char* error = withStore(
            [&](GrowStore& store) -> const char*
            {
                if (!store.diaryIdle() || store.job() != GrowStore::Job::None)
                    return "history is busy, try again";
                if (store.reports().count() >= kMaxReports && !replace)
                    return "10 reports are kept and the oldest would go: grow finish replace";
                if (note[0] == '\0') return nullptr;
                DiaryOp op;
                op.type = DiaryType::FinalNote;
                if (std::strlen(note) >= kNoteSize) return "text too long (240 bytes)";
                std::strcpy(op.text, note);
                op.boot = now.boot;
                op.uptimeS = now.uptimeS;
                return store.edit(op);
            });
        if (error != nullptr) return error;
        mError = nullptr;
        mPending = true;
        mHasNote = note[0] != '\0';
        mEnd = now;
        mControl.finishing = true;
        return nullptr;
    }

    // Every loop, after Persistence::update().
    void update(uint32_t uptimeS)
    {
        if (mControl.fast.on()) return;
        Persistence::Reserved& saved = mPersistence.reserved;
        bool reached = false;
        withStore(
            [&](GrowStore& store) -> const char*
            {
                reached = store.mounted();
                // Only once the start or the abandoning is saved, and asked again after a cut.
                if (mUnsaved && mPersistence.stored(mControl)) mUnsaved = false;
                if (saved.staleDiary != 0 && mPersistence.stored(mControl))
                {
                    if (!mClearing)
                    {
                        store.clearDiary();
                        mClearing = true;
                    }
                    else if (store.diaryIdle())
                        // Edits wait until this is saved: a cut would clear again.
                        saved.staleDiary = 0, mClearing = false, mUnsaved = true;
                }
                mEntries = !store.mounted() ? kNotRead
                                            : store.diary().count() + (store.diaryIdle() ? 0 : 1);
                if (mPending && store.diaryIdle())
                {
                    mPending = false;
                    if (mHasNote && store.editError() != nullptr)
                    {
                        mError = store.editError();
                        mControl.finishing = false;
                    }
                    else
                    {
                        saved.finishStage = kReport;
                        saved.endBoot = mEnd.boot;
                        saved.endUptimeS = mEnd.uptimeS;
                        saved.endUnix = mEnd.unixS;
                    }
                }
                if (saved.finishStage != 0 && mControl.grow && mPersistence.stored(mControl))
                    advance(store);
                return nullptr;
            });
        if (reached || !finishing())
            mLost = false;
        else if (!mLost)
            mLost = true, mLostS = uptimeS;
        else if (uptimeS - mLostS >= kNoHistoryS)
            giveUp();
    }

    bool finishing() const
    {
        return mPending || (mControl.grow && mPersistence.reserved.finishStage != 0);
    }
    uint8_t stage() const { return mPending ? 0 : mPersistence.reserved.finishStage; }
    // What it is doing, while finishing.
    const char* step() const { return mStep; }
    // Why the last finishing was given up, or nullptr.
    const char* error() const { return mError; }
    // Diary entries, or kNotRead.
    static constexpr uint32_t kNotRead = UINT32_MAX;
    uint32_t entries() const { return mEntries; }
    bool clearPending() const { return mUnsaved || mPersistence.reserved.staleDiary != 0; }

    // Runs `f(store)` if the history can be had at once; else says why.
    template <typename F>
    const char* withStore(F&& f)
    {
        History* const history = mPort.acquire();
        GrowStore* const store = history == nullptr ? nullptr : mPort.grows();
        const char* result =
            store == nullptr ? "history is busy or unavailable, try again" : f(*store);
        if (history != nullptr) mPort.release();
        return result;
    }

   private:
    static constexpr uint8_t kReport = 1;
    static constexpr uint8_t kClear = 2;
    static constexpr const char* kFinishing = "the grow is being finished";

    void advance(GrowStore& store)
    {
        Persistence::Reserved& saved = mPersistence.reserved;
        const GrowStore::Job job =
            saved.finishStage == kReport ? GrowStore::Job::Report : GrowStore::Job::Clear;
        if (store.job() != job)
        {
            if (store.job() == GrowStore::Job::None) store.start(job, facts());
            return;
        }
        mStep = store.phase();
        const GrowStore::Result result = store.take(job);
        if (result == GrowStore::Result::None) return;
        const bool done = result == GrowStore::Result::Done;
        if (job == GrowStore::Job::Report)
        {
            saved.finishStage = done ? kClear : 0;
            if (done) return;
            mControl.finishing = false;
            mError = "could not write the report, the grow goes on";
            return;
        }
        if (!done)
        {
            saved.finishStage = kReport;
            return;
        }
        end();
    }

    void end()
    {
        mPersistence.reserved.finishStage = 0;
        mControl.finishing = false;
        mControl.grow = false;
        mControl.growInfo = GrowInfo();
    }

    // Finishing cannot go on without a history.
    void giveUp()
    {
        mPending = false;
        if (mPersistence.reserved.finishStage == kClear)
        {
            mPersistence.reserved.staleDiary = 1;  // emptied once there is a history again
            end();
            return;
        }
        mPersistence.reserved.finishStage = 0;
        mControl.finishing = false;
        mError = "the history cannot be opened, the grow goes on";
    }

    GrowFacts facts() const
    {
        const GrowInfo& grow = mControl.growInfo;
        const Persistence::Reserved& saved = mPersistence.reserved;
        GrowFacts f;
        f.growId = grow.id;
        f.startBoot = grow.startBoot;
        f.startUptimeS = grow.startUptimeS;
        f.startUnix = grow.startUnix;
        f.startApprox = grow.startApprox;
        f.endBoot = saved.endBoot;
        f.endUptimeS = saved.endUptimeS;
        f.endUnix = saved.endUnix;
        std::memcpy(f.name, grow.name, sizeof(f.name));
        f.settings = mControl.settings;
        return f;
    }

    Control& mControl;
    Persistence& mPersistence;
    HistoryPort& mPort;
    bool mClearing = false;
    bool mUnsaved = false;  // that the diary is emptied
    bool mPending = false;
    bool mHasNote = false;
    bool mLost = false;  // no history, while finishing
    uint32_t mLostS = 0;
    Now mEnd;
    uint32_t mEntries = kNotRead;
    const char* mStep = "waiting";
    const char* mError = nullptr;
};
