#pragma once

// Every number the control rules use, each defined once in kSettings: the sanitiser, the console
// and whatever stores or shows them later all read that table.

#include <cstdint>
#include <initializer_list>

struct ClimateSettings
{
    // % RH and degrees C in tenths, times in seconds.
    int32_t target;
    int32_t dryBelow;  // from here up to the target a top-up
    int32_t veryDryBelow;
    int32_t topUpPulse;
    int32_t dryPulse;
    int32_t emergencyPulse;
    int32_t settle;  // from the end of a pulse; a shorter sensor dropout is ignored
    int32_t spreadDelay;
    int32_t spread;  // 0 disables the burst
    int32_t freshRun;
    int32_t freshInterval;
    int32_t freshMaxGap;  // without a complete run
    int32_t cooling;      // 0 or 1
    int32_t coolingTemp;
    int32_t coolingStop;
    int32_t tankPulses;
    int32_t tankMisting;
    int32_t tankRise;
    int32_t testInterval;
    int32_t fallbackPulse;
    int32_t fallbackInterval;
    int32_t overrideMax;
    int32_t misterMaxRun;  // OutputGuard's run limit and rest
    int32_t misterRest;
    int32_t coldLimit;  // the alerts'; the limits themselves are fine
    int32_t hotLimit;
    int32_t dryLimit;
    int32_t dryTime;
    int32_t light;  // the status light's brightness in percent

    ClimateSettings();  // the defaults
};

enum class SettingUnit : uint8_t
{
    Humidity,     // % RH, held in tenths
    Temperature,  // degrees C, held in tenths
    Seconds,
    Count,
    Switch,  // 0 or 1
    Percent,
};

struct SettingDef
{
    const char* name;
    SettingUnit unit;
    int32_t ClimateSettings::*field;
    int32_t def;
    int32_t min;
    int32_t max;
    int32_t step;
};

// The guard cuts a run at max_run, so no pulse is longer. Only add rows at the end: events on
// flash and the saved settings name a setting by its index.
inline constexpr SettingDef kSettings[] = {
    {"target", SettingUnit::Humidity, &ClimateSettings::target, 900, 500, 1000, 1},
    {"dry_below", SettingUnit::Humidity, &ClimateSettings::dryBelow, 850, 200, 999, 1},
    {"very_dry_below", SettingUnit::Humidity, &ClimateSettings::veryDryBelow, 750, 100, 998, 1},
    {"topup_pulse", SettingUnit::Seconds, &ClimateSettings::topUpPulse, 10, 1, 120, 1},
    {"dry_pulse", SettingUnit::Seconds, &ClimateSettings::dryPulse, 20, 1, 120, 1},
    {"emergency_pulse", SettingUnit::Seconds, &ClimateSettings::emergencyPulse, 60, 1, 120, 1},
    // The shortest wait outlasts the latest and longest spread burst.
    {"settle", SettingUnit::Seconds, &ClimateSettings::settle, 180, 60, 900, 1},
    {"spread_delay", SettingUnit::Seconds, &ClimateSettings::spreadDelay, 5, 0, 30, 1},
    {"spread", SettingUnit::Seconds, &ClimateSettings::spread, 5, 0, 30, 1},
    {"fresh_run", SettingUnit::Seconds, &ClimateSettings::freshRun, 60, 10, 300, 10},
    {"fresh_interval", SettingUnit::Seconds, &ClimateSettings::freshInterval, 1800, 300, 7200, 60},
    {"fresh_max_gap", SettingUnit::Seconds, &ClimateSettings::freshMaxGap, 7200, 1800, 14400, 60},
    {"cooling", SettingUnit::Switch, &ClimateSettings::cooling, 1, 0, 1, 1},
    {"cooling_temp", SettingUnit::Temperature, &ClimateSettings::coolingTemp, 350, 250, 450, 1},
    {"cooling_stop", SettingUnit::Temperature, &ClimateSettings::coolingStop, 340, 150, 449, 1},
    {"tank_pulses", SettingUnit::Count, &ClimateSettings::tankPulses, 5, 2, 20, 1},
    {"tank_misting", SettingUnit::Seconds, &ClimateSettings::tankMisting, 120, 20, 600, 1},
    {"tank_rise", SettingUnit::Humidity, &ClimateSettings::tankRise, 10, 1, 100, 1},
    {"test_interval", SettingUnit::Seconds, &ClimateSettings::testInterval, 3600, 600, 14400, 60},
    {"fallback_pulse", SettingUnit::Seconds, &ClimateSettings::fallbackPulse, 10, 1, 120, 1},
    // PLAN.md: never more than a pulse every 5 min, never less than one an hour.
    {"fallback_interval", SettingUnit::Seconds, &ClimateSettings::fallbackInterval, 600, 300, 3600,
     1},
    {"override_max", SettingUnit::Seconds, &ClimateSettings::overrideMax, 14400, 60, 14400, 1},
    // OutputGuard has its own absolute limits of 120 s and 10 s.
    {"max_run", SettingUnit::Seconds, &ClimateSettings::misterMaxRun, 60, 10, 120, 1},
    {"rest", SettingUnit::Seconds, &ClimateSettings::misterRest, 30, 10, 600, 1},
    {"cold_limit", SettingUnit::Temperature, &ClimateSettings::coldLimit, 250, 50, 350, 1},
    {"hot_limit", SettingUnit::Temperature, &ClimateSettings::hotLimit, 300, 150, 450, 1},
    {"dry_limit", SettingUnit::Humidity, &ClimateSettings::dryLimit, 750, 300, 900, 1},
    {"dry_time", SettingUnit::Seconds, &ClimateSettings::dryTime, 1800, 300, 14400, 60},
    {"light", SettingUnit::Percent, &ClimateSettings::light, 30, 0, 100, 1},
};

constexpr uint32_t kSettingsCount = sizeof(kSettings) / sizeof(*kSettings);

// What each means, in one line, by the same index.
inline constexpr const char* kSettingMeanings[] = {
    "target humidity",
    "slightly dry from here up to target",
    "very dry below",
    "mist when slightly dry",
    "mist when dry",
    "mist when very dry",
    "wait before measuring again",
    "pause between a mist and its fan burst",
    "fan burst after mist (0 turns it off)",
    "fresh air, run fans for",
    "fresh air every",
    "fresh air, never wait longer than",
    "emergency cooling with the fans",
    "cooling, start fans above",
    "cooling, stop fans at",
    "mists without effect before the tank counts as empty",
    "or this much misting without effect",
    "humidity rise that shows the mister works",
    "empty tank, try again every",
    "sensor failed, length of each mist",
    "sensor failure timer",
    "longest manual override",
    "longest mist run",
    "shortest pause between mist runs",
    "alert when colder than",
    "alert when hotter than",
    "alert when drier than",
    "alert when too dry for this long",
    "status light brightness",
};
static_assert(sizeof(kSettingMeanings) / sizeof(*kSettingMeanings) ==
                  sizeof(kSettings) / sizeof(*kSettings),
              "every setting needs its meaning");

static_assert(sizeof(ClimateSettings) == sizeof(kSettings) / sizeof(*kSettings) * sizeof(int32_t),
              "every field needs its row in kSettings");

inline ClimateSettings::ClimateSettings()
{
    for (const SettingDef& def : kSettings) this->*def.field = def.def;
}

namespace Climate
{
// Fallback misting, which runs blind, is at most 1/30 of the time: 10 s every 5 min.
constexpr int32_t kFallbackShare = 30;
// And what was learned never means less than 1/360: 10 s an hour. Hand-set values may.
constexpr int32_t kFallbackLeastShare = 360;

inline int32_t clampTo(int32_t value, int32_t low, int32_t high)
{
    return value < low ? low : value > high ? high : value;
}

// The limits between fields. `sensorTop` is the highest humidity the sensor is trusted for.
// Returns why the settings don't hold together, or nullptr.
inline const char* conflict(const ClimateSettings& s, uint16_t sensorTop)
{
    if (s.target > sensorTop) return "target is above what the sensor can confirm";
    if (s.dryBelow >= s.target) return "dry_below must be below target";
    if (s.veryDryBelow >= s.dryBelow) return "very_dry_below must be below dry_below";
    if (s.coolingStop >= s.coolingTemp) return "cooling_stop must be below cooling_temp";
    if (s.freshMaxGap < s.freshInterval) return "fresh_max_gap must be at least fresh_interval";
    if (s.fallbackPulse * kFallbackShare > s.fallbackInterval)
        return "fallback_pulse may be at most 1/30 of fallback_interval";
    if (s.coldLimit >= s.hotLimit) return "cold_limit must be below hot_limit";
    for (const int32_t pulse : {s.topUpPulse, s.dryPulse, s.emergencyPulse, s.fallbackPulse})
        if (pulse > s.misterMaxRun) return "a pulse may be no longer than max_run";
    return nullptr;
}

inline ClimateSettings sanitized(ClimateSettings s, uint16_t sensorTop)
{
    for (const SettingDef& def : kSettings)
    {
        const int32_t value = clampTo(s.*def.field, def.min, def.max);
        s.*def.field = (value + def.step / 2) / def.step * def.step;
    }
    if (s.target > sensorTop) s.target = sensorTop;
    if (s.dryBelow >= s.target) s.dryBelow = s.target - 1;
    if (s.veryDryBelow >= s.dryBelow) s.veryDryBelow = s.dryBelow - 1;
    if (s.coolingStop >= s.coolingTemp) s.coolingStop = s.coolingTemp - 1;
    if (s.freshMaxGap < s.freshInterval) s.freshMaxGap = s.freshInterval;
    if (s.hotLimit <= s.coldLimit) s.hotLimit = s.coldLimit + 1;
    if (s.fallbackPulse * kFallbackShare > s.fallbackInterval)
        s.fallbackPulse = s.fallbackInterval / kFallbackShare;
    for (int32_t ClimateSettings::*pulse :
         {&ClimateSettings::topUpPulse, &ClimateSettings::dryPulse,
          &ClimateSettings::emergencyPulse, &ClimateSettings::fallbackPulse})
        s.*pulse = clampTo(s.*pulse, 1, s.misterMaxRun);
    return s;
}
}  // namespace Climate

// Under which heading the app shows each, by the same index.
inline constexpr const char* kSettingGroups[] = {
    "humidity", "humidity", "humidity", "humidity",  "humidity",  "humidity",
    "humidity", "humidity", "humidity", "fresh-air", "fresh-air", "fresh-air",
    "cooling",  "cooling",  "cooling",  "tank",      "tank",      "tank",
    "tank",     "sensor",   "sensor",   "safety",    "safety",    "safety",
    "alerts",   "alerts",   "alerts",   "alerts",    "light",
};
static_assert(sizeof(kSettingGroups) / sizeof(*kSettingGroups) ==
                  sizeof(kSettings) / sizeof(*kSettings),
              "every setting needs its group");
