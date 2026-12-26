#pragma once

// History as the console sees it, and the flash work that takes more than one go: clearing, and
// filling with made-up data for tests.

#include <cstdint>

#include "history.h"

class GrowStore;

class HistoryPort
{
   public:
    virtual ~HistoryPort() = default;
    // Never waits: nullptr while there is no history or it is being written. release() soon after.
    virtual History* acquire() = 0;
    virtual void release() = 0;
    // The diary and reports, between a successful acquire() and release().
    virtual GrowStore* grows() { return nullptr; }
    // Queued, not done; false if they could not be.
    virtual bool clear() = 0;
    virtual bool fill(uint32_t log, uint32_t count, uint32_t uptimeS) = 0;
    // A clear or fill is still under way.
    virtual bool working() = 0;
    virtual uint32_t dropped() = 0;
    virtual uint32_t errors() = 0;
};

// Whoever owns the History calls window() whenever flash may be written.
class HistoryWorker
{
   public:
    static constexpr uint32_t kFillPerWindow = 64;

    explicit HistoryWorker(History& history) : mHistory(history) {}

    void startClear()
    {
        mLeft = 0;
        mHistory.startClear();
    }
    // `log` counts the tiers, then the events.
    void fill(uint32_t log, uint32_t count, uint32_t uptimeS)
    {
        mLog = log;
        mLeft = count;
        mNext = 0;
        mUptimeS = uptimeS;
    }
    bool working() const { return mLeft != 0 || mHistory.clearing(); }

    // At most one erase for the blank sectors, and a few records. True if it erased.
    bool window()
    {
        const bool erased = mHistory.prepare();
        if (mHistory.clearing()) mHistory.clearStep();
        // Not into a log that is still to be cleared.
        for (uint32_t i = 0; i < kFillPerWindow && mLeft != 0 && !mHistory.clearing();
             ++i, --mLeft, ++mNext)
            add();
        return erased;
    }

   private:
    void add()
    {
        if (mLog < kTiers)
        {
            // Made-up periods at the start of this boot.
            const Tier tier = static_cast<Tier>(mLog);
            Sample s;
            s.valid = true;
            s.temperature = s.temperatureMin = s.temperatureMax =
                static_cast<int16_t>(200 + mNext % 50);
            s.humidity = s.humidityMin = s.humidityMax = static_cast<uint16_t>(850 + mNext % 100);
            s.fansS = static_cast<uint16_t>(mNext % 5);
            s.misterS = static_cast<uint16_t>(mNext % 3);
            mHistory.append(tier, mNext * spec(tier).periodS, s);
            return;
        }
        Event e;
        e.uptimeS = mUptimeS;
        e.kind = EventKind::MistPulse;
        e.fake = true;
        e.value = static_cast<uint16_t>(mNext);
        mHistory.append(e);
    }

    History& mHistory;
    uint32_t mLog = 0;
    uint32_t mLeft = 0;
    uint32_t mNext = 0;
    uint32_t mUptimeS = 0;
};
