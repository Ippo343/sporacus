#pragma once

// PLAN.md "Alerts": which faults are on, and which messages about them are still owed. Pure.
//
// A fault raises and clears only after its condition has held for a while, so that a reading
// wobbling around a limit does not flood: temperatures 5 min beyond the limit (the limit itself is
// fine) and 10 min back within it; too dry the dry_time setting and 10 min; the sensor 10 min to
// clear; crashes and damage 1 min. An empty tank clears on "I refilled it", on 10 min of humidity
// back near the target, or after 6 h without suspicion: sensor noise makes the controller's own
// suspicion flap. While a reading is unknown, its faults stay as they are.
//
// Readings that were injected raise faults of their own, which show but send nothing, and leave the
// real ones alone. Without a grow there is only the sensor's banner and that of damaged wiring, and
// no message.
//
// Messages are not stored: each fault remembers what its reader was told, so memory is bounded and
// a long wait for WiFi collapses reminders into one and a fault that came and went into a summary.
// told() is saved, so that a restart does not announce a fault again: it comes back as on, and
// clears by the rules above. What had not been sent is lost with the restart.

#include <cstdint>

#include "climate-settings.h"
#include "event-record.h"
#include "sensor-tracker.h"

// What Control knows of the power cut and the clock.
struct AlertInput
{
    uint32_t nowMs = 0;
    SensorPhase sensor = SensorPhase::Waiting;
    int16_t temperatureTenths = 0;
    uint16_t humidityTenths = 0;
    bool tankSuspected = false;
    uint32_t refills = 0;
    bool grow = false;
    bool crashLoop = false;
    bool damaged = false;        // any saved data, the wiring included
    bool dataDamaged = false;    // settings or the grow
    bool wired = true;           // without wiring no sensor is expected
    bool wiringDamaged = false;  // shown with or without a grow
    bool injected = false;
    bool tankFake = false;
    bool outageKnown = false;
    bool outageUndatable = false;  // the power was lost, and its length can never be known
    uint32_t outageS = 0;
};

struct AlertMessage
{
    enum class Kind : uint8_t
    {
        Start,
        Reminder,
        Cleared,
        Summary,  // came and went before anyone was told
        Outage,
    };

    Kind kind = Kind::Start;
    Fault fault = Fault::SensorFailed;
    bool test = false;
    bool sinceUnknown = false;  // it was already on before a restart
    uint8_t times = 0;          // Summary: how often it came
    uint32_t ageS = 0;          // since it started; Outage: since this start
    uint32_t lastedS = 0;       // Cleared and Summary: until it ended
    bool offKnown = false;      // Outage
    uint32_t offS = 0;
};

class Alerts
{
   public:
    static constexpr uint32_t kReminderMs = 3600000;
    static constexpr uint32_t kTemperatureRaiseMs = 300000;
    static constexpr uint32_t kClearMs = 600000;
    static constexpr uint32_t kTankClearMs = 6 * 3600000;
    static constexpr uint32_t kConditionClearMs = 60000;
    static constexpr uint32_t kOutageS = 120;  // longer is worth a message

    struct Reading
    {
        bool any = false;
        int16_t temperatureTenths = 0;
        uint16_t humidityTenths = 0;
    };

    void update(const AlertInput& in, const ClimateSettings& s)
    {
        const uint32_t delta = mStarted ? in.nowMs - mLastMs : 0;
        mLastMs = in.nowMs;
        mStarted = true;
        mNowMs += delta;
        mSensor = in.sensor;
        mGrow = in.grow;
        mInjected = in.injected;
        mWiringDamaged = in.wiringDamaged;
        mWiringMissing = !in.wired && in.grow;
        mDataDamaged = in.dataDamaged;
        if (in.sensor == SensorPhase::Ok)
        {
            Reading& reading = in.injected ? mInjectedReading : mReading;
            reading = {true, in.temperatureTenths, in.humidityTenths};
        }

        // A sensor failure left by an injected one is as fake as it, until the sensor has had the
        // time to answer.
        if (in.injected) mSinceInjectedMs = 0;
        add(mSinceInjectedMs, delta);
        mSensorFake = in.injected || (mSensorFake && in.sensor != SensorPhase::Ok &&
                                      mSinceInjectedMs < s.settle * 1000U + kConditionClearMs);

        const bool refilled = in.refills != mRefills;
        mRefills = in.refills;

        for (uint32_t i = 0; i < kFaultCount; ++i)
        {
            const Fault fault = static_cast<Fault>(i);
            const bool without = fault == Fault::SensorFailed ||
                                 (fault == Fault::StorageDamaged && in.wiringDamaged);
            if ((!in.grow && !without) || (!in.wired && fault == Fault::SensorFailed))
            {
                mReal[i] = mFake[i] = Slot();
                continue;
            }
            const bool fake = fault == Fault::SensorFailed ? mSensorFake
                              : fault == Fault::TankEmpty  ? in.injected || in.tankFake
                              : fault <= Fault::TooDry     ? in.injected
                                                           : false;
            if (!fake) mFake[i] = Slot();  // else the real one waits
            step(fake ? mFake[i] : mReal[i], fault, in, s, delta);
            if (fault == Fault::TankEmpty && refilled && !in.tankSuspected)
                clear(fake ? mFake[i] : mReal[i]);
        }
        if (!in.grow)
        {
            Slot& sensor = mReal[static_cast<uint8_t>(Fault::SensorFailed)];
            sensor.told = sensor.remind = false;
            sensor.times = 0;
            mOutageOwed = false;
        }

        if (mTestLeftMs > 0)
        {
            mTestLeftMs = delta < mTestLeftMs ? mTestLeftMs - delta : 0;
            if (mTestLeftMs == 0) clear(mTest);
        }
        // A test gives way to the real thing.
        if (mTest.active && mReal[static_cast<uint8_t>(mTestFault)].active)
        {
            mTest = Slot();
            mTestLeftMs = 0;
        }
        for (Slot& slot : mReal) remind(slot);
        remind(mTest);

        if (mOutageDone || !(in.outageKnown || in.outageUndatable)) return;
        mOutageDone = true;
        mOutageOwed = in.grow && (in.outageUndatable || in.outageS > kOutageS);
        mOutageKnown = in.outageKnown;
        mOutageS = in.outageS;
    }

    bool active(Fault fault) const
    {
        const uint8_t i = static_cast<uint8_t>(fault);
        return mReal[i].active || mFake[i].active || testing(fault);
    }
    // Not to be taken for real: from injected readings, or a test.
    bool fake(Fault fault) const
    {
        return active(fault) && !mReal[static_cast<uint8_t>(fault)].active;
    }
    bool wiringDamaged() const { return mWiringDamaged; }
    // A grow is on and there is no wiring to run it by.
    bool wiringMissing() const { return mWiringMissing; }
    bool dataDamaged() const { return mDataDamaged; }
    bool testing(Fault fault) const { return mTest.active && mTestFault == fault; }
    // False if it was on already before the last restart, so since when is not known.
    bool sinceS(Fault fault, uint32_t& seconds) const
    {
        const uint8_t i = static_cast<uint8_t>(fault);
        const Slot& slot = mReal[i].active ? mReal[i] : mFake[i].active ? mFake[i] : mTest;
        seconds = age(slot.startMs);
        return !slot.restored;
    }

    // The condition of an active fault is over and only the clearing time still runs. `leftS` is
    // what remains of it, or 0 if that cannot be told.
    bool clearing(Fault fault, uint32_t& leftS) const
    {
        const uint8_t i = static_cast<uint8_t>(fault);
        const bool real = mReal[i].active;
        const Slot& slot = real ? mReal[i] : mFake[i];
        leftS = 0;
        if (!slot.active || !slot.good || (!real && testing(fault))) return false;
        // A real one waits while its readings are injected, and the tank's time hangs on whether
        // the humidity stays up.
        const bool waits = real && (fault == Fault::SensorFailed ? mSensorFake
                                    : fault <= Fault::TooDry     ? mInjected
                                                                 : false);
        if (fault != Fault::TankEmpty && !waits)
            leftS = (clearMs(fault) - slot.goodMs + 999) / 1000;
        return true;
    }
    // The last good reading is of now.
    bool current(bool injected = false) const
    {
        return mSensor == SensorPhase::Ok && mInjected == injected;
    }

    // A fault that is only a test, with messages marked as such. False: it is on for real, or
    // another test's messages are still on.
    bool startTest(Fault fault, uint32_t durationMs)
    {
        if (mReal[static_cast<uint8_t>(fault)].active || (mTest.active && mTestFault != fault))
            return false;
        if (!mTest.active) mTest = Slot();
        mTestFault = fault;
        mTestLeftMs = durationMs;
        if (!mTest.active) raise(mTest);
        return true;
    }
    void stopTest()
    {
        mTestLeftMs = 0;
        if (mTest.active) clear(mTest);
    }

    // There is a new reader: everything still on is news to it.
    void forget()
    {
        for (Slot& slot : mReal) slot.told = slot.remind = false;
        mTest.told = mTest.remind = false;
    }

    // What the reader has been told is on, to be saved and given back at the next start.
    uint8_t told() const
    {
        uint8_t mask = 0;
        for (uint32_t i = 0; i < kFaultCount; ++i)
            if (mReal[i].told) mask = static_cast<uint8_t>(mask | (1U << i));
        return mask;
    }
    void restore(uint8_t mask)
    {
        for (uint32_t i = 0; i < kFaultCount; ++i)
            if ((mask & (1U << i)) != 0) mReal[i].active = mReal[i].told = mReal[i].restored = true;
    }

    // The messages owed, one at a time: index 0 to kOwedSlots - 1.
    static constexpr uint32_t kOwedSlots = kFaultCount + 2;
    bool owed(uint32_t index, AlertMessage& m) const
    {
        m = AlertMessage();
        if (index == 0)
        {
            m.kind = AlertMessage::Kind::Outage;
            m.offKnown = mOutageKnown;
            m.offS = mOutageS;
            m.ageS = age(0);
            return mOutageOwed;
        }
        const bool test = index == 1;
        const Fault fault = test ? mTestFault : static_cast<Fault>(index - 2);
        const Slot& slot = test ? mTest : mReal[index - 2];
        if (!test && !mGrow) return false;
        m.fault = fault;
        m.test = test;
        m.sinceUnknown = slot.restored;
        m.times = slot.times;
        m.ageS = age(slot.startMs);
        if (slot.active)
        {
            m.kind = slot.told ? AlertMessage::Kind::Reminder : AlertMessage::Kind::Start;
            // A reading that is not there, or not real, says nothing about "still".
            const bool blind = fault >= Fault::TooCold && fault <= Fault::TooDry &&
                               (mSensor != SensorPhase::Ok || mInjected) && !test;
            uint32_t leftS;
            // One that is only clearing is soon fine again, or bad again.
            return !slot.told || (slot.remind && !blind && (test || !clearing(fault, leftS)));
        }
        m.kind = slot.told ? AlertMessage::Kind::Cleared : AlertMessage::Kind::Summary;
        m.lastedS = static_cast<uint32_t>((slot.endMs - slot.startMs) / 1000);
        return slot.told || slot.times > 0;
    }
    bool next(AlertMessage& m) const
    {
        for (uint32_t i = 0; i < kOwedSlots; ++i)
            if (owed(i, m)) return true;
        return false;
    }
    // `m` has reached its reader. What happened meanwhile is still owed.
    void sent(const AlertMessage& m)
    {
        if (m.kind == AlertMessage::Kind::Outage)
        {
            mOutageOwed = false;
            return;
        }
        Slot& slot = m.test ? mTest : mReal[static_cast<uint8_t>(m.fault)];
        switch (m.kind)
        {
            case AlertMessage::Kind::Start:
                slot.told = true;
                slot.times = 0;
                slot.remindMs = mNowMs;
                break;
            case AlertMessage::Kind::Reminder:
                slot.remind = false;
                slot.remindMs = mNowMs;
                break;
            case AlertMessage::Kind::Cleared:
            case AlertMessage::Kind::Summary:
                slot.told = false;
                slot.times = 0;
                if (slot.active)  // back on meanwhile
                {
                    slot.startMs = slot.raisedMs;
                    slot.times = 1;
                    slot.restored = false;
                }
                break;
            case AlertMessage::Kind::Outage:
                break;
        }
    }

    // The last good real one, or the last injected one.
    const Reading& reading(bool injected = false) const
    {
        return injected ? mInjectedReading : mReading;
    }

   private:
    struct Slot
    {
        bool active = false;
        bool told = false;  // the reader believes it is on
        bool remind = false;
        bool restored = false;
        bool good = false;  // the condition was over when last known
        uint8_t times = 0;  // raised since the reader was last told
        uint32_t badMs = 0;
        uint32_t goodMs = 0;
        uint32_t humidMs = 0;
        uint64_t startMs = 0;
        uint64_t raisedMs = 0;
        uint64_t endMs = 0;
        uint64_t remindMs = 0;
    };

    enum class Sign : uint8_t
    {
        Bad,
        Good,
        Unsure,   // brief: what was counted stays
        Unknown,  // no telling: what was counted is void
    };

    static void add(uint32_t& timer, uint32_t delta)
    {
        timer = delta > UINT32_MAX - timer ? UINT32_MAX : timer + delta;
    }
    uint32_t age(uint64_t sinceMs) const
    {
        return static_cast<uint32_t>((mNowMs - sinceMs) / 1000);
    }

    static Sign signOf(Fault fault, const AlertInput& in, const ClimateSettings& s)
    {
        const auto when = [](bool bad) { return bad ? Sign::Bad : Sign::Good; };
        const bool ok = in.sensor == SensorPhase::Ok;
        const Sign none = in.sensor == SensorPhase::Holding ? Sign::Unsure : Sign::Unknown;
        switch (fault)
        {
            case Fault::SensorFailed:
                return ok ? Sign::Good : in.sensor == SensorPhase::Gone ? Sign::Bad : Sign::Unsure;
            case Fault::TankEmpty:
                // Without a sensor, no suspicion is no news.
                return !in.tankSuspected &&
                               (in.sensor == SensorPhase::Gone || in.sensor == SensorPhase::Waiting)
                           ? Sign::Unsure
                           : when(in.tankSuspected);
            case Fault::TooCold:
                return ok ? when(in.temperatureTenths < s.coldLimit) : none;
            case Fault::TooHot:
                return ok ? when(in.temperatureTenths > s.hotLimit) : none;
            case Fault::TooDry:
                return ok ? when(in.humidityTenths < s.dryLimit) : none;
            case Fault::CrashLoop:
                return when(in.crashLoop);
            case Fault::StorageDamaged:
                break;
        }
        return when(in.damaged);
    }

    static uint32_t clearMs(Fault fault)
    {
        if (fault == Fault::TankEmpty) return kTankClearMs;
        return fault >= Fault::CrashLoop ? kConditionClearMs : kClearMs;
    }

    void step(Slot& slot, Fault fault, const AlertInput& in, const ClimateSettings& s,
              uint32_t delta)
    {
        uint32_t raiseMs = 0;
        if (fault == Fault::TooCold || fault == Fault::TooHot) raiseMs = kTemperatureRaiseMs;
        if (fault == Fault::TooDry) raiseMs = s.dryTime * 1000U;
        switch (signOf(fault, in, s))
        {
            case Sign::Bad:
                slot.good = false;
                slot.goodMs = slot.humidMs = 0;
                add(slot.badMs, delta);
                if (!slot.active && slot.badMs >= raiseMs) raise(slot);
                break;
            case Sign::Good:
            {
                slot.good = true;
                slot.badMs = 0;
                add(slot.goodMs, delta);
                const bool humid = fault == Fault::TankEmpty && in.sensor == SensorPhase::Ok &&
                                   in.humidityTenths >= s.dryBelow;
                if (humid)
                    add(slot.humidMs, delta);
                else
                    slot.humidMs = 0;
                if (slot.active && (slot.goodMs >= clearMs(fault) || slot.humidMs >= kClearMs))
                    clear(slot);
                break;
            }
            case Sign::Unknown:
                slot.good = false;
                slot.badMs = slot.goodMs = 0;
                break;
            case Sign::Unsure:
                break;
        }
    }

    void raise(Slot& slot)
    {
        if (!slot.told)
        {
            if (slot.times == 0) slot.startMs = mNowMs;
            if (slot.times < UINT8_MAX) ++slot.times;
            slot.restored = false;
        }
        slot.active = true;
        slot.raisedMs = mNowMs;
        slot.remind = false;
        slot.remindMs = mNowMs;
    }
    void clear(Slot& slot)
    {
        if (!slot.active) return;
        slot.active = slot.remind = false;
        slot.endMs = mNowMs;
    }
    void remind(Slot& slot) const
    {
        if (slot.active && slot.told && mNowMs - slot.remindMs >= kReminderMs) slot.remind = true;
    }

    Slot mReal[kFaultCount];
    Slot mFake[kFaultCount];  // from injected readings: shown, never told
    Slot mTest;
    Fault mTestFault = Fault::SensorFailed;
    uint32_t mTestLeftMs = 0;
    bool mStarted = false;
    uint32_t mLastMs = 0;
    uint64_t mNowMs = 0;
    SensorPhase mSensor = SensorPhase::Waiting;
    bool mGrow = false;
    bool mWiringDamaged = false;
    bool mWiringMissing = false;
    bool mDataDamaged = false;
    bool mSensorFake = false;
    uint32_t mSinceInjectedMs = UINT32_MAX;
    uint32_t mRefills = 0;
    bool mInjected = false;
    Reading mReading;
    Reading mInjectedReading;
    bool mOutageDone = false;
    bool mOutageOwed = false;
    bool mOutageKnown = false;
    uint32_t mOutageS = 0;
};
