#pragma once

// Turns what Control did into events: relay runs as they end, and changes of overrides, faults,
// settings and the grow. While a fake sensor is injected, everything is marked fake.

#include <cstdint>

#include "control.h"
#include "event-record.h"

class EventRecorder
{
   public:
    // Call every loop, after Control::update(), with a 64-bit uptime whose low half is its
    // millis(). `emit(event)` receives each event, in the order they happen.
    template <typename Emit>
    void update(uint64_t uptimeMs, const Control& control, Emit&& emit)
    {
        if (control.fast.on()) return;
        const uint32_t nowMs = static_cast<uint32_t>(uptimeMs);
        const ClimateDecision& d = control.decision();
        const GuardResult& out = control.outputs();
        const bool fake = control.sensor.injected();
        const auto send = [&](EventKind kind, uint8_t code, uint16_t value, bool isFake)
        {
            Event event;
            event.uptimeS = static_cast<uint32_t>(uptimeMs / 1000);
            event.kind = kind;
            event.fake = isFake;
            event.code = code;
            event.value = value;
            emit(event);
        };

        if (mStarted) { changes(control, uptimeMs, fake, send, emit); }
        else
        {
            // What is already so at the first call is not news.
            mSettings = control.settings;
            mGrow = control.grow;
            mRefills = control.refills();
            mAuthorSeq = control.author.seq;
            // Nor is an alert from before a restart.
            for (const Fault fault : {Fault::TooCold, Fault::TooHot, Fault::TooDry})
                if (control.alerts.active(fault))
                    mFaults = static_cast<uint8_t>(mFaults | (1 << static_cast<uint8_t>(fault)));
        }
        mStarted = true;

        const bool cut = control.outage.state == OutageState::Known;
        if (cut && !mOutageSent)
        {
            const uint32_t seconds = control.outage.seconds;
            const bool minutes = seconds > UINT16_MAX;
            const uint32_t value = minutes ? (seconds + 30) / 60 : seconds;
            send(EventKind::Outage, minutes ? kOutageMinutes : 0,
                 static_cast<uint16_t>(value < UINT16_MAX ? value : UINT16_MAX), false);
        }
        mOutageSent = cut;

        override_(Output::Fans, control.fansOverride.state(nowMs), uptimeMs, fake, send);
        override_(Output::Mister, control.misterOverride.state(nowMs), uptimeMs, fake, send);

        // A run is split when its reason changes; the guard may hold the fans on after it has gone.
        const bool consoleFans = !d.fans && control.fans.running();
        const bool newReason = (d.fans && static_cast<uint8_t>(d.fanReason) != mFans.code) ||
                               (consoleFans && mFans.code != 0);
        run(mFans, EventKind::FanRun, out.fans, newReason,
            d.fans ? static_cast<uint8_t>(d.fanReason) : 0, uptimeMs, fake, send);
        const bool consoleMist = !d.mister && control.mister.running();
        const bool newMist = (d.mister && static_cast<uint8_t>(d.misterReason) != mMister.code) ||
                             (consoleMist && mMister.code != 0);
        run(mMister, EventKind::MistPulse, out.mister, newMist,
            d.mister ? static_cast<uint8_t>(d.misterReason) : 0, uptimeMs, fake, send);

        const Alerts& alerts = control.alerts;
        // A test fault, unless the thing itself is so.
        const auto held = [&](Fault fault, bool real, bool isFake, uint16_t value = 0)
        {
            const bool test = !real && alerts.testing(fault);
            setFault(fault, real || test, isFake || test, value, send);
        };
        // An injected failure's tail is as fake as it.
        uint16_t blind = 0;
        if (d.sensor == SensorPhase::Gone && control.grow)
        {
            const uint32_t minutes = (d.fallbackEveryMs + 30000) / 60000;
            blind = static_cast<uint16_t>(
                (minutes > 0 ? minutes : 1) |
                (d.fallbackSource != FallbackSource::Timer ? kEventLearned : 0));
        }
        held(Fault::SensorFailed, d.sensor == SensorPhase::Gone,
             fake || (d.sensor == SensorPhase::Gone && alerts.fake(Fault::SensorFailed)), blind);
        // Misting counted against the tank on fake readings stays fake until the count is gone.
        mTankFake = fake || (mTankFake && (d.streakPulses > 0 || d.tankSuspected));
        held(Fault::TankEmpty, d.tankSuspected, mTankFake || fake);
        for (const Fault fault : {Fault::TooCold, Fault::TooHot, Fault::TooDry})
            setFault(fault, alerts.active(fault), alerts.fake(fault), 0, send);
        held(Fault::CrashLoop, (control.faults & Condition::kCrashLoop) != 0, false);
        held(Fault::StorageDamaged, (control.faults & Condition::kDamaged) != 0, false);
    }

   private:
    struct Run
    {
        bool on = false;
        bool fake = false;
        uint8_t code = 0;
        uint64_t sinceMs = 0;
    };

    struct Held
    {
        Override mode = Override::Auto;
        uint64_t endMs = 0;
    };

    template <typename Send, typename Emit>
    void changes(const Control& control, uint64_t uptimeMs, bool fake, Send& send, Emit& emit)
    {
        for (uint32_t i = 0; i < sizeof(kSettings) / sizeof(*kSettings); ++i)
        {
            const int32_t value = control.settings.*kSettings[i].field;
            if (value == mSettings.*kSettings[i].field) continue;
            Event event;
            event.uptimeS = static_cast<uint32_t>(uptimeMs / 1000);
            event.kind = EventKind::Setting;
            event.fake = fake;
            event.code = static_cast<uint8_t>(i);
            event.before = static_cast<int16_t>(mSettings.*kSettings[i].field);
            event.after = static_cast<int16_t>(value);
            const Author& by = control.author;
            if (by.seq != mAuthorSeq && (by.all || (by.setting == i && by.value == value)))
            {
                event.source = by.source;
                std::memcpy(event.who, by.who, sizeof(event.who));
            }
            mSettings.*kSettings[i].field = value;
            emit(event);
        }
        mAuthorSeq = control.author.seq;
        if (control.grow != mGrow)
            send(control.grow ? EventKind::GrowStarted : EventKind::GrowFinished, 0, 0, fake);
        mGrow = control.grow;
        if (control.refills() != mRefills) send(EventKind::Refilled, 0, 0, fake);
        mRefills = control.refills();
    }

    template <typename Send>
    void override_(Output output, const ManualOverride& state, uint64_t uptimeMs, bool fake,
                   Send& send)
    {
        Held& held = mHeld[static_cast<uint8_t>(output)];
        const uint64_t endMs = uptimeMs + state.leftMs;
        const uint8_t code = static_cast<uint8_t>(output);
        if (state.mode == Override::Auto)
        {
            if (held.mode != Override::Auto) send(EventKind::OverrideEnded, code, 0, fake);
        }
        // The end only moves when it is set again.
        else if (state.mode != held.mode || endMs > held.endMs + 1000 || held.endMs > endMs + 1000)
        {
            const uint8_t on = state.mode == Override::On ? kOverrideOn : 0;
            send(EventKind::OverrideSet, static_cast<uint8_t>(code | on),
                 static_cast<uint16_t>((state.leftMs + 999) / 1000), fake);
        }
        held = {state.mode, endMs};
    }

    template <typename Send>
    static void run(Run& run, EventKind kind, bool on, bool split, uint8_t code, uint64_t uptimeMs,
                    bool fake, Send& send)
    {
        if (run.on)
        {
            run.fake = run.fake || fake;
            const uint64_t seconds = (uptimeMs - run.sinceMs + 500) / 1000;
            // Also split before the seconds would no longer fit.
            if (on && !split && seconds < UINT16_MAX) return;
            send(kind, run.code, static_cast<uint16_t>(seconds < UINT16_MAX ? seconds : UINT16_MAX),
                 run.fake);
            if (on && !split) code = run.code;
        }
        run = {on, fake, code, uptimeMs};
    }

    template <typename Send>
    void setFault(Fault fault, bool active, bool fake, uint16_t value, Send& send)
    {
        const uint8_t bit = static_cast<uint8_t>(1 << static_cast<uint8_t>(fault));
        // What was logged as fake and turns out real is raised again.
        const bool forReal = active && !fake && (mFakeFaults & bit) != 0;
        if (forReal) mFaults &= static_cast<uint8_t>(~bit);
        if (active == ((mFaults & bit) != 0)) return;
        // A fake fault's end is as fake as its start.
        const bool isFake = fake || (!active && (mFakeFaults & bit) != 0);
        send(active ? EventKind::FaultRaised : EventKind::FaultCleared, static_cast<uint8_t>(fault),
             active ? value : 0, isFake);
        mFaults ^= bit;
        mFakeFaults =
            static_cast<uint8_t>(active && isFake ? mFakeFaults | bit : mFakeFaults & ~bit);
    }

    bool mStarted = false;
    bool mOutageSent = false;
    ClimateSettings mSettings;
    bool mGrow = false;
    uint32_t mRefills = 0;
    uint32_t mAuthorSeq = 0;
    Held mHeld[2];
    Run mFans;
    Run mMister;
    bool mTankFake = false;
    uint8_t mFaults = 0;  // by Fault
    uint8_t mFakeFaults = 0;
};
