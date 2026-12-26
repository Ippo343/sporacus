#pragma once

// PLAN.md "After a power cut": how long the box was off. From the newest dated record in the
// history, less the time it ran since without knowing the time. So a second cut before the clock
// is back adds to the first, and whatever was once dated is not counted again.

#include <cstdint>

#include "control.h"
#include "history.h"
#include "store.h"

struct PastTime
{
    bool any = false;       // there are records of an earlier boot
    uint32_t unixS = 0;     // end of the newest dated one; 0: none
    uint32_t poweredS = 0;  // run in undated boots since
};

// Of the boots before this one. Reads the whole fine tier: not for the loop.
inline PastTime pastTime(const History& history)
{
    PastTime past;
    HistoryReader reader(history, Tier::Fine);
    HistoryEntry entry;
    uint32_t boot = 0;
    uint32_t endS = 0;
    for (HistoryReader::Step step; (step = reader.next(entry)) != HistoryReader::Step::End;)
    {
        if (step != HistoryReader::Step::Entry || entry.boot >= history.boot()) continue;
        past.any = true;
        const uint32_t end = entry.uptimeS + spec(Tier::Fine).periodS;
        if (entry.unixS != 0)
        {
            past.unixS = entry.unixS + spec(Tier::Fine).periodS;
            past.poweredS = 0;
            boot = 0;
            continue;
        }
        past.poweredS += entry.boot == boot ? end - endS : end;
        boot = entry.boot;
        endS = end;
    }
    return past;
}

// Kept in a Store while the history has a hole that the fast clock left: it records nothing.
class FastMark
{
   public:
    explicit FastMark(Store& store) : mStore(store) {}

    bool load()
    {
        uint8_t value = 0;
        mSet = mStore.read(kKey, &value, 1) == 1 && value != 0;
        return mSet;
    }
    // Before the fast clock's first step.
    bool set() { return write(true); }
    // Every loop off the fast clock: goes once this boot has a record, and a dated one.
    void update(uint32_t unixS, uint32_t uptimeS)
    {
        if (mSet && unixS != 0 && uptimeS >= 2 * spec(Tier::Fine).periodS) write(false);
    }

   private:
    static constexpr char kKey[] = "fast";

    bool write(bool set)
    {
        mSet = set;
        const uint8_t value = set ? 1 : 0;
        return mStore.write(kKey, &value, 1);
    }

    Store& mStore;
    bool mSet = false;
};

class OutageWatch
{
   public:
    // A shorter gap after a restart that kept power is the restart itself.
    static constexpr uint32_t kRestartS = 30;

    // `powerLost`: this start followed a loss of power. `leftFast`: the fast clock ran just
    // before it and recorded nothing, so the history cannot say how long the box was off: after a
    // restart that kept power that gap is no outage, and a lost power stays of unknown length.
    void begin(bool powerLost, Control& control, bool leftFast = false)
    {
        mPowerLost = powerLost;
        mDone = leftFast;
        control.outage = {powerLost ? OutageState::Unknown : OutageState::None, 0};
        control.outage.undatable = powerLost && leftFast;
    }

    // Every loop. `past` is nullptr until the history has been read; unixS 0 while unknown.
    void update(Control& control, const PastTime* past, uint32_t unixS, uint32_t uptimeS)
    {
        if (mDone || past == nullptr) return;
        if (!past->any) control.outage.state = OutageState::None;
        if (!past->any || (past->unixS != 0 && unixS != 0)) mDone = true;
        if (past->any && past->unixS == 0) control.outage.undatable = true;
        if (!past->any || past->unixS == 0 || unixS == 0) return;
        const uint32_t ran = past->unixS + past->poweredS + uptimeS;
        const uint32_t off = unixS > ran ? unixS - ran : 0;
        if (mPowerLost || off > kRestartS)
            control.outage = {OutageState::Known, off};
        else
            control.outage.state = OutageState::None;
    }

   private:
    bool mPowerLost = false;
    bool mDone = false;
};
