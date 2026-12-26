#pragma once

// The diary and the harvest reports, and the flash work on them: done a little at each window(),
// whoever owns the History. Everyone else asks, under the same lock as for the History.

#include <cstdint>
#include <new>

#include "history-port.h"
#include "report-builder.h"

class GrowStore
{
   public:
    enum class Result : uint8_t
    {
        None,
        Done,
        Failed,
    };
    enum class Job : uint8_t
    {
        None,
        Report,
        Clear,
    };

    GrowStore(Flash& flash, History& history, HistoryWorker& worker)
        : mHistory(history), mWorker(worker), mDiary(flash), mReports(flash)
    {
    }
    ~GrowStore() { delete mBuilder; }

    bool mounted() const { return mMounted; }
    const Diary& diary() const { return mDiary; }
    const ReportStore& reports() const { return mReports; }

    // Queues a change to the diary. Returns why not.
    const char* edit(const DiaryOp& op)
    {
        if (mJob != Job::None) return "the grow is being finished";
        if (!diaryIdle()) return "diary is busy, try again";
        const char* error = mDiary.check(op);
        if (error != nullptr) return error;
        mOp = op;
        mEditing = true;
        mEditError = nullptr;
        return nullptr;
    }
    bool diaryIdle() const { return mMounted && !mEditing && !mClearDiary; }
    // Why the last queued change failed after all.
    const char* editError() const { return mEditError; }
    // Empties the diary, for a grow that starts or is abandoned.
    void clearDiary() { mClearDiary = true; }
    void clockKnown(uint32_t boot, uint32_t offset)
    {
        mClockBoot = boot;
        mClockOffset = offset;
    }

    // Deletes report `seq`. Returns why not.
    const char* remove(uint32_t seq)
    {
        if (!mMounted || mRemove != 0 || mJob != Job::None) return "reports are busy, try again";
        if (mReports.find(seq) == kUnknown) return "no such report";
        mRemove = seq;
        return nullptr;
    }

    // The two halves of finishing a grow. Ask for one while job() is None, then take() its end.
    void start(Job job, const GrowFacts& facts)
    {
        mJob = job;
        mFacts = facts;
        mResult = Result::None;
        mCleared = false;
    }
    Job job() const { return mJob; }
    Result take(Job job)
    {
        if (mJob != job || mResult == Result::None) return Result::None;
        const Result result = mResult;
        mJob = Job::None;
        return result;
    }
    const char* phase() const
    {
        return mJob == Job::Clear    ? "clearing"
               : mBuilder != nullptr ? mBuilder->phase()
                                     : "waiting";
    }

    // `erased`: something else has already erased a sector in this window.
    void window(bool erased)
    {
        if (!mMounted)
        {
            mDiary.mount();
            mReports.mount();
            mTrim = mReports.count() > kMaxReports;
            mMounted = true;
            return;
        }
        if (!erased) erased = mDiary.prepare();
        // Eleven at mount: a grow ended, or was cut off, before the oldest went.
        if (mTrim && !erased)
        {
            mTrim = false;
            if (mReports.count() > kMaxReports) erased = true, mReports.erase(mReports.next(0));
        }
        if (mClearDiary && mDiary.clear()) mClearDiary = false;
        if (mEditing && !mClearDiary) apply();
        if (mClockOffset != 0 && mDiary.clockKnown(mClockBoot, mClockOffset)) mClockOffset = 0;
        if (mRemove != 0 && !erased)
        {
            const uint32_t slot = mReports.find(mRemove);
            if (slot != kUnknown) mReports.erase(slot);
            mRemove = 0;
            erased = true;
        }
        if (mResult != Result::None || mEditing || (mClearDiary && !mDiary.stuck())) return;
        if (mJob == Job::Report) report(erased);
        if (mJob == Job::Clear) clear(erased);
    }

   private:
    void apply()
    {
        const uint32_t offset = mOp.boot == mHistory.boot() ? mHistory.offset() : 0;
        DiaryEntry added;
        mEditError = mDiary.apply(mOp, offset, &added);
        mEditing = false;
        if (mEditError != nullptr || mOp.kind != DiaryOp::Kind::Add) return;
        if (added.type != DiaryType::Picking && added.type != DiaryType::Note) return;
        Event event;
        event.uptimeS = mOp.uptimeS;
        event.kind = added.type == DiaryType::Picking ? EventKind::Harvest : EventKind::Note;
        event.code = added.flush;
        event.value = added.grams;
        mHistory.append(event);
    }

    void report(bool erased)
    {
        if (mBuilder == nullptr)
            mBuilder = new (std::nothrow) ReportBuilder(mHistory, mDiary, mReports, mFacts);
        const ReportBuilder::Result result =
            mBuilder == nullptr ? ReportBuilder::Result::Failed : mBuilder->step(erased);
        if (result == ReportBuilder::Result::Running) return;
        delete mBuilder;
        mBuilder = nullptr;
        mResult = result == ReportBuilder::Result::Done ? Result::Done : Result::Failed;
    }

    // Only with the report of this finish there and sound.
    void clear(bool erased)
    {
        const uint32_t slot = findReport(mReports, mFacts);
        if (slot == kUnknown || !mReports.scan(slot))
        {
            mResult = Result::Failed;
            return;
        }
        if (!mCleared)
        {
            mCleared = true;
            mWorker.startClear();
            mClearDiary = true;
            return;
        }
        // The oldest makes way, now that the new one is safe.
        if (mReports.count() > kMaxReports)
        {
            if (!erased) mReports.erase(mReports.next(0));
            return;
        }
        // A log that cannot be cleared keeps its old records; the grow still ends.
        if (!mWorker.working() || mHistory.clearStuck()) mResult = Result::Done;
    }

    History& mHistory;
    HistoryWorker& mWorker;
    Diary mDiary;
    ReportStore mReports;
    ReportBuilder* mBuilder = nullptr;
    GrowFacts mFacts;
    Job mJob = Job::None;
    Result mResult = Result::None;
    bool mCleared = false;
    DiaryOp mOp;
    bool mMounted = false;
    bool mTrim = false;
    bool mEditing = false;
    bool mClearDiary = false;
    const char* mEditError = nullptr;
    uint32_t mClockBoot = 0;
    uint32_t mClockOffset = 0;
    uint32_t mRemove = 0;
};
