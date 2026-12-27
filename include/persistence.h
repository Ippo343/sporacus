#pragma once

// PLAN.md "After a power cut": what Control needs back after a restart. Saved when it differs from
// what is stored; the caller picks the moment. Also keeps the grow's bookkeeping.

#include <cstdint>
#include <cstring>
#include <initializer_list>

#include "control.h"
#include "saved-record.h"

class Persistence
{
   public:
    struct Now
    {
        uint32_t uptimeS = 0;
        uint32_t unixS = 0;      // 0 while unknown
        uint32_t boot = 0;       // the history's; 0 while unknown
        uint32_t pastUnixS = 0;  // without a clock: unix time at this boot is at least this
    };

    // The learned misting, as last saved, and how far a "finish grow" has come.
    struct Reserved
    {
        uint32_t learnedMistS = 0;
        uint8_t finishStage = 0;
        // When finishing began: the end of the grow.
        uint32_t endBoot = 0;
        uint32_t endUptimeS = 0;
        uint32_t endUnix = 0;  // 0: was unknown
        // A grow has started or been abandoned and the diary is not emptied yet.
        uint8_t staleDiary = 0;
        uint32_t learnedUsableS = 0;  // the time learnedMistS is from
    };

    explicit Persistence(Store& store) : mStore(store) {}

    Reserved reserved;

    // Before the first Control::update(), so that nothing restored counts as a change. Damaged
    // data is never taken for "no grow": a grow is assumed, and Control::faults says so.
    void restore(Control& control)
    {
        uint8_t data[SavedRecord::kMaxPayload];
        uint32_t size = 0;
        bool redundant = false;

        const SavedRecord::Load settings = mSettings.load(mStore, data, size, redundant);
        if (settings == SavedRecord::Load::Ok) decodeSettings(data, size, control);
        if (settings == SavedRecord::Load::Damaged) control.faults |= Condition::kSettingsDamaged;
        mSettingsSize = settings == SavedRecord::Load::Ok && redundant ? size : 0;
        std::memcpy(mSettingsData, data, mSettingsSize);

        const SavedRecord::Load state = mState.load(mStore, data, size, redundant);
        if (state == SavedRecord::Load::Ok) decodeState(data, size, control);
        if (state == SavedRecord::Load::Damaged)
        {
            control.grow = true;
            control.faults |= Condition::kGrowDamaged;
            mApprox = true;
        }
        // A newer firmware's record is longer: compare, and keep, only what is known here.
        const uint32_t known = size < kStateBytes ? size : kStateBytes;
        mStateSize = state == SavedRecord::Load::Ok && redundant ? known : 0;
        std::memcpy(mStateData, data, mStateSize);

        // Nothing stored and nothing to say: no write until something changes.
        if (settings == SavedRecord::Load::Empty)
            mSettingsSize = encodeSettings(control, mSettingsData);
        if (state == SavedRecord::Load::Empty && (control.faults & Condition::kDamaged) == 0)
            mStateSize = encodeState(control, mStateData);
        control.resume(mTank);
        control.finishing = control.grow && reserved.finishStage != 0;
    }

    // Whether the grow's state as it is now is in the store.
    bool stored(const Control& control) const
    {
        uint8_t data[SavedRecord::kMaxPayload];
        const uint32_t size = encodeState(control, data);
        return size == mStateSize && std::memcmp(data, mStateData, size) == 0;
    }

    // Every loop, after Control::update().
    void update(Control& control, const Now& now)
    {
        if (control.fast.on()) return;
        if (!control.tankFake()) mTank = control.tankSuspected();
        GrowInfo& grow = control.growInfo;
        if (!control.grow)
        {
            grow = GrowInfo();
            mStartedHere = mApprox = mTank = false;
            forget(control);
            return;
        }
        // Once an hour, to spare the flash.
        if (control.learner.hourDone())
        {
            reserved.learnedMistS = control.learner.mistS();
            reserved.learnedUsableS = control.learner.usableS();
        }
        if (grow.id == 0)
        {
            forget(control);
            grow.id = ++mLastId;
            grow.startBoot = now.boot;
            grow.startUptimeS = now.uptimeS;
            grow.startUnix = now.unixS;
            grow.startApprox = mApprox;
            mStartedHere = true;
        }
        // A grow begun before the history was read.
        if (grow.startBoot == 0 && mStartedHere) grow.startBoot = now.boot;
        if (grow.startUnix == 0 && now.unixS != 0)
        {
            // Started in an earlier boot without a clock: at the latest when this one began.
            const uint32_t since = mStartedHere ? now.uptimeS - grow.startUptimeS : now.uptimeS;
            grow.startUnix = now.unixS - since;
            grow.startApprox = grow.startApprox || !mStartedHere;
        }

        const uint32_t atLeast = now.unixS != 0       ? now.unixS
                                 : now.pastUnixS != 0 ? now.pastUnixS + now.uptimeS
                                                      : 0;
        const uint32_t running = mStartedHere ? now.uptimeS - grow.startUptimeS : now.uptimeS;
        const uint32_t age =
            grow.startUnix != 0 && atLeast > grow.startUnix ? atLeast - grow.startUnix : running;
        grow.day = age / 86400 + 1;
        grow.dayExact = now.unixS != 0 && grow.startUnix != 0 && !grow.startApprox;
    }

    // Writes what has changed. False if a write failed; it is tried again at the next call.
    bool save(const Control& control)
    {
        // What was so when the fast clock started may still be written, before its first step.
        if (control.fast.ran()) return true;
        uint8_t data[SavedRecord::kMaxPayload];
        // The state carries the news that the settings were lost: written before the defaults that
        // replace them, and after the values that settle it.
        const bool lost = (control.faults & Condition::kSettingsDamaged) != 0;
        bool ok = true;
        for (const bool state : {lost, !lost})
        {
            const uint32_t size =
                state ? encodeState(control, data) : encodeSettings(control, data);
            ok = (state ? write(mState, data, size, mStateData, mStateSize)
                        : write(mSettings, data, size, mSettingsData, mSettingsSize)) &&
                 ok;
        }
        return ok;
    }

   private:
    static constexpr uint32_t kSettingBytes = 5;  // id, value

    // The index in kSettings. Three rows once held distances: their thresholds are saved under
    // other ids, and a value under the old one is converted.
    static uint8_t storedId(uint32_t index)
    {
        const int32_t ClimateSettings::*field = kSettings[index].field;
        const bool moved = field == &ClimateSettings::dryBelow ||
                           field == &ClimateSettings::veryDryBelow ||
                           field == &ClimateSettings::coolingStop;
        return static_cast<uint8_t>(moved ? index | 0x80U : index);
    }
    static_assert(kSettingsCount * kSettingBytes <= SavedRecord::kMaxPayload);
    static constexpr uint32_t kStateBytes = 41 + kGrowNameSize - 1;

    static constexpr uint8_t kGrow = 1;
    static constexpr uint8_t kTank = 2;
    static constexpr uint8_t kApprox = 4;

    void forget(Control& control)
    {
        control.learner.clear();
        reserved.learnedMistS = reserved.learnedUsableS = 0;
    }

    bool write(SavedRecord& record, const uint8_t* data, uint32_t size, uint8_t* stored,
               uint32_t& storedSize)
    {
        if (size == storedSize && std::memcmp(data, stored, size) == 0) return true;
        if (!record.save(mStore, data, size))
        {
            storedSize = 0;  // one copy may hold it: whatever is wanted next is written
            return false;
        }
        std::memcpy(stored, data, size);
        storedSize = size;
        return true;
    }

    static uint32_t encodeSettings(const Control& control, uint8_t* to)
    {
        for (uint32_t i = 0; i < kSettingsCount; ++i)
        {
            to[i * kSettingBytes] = storedId(i);
            put32(to + i * kSettingBytes + 1,
                  static_cast<uint32_t>(control.settings.*kSettings[i].field));
        }
        return kSettingsCount * kSettingBytes;
    }

    // Settings not stored keep their defaults; unknown ones are dropped.
    static void decodeSettings(const uint8_t* from, uint32_t size, Control& control)
    {
        ClimateSettings settings;
        // The distances: below the target, twice, and below cooling_temp.
        int32_t dry = 0;
        int32_t veryDry = 0;
        int32_t hysteresis = 0;
        for (uint32_t at = 0; at + kSettingBytes <= size; at += kSettingBytes)
        {
            const uint32_t index = from[at] & 0x7FU;
            if (index >= kSettingsCount) continue;
            int32_t ClimateSettings::*field = kSettings[index].field;
            const int32_t value = static_cast<int32_t>(get32(from + at + 1));
            if (from[at] == storedId(index))
                settings.*field = value;
            else if (field == &ClimateSettings::dryBelow)
                dry = value;
            else if (field == &ClimateSettings::veryDryBelow)
                veryDry = value;
            else if (field == &ClimateSettings::coolingStop)
                hysteresis = value;
        }
        if (dry > 0) settings.dryBelow = settings.target - dry;
        if (veryDry > 0) settings.veryDryBelow = settings.target - veryDry;
        if (hysteresis > 0) settings.coolingStop = settings.coolingTemp - hysteresis;
        control.settings = Climate::sanitized(settings, control.sensorTopTenths);
    }

    // Flags, damage, last grow id, start (unix, boot, uptime), name, learned misting, finish
    // stage, alerts told, end (boot, uptime, unix), stale diary, learned time. Only append: a
    // shorter record reads as zeros beyond its end.
    uint32_t encodeState(const Control& control, uint8_t* to) const
    {
        const GrowInfo& grow = control.growInfo;
        std::memset(to, 0, kStateBytes);
        to[0] = static_cast<uint8_t>((control.grow ? kGrow : 0) | (mTank ? kTank : 0) |
                                     (grow.startApprox ? kApprox : 0));
        to[1] = control.faults & Condition::kDamaged;
        put32(to + 2, mLastId);
        put32(to + 6, grow.startUnix);
        put32(to + 10, grow.startBoot);
        put32(to + 14, grow.startUptimeS);
        std::memcpy(to + 18, grow.name, kGrowNameSize - 1);
        put32(to + 18 + kGrowNameSize - 1, control.grow ? reserved.learnedMistS : 0);
        to[22 + kGrowNameSize - 1] = reserved.finishStage;
        to[23 + kGrowNameSize - 1] = control.alerts.told();
        put32(to + 24 + kGrowNameSize - 1, reserved.endBoot);
        put32(to + 28 + kGrowNameSize - 1, reserved.endUptimeS);
        put32(to + 32 + kGrowNameSize - 1, reserved.endUnix);
        to[36 + kGrowNameSize - 1] = reserved.staleDiary;
        put32(to + 37 + kGrowNameSize - 1, control.grow ? reserved.learnedUsableS : 0);
        return kStateBytes;
    }

    void decodeState(const uint8_t* from, uint32_t size, Control& control)
    {
        uint8_t all[kStateBytes] = {};
        std::memcpy(all, from, size < kStateBytes ? size : kStateBytes);
        control.grow = (all[0] & kGrow) != 0;
        mTank = control.grow && (all[0] & kTank) != 0;
        control.faults |= all[1] & Condition::kDamaged;
        mLastId = get32(all + 2);
        reserved.learnedMistS = get32(all + 18 + kGrowNameSize - 1);
        reserved.finishStage = all[22 + kGrowNameSize - 1];
        reserved.endBoot = get32(all + 24 + kGrowNameSize - 1);
        reserved.endUptimeS = get32(all + 28 + kGrowNameSize - 1);
        reserved.endUnix = get32(all + 32 + kGrowNameSize - 1);
        reserved.staleDiary = all[36 + kGrowNameSize - 1];
        reserved.learnedUsableS = get32(all + 37 + kGrowNameSize - 1);
        if (!control.grow) return;
        control.alerts.restore(all[23 + kGrowNameSize - 1]);
        if (!control.learner.restore(reserved.learnedMistS, reserved.learnedUsableS))
            reserved.learnedMistS = reserved.learnedUsableS = 0;
        GrowInfo& grow = control.growInfo;
        grow.id = mLastId;
        grow.startApprox = (all[0] & kApprox) != 0;
        grow.startUnix = get32(all + 6);
        grow.startBoot = get32(all + 10);
        grow.startUptimeS = get32(all + 14);
        std::memcpy(grow.name, all + 18, kGrowNameSize - 1);
    }

    Store& mStore;
    SavedRecord mSettings{"seta", "setb"};
    SavedRecord mState{"stata", "statb"};
    uint8_t mSettingsData[SavedRecord::kMaxPayload] = {};  // as stored, or nothing
    uint8_t mStateData[kStateBytes] = {};
    uint32_t mSettingsSize = 0;
    uint32_t mStateSize = 0;
    uint32_t mLastId = 0;
    bool mTank = false;
    bool mStartedHere = false;
    bool mApprox = false;
};
