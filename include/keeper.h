#pragma once

// What carries over a restart, and each loop's part of it: the crash log, the outage and the saved
// state. Storage (src/) feeds it from the chip, the soak and the simulated app from their own box.

#include <cstdint>

#include "control.h"
#include "crash-log.h"
#include "outage.h"
#include "persistence.h"

class Keeper
{
   public:
    explicit Keeper(Store& store) : persistence(store), mFast(store) {}

    Persistence persistence;

    // Before the first Control::update(). `note` is what a restart that kept power left behind,
    // and is kept up to date from here on; `warm`, `crash` and `powerLost` say why this one
    // happened.
    void begin(Control& control, CrashLog::Note& note, bool warm, bool crash, bool powerLost)
    {
        persistence.restore(control);
        mCrashes.boot(note, warm, crash);
        mNote = &note;
        note = mCrashes.note();
        mOutage.begin(powerLost, control, mFast.load());
    }
    // Before the fast clock's first step (FastMark). False if it could not be saved.
    bool markFast() { return mFast.set(); }

    // Every loop, after Control::update(). `unixS` and `boot` are 0 and `past` nullptr while
    // unknown.
    void update(Control& control, uint32_t uptimeS, uint32_t unixS, uint32_t boot,
                const PastTime* past)
    {
        mCrashes.update(uptimeS);
        *mNote = mCrashes.note();  // first: nothing that may crash comes before it
        control.recentCrashes = mCrashes.recent();
        if (mCrashes.looping())
            control.faults |= Condition::kCrashLoop;
        else
            control.faults &= static_cast<uint8_t>(~Condition::kCrashLoop);
        if (control.fast.on()) return;
        mFast.update(unixS, uptimeS);
        mOutage.update(control, past, unixS, uptimeS);
        persistence.update(
            control, {uptimeS, unixS, boot,
                      past != nullptr && past->unixS != 0 ? past->unixS + past->poweredS : 0});
    }

   private:
    CrashLog mCrashes;
    CrashLog::Note* mNote = nullptr;
    OutageWatch mOutage;
    FastMark mFast;
};
