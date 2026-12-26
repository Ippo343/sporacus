#include <unity.h>

#include <random>

#define TEST_SUITE_NAME "test_climate"
#include "../support/registry.h"
#include "climate-controller.h"

namespace
{
constexpr uint32_t kS = 1000;

// The controller alone, ticking every second from `origin`, its mister doing as asked unless
// `refuse`. Times given to it are seconds since the origin.
struct Rig
{
    ClimateController controller;
    ClimateInput in;
    ClimateDecision d;
    uint32_t origin;
    uint32_t ms = 0;  // since the origin
    bool refuse = false;

    explicit Rig(uint16_t humidity = 950, uint32_t originMs = 0) : origin(originMs)
    {
        in.growActive = true;
        in.reading.state = SensorState::Ok;
        in.reading.temperatureTenths = 220;
        in.reading.humidityTenths = humidity;
        in.settings.freshInterval = 900;
        tick();
    }
    void tick()
    {
        in.nowMs = origin + ms;
        in.misterOn = d.mister && !refuse;
        d = controller.update(in);
        in.refilled = false;
    }
    // Ticks every second up to and including `second`.
    void to(uint32_t second)
    {
        while (ms < second * kS)
        {
            ms += second * kS - ms < kS ? second * kS - ms : kS;
            tick();
        }
    }
    void wait(uint32_t seconds) { to(ms / kS + seconds); }
    void after(uint32_t deltaMs)
    {
        ms += deltaMs;
        tick();
    }
    void humidity(uint16_t tenths) { in.reading.humidityTenths = tenths; }
    void temperature(int16_t tenths) { in.reading.temperatureTenths = tenths; }
    void sensor(SensorState state) { in.reading.state = state; }

    // Ticks until the mister is asked for; returns the second, or 0 after `limit` seconds.
    uint32_t nextPulse(uint32_t limit = 20000)
    {
        for (uint32_t i = 0; i < limit && d.mister; ++i) wait(1);
        for (uint32_t i = 0; i < limit; ++i)
        {
            wait(1);
            if (d.mister) return ms / kS;
        }
        return 0;
    }
    uint32_t nextFresh(uint32_t limit = 20000)
    {
        for (uint32_t i = 0; i < limit && d.freshLeftMs > 0; ++i) wait(1);
        for (uint32_t i = 0; i < limit; ++i)
        {
            wait(1);
            if (d.freshLeftMs > 0) return ms / kS;
        }
        return 0;
    }
    void runOut()
    {
        for (uint32_t i = 0; i < 1000 && d.mister; ++i) wait(1);
    }
    // Lets `count` pulses happen without any rise.
    void pulses(uint32_t count)
    {
        for (uint32_t i = 0; i < count; ++i)
        {
            TEST_ASSERT_TRUE(i == 0 && d.mister ? true : nextPulse() > 0);
            runOut();
        }
    }
};

void assertReason(MisterReason expected, const Rig& rig)
{
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(expected),
                            static_cast<uint8_t>(rig.d.misterReason));
}
void assertFans(FanReason expected, const Rig& rig)
{
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(expected), static_cast<uint8_t>(rig.d.fanReason));
}
void assertHold(FreshHold expected, const Rig& rig)
{
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(expected), static_cast<uint8_t>(rig.d.freshHold));
}

// A dry box that has just been declared out of water.
Rig& suspect(Rig& rig)
{
    rig.pulses(5);
    rig.wait(181);
    TEST_ASSERT_TRUE(rig.d.tankSuspected);
    return rig;
}
}  // namespace

// Settings

TEST(test_climate_the_defaults)
{
    const ClimateSettings s;
    TEST_ASSERT_EQUAL_INT32(900, s.target);
    TEST_ASSERT_EQUAL_INT32(850, s.dryBelow);
    TEST_ASSERT_EQUAL_INT32(750, s.veryDryBelow);
    TEST_ASSERT_EQUAL_INT32(10, s.topUpPulse);
    TEST_ASSERT_EQUAL_INT32(20, s.dryPulse);
    TEST_ASSERT_EQUAL_INT32(60, s.emergencyPulse);
    TEST_ASSERT_EQUAL_INT32(180, s.settle);
    TEST_ASSERT_EQUAL_INT32(5, s.spreadDelay);
    TEST_ASSERT_EQUAL_INT32(5, s.spread);
    TEST_ASSERT_EQUAL_INT32(60, s.freshRun);
    TEST_ASSERT_EQUAL_INT32(1800, s.freshInterval);
    TEST_ASSERT_EQUAL_INT32(7200, s.freshMaxGap);
    TEST_ASSERT_EQUAL_INT32(1, s.cooling);
    TEST_ASSERT_EQUAL_INT32(350, s.coolingTemp);
    TEST_ASSERT_EQUAL_INT32(340, s.coolingStop);
    TEST_ASSERT_EQUAL_INT32(5, s.tankPulses);
    TEST_ASSERT_EQUAL_INT32(120, s.tankMisting);
    TEST_ASSERT_EQUAL_INT32(50, s.tankRise);
    TEST_ASSERT_EQUAL_INT32(3600, s.testInterval);
    TEST_ASSERT_EQUAL_INT32(10, s.fallbackPulse);
    TEST_ASSERT_EQUAL_INT32(600, s.fallbackInterval);
    TEST_ASSERT_EQUAL_INT32(14400, s.overrideMax);
    TEST_ASSERT_EQUAL_INT32(60, s.misterMaxRun);
    TEST_ASSERT_EQUAL_INT32(30, s.misterRest);
    TEST_ASSERT_NULL(Climate::conflict(s, 900));
}

TEST(test_climate_the_table_is_consistent_and_every_setting_is_clamped)
{
    for (const SettingDef& def : kSettings)
    {
        TEST_ASSERT_TRUE(def.min <= def.def && def.def <= def.max);
        TEST_ASSERT_EQUAL_INT32(0, def.min % def.step);
        TEST_ASSERT_EQUAL_INT32(0, def.max % def.step);
        TEST_ASSERT_EQUAL_INT32(0, def.def % def.step);
    }
    for (int32_t extreme : {INT32_MIN / 2, INT32_MAX / 2})
    {
        ClimateSettings s;
        for (const SettingDef& def : kSettings) s.*def.field = extreme;
        s = Climate::sanitized(s, 900);
        for (const SettingDef& def : kSettings)
        {
            TEST_ASSERT_TRUE_MESSAGE(s.*def.field >= def.min && s.*def.field <= def.max, def.name);
            TEST_ASSERT_EQUAL_INT32(0, s.*def.field % def.step);
        }
        TEST_ASSERT_NULL(Climate::conflict(s, 900));
    }
}

TEST(test_climate_limits_between_fields)
{
    ClimateSettings s;
    s.target = 950;
    TEST_ASSERT_NOT_NULL(Climate::conflict(s, 900));
    TEST_ASSERT_NULL(Climate::conflict(s, 950));
    TEST_ASSERT_EQUAL_INT32(900, Climate::sanitized(s, 900).target);
    s = ClimateSettings();
    s.dryBelow = 900;
    TEST_ASSERT_EQUAL_STRING("dry_below must be below target", Climate::conflict(s, 900));
    TEST_ASSERT_EQUAL_INT32(899, Climate::sanitized(s, 900).dryBelow);
    s = ClimateSettings();
    s.veryDryBelow = 850;
    TEST_ASSERT_EQUAL_STRING("very_dry_below must be below dry_below", Climate::conflict(s, 900));
    TEST_ASSERT_EQUAL_INT32(849, Climate::sanitized(s, 900).veryDryBelow);
    s = ClimateSettings();
    s.coolingStop = 350;
    TEST_ASSERT_EQUAL_STRING("cooling_stop must be below cooling_temp", Climate::conflict(s, 900));
    TEST_ASSERT_EQUAL_INT32(349, Climate::sanitized(s, 900).coolingStop);
    // A sensor that confirms less pulls the target down, and the thresholds with it.
    const ClimateSettings low = Climate::sanitized(ClimateSettings(), 700);
    TEST_ASSERT_EQUAL_INT32(700, low.target);
    TEST_ASSERT_EQUAL_INT32(699, low.dryBelow);
    TEST_ASSERT_EQUAL_INT32(698, low.veryDryBelow);
    TEST_ASSERT_NULL(Climate::conflict(low, 700));
    s = ClimateSettings();
    s.freshInterval = 7200;
    s.freshMaxGap = 3600;
    TEST_ASSERT_NOT_NULL(Climate::conflict(s, 900));
    TEST_ASSERT_EQUAL_INT32(7200, Climate::sanitized(s, 900).freshMaxGap);
}

TEST(test_climate_pulses_fit_in_the_longest_run)
{
    ClimateSettings s;
    s.misterMaxRun = 30;
    TEST_ASSERT_NOT_NULL(Climate::conflict(s, 900));
    s = Climate::sanitized(s, 900);
    TEST_ASSERT_EQUAL_INT32(30, s.emergencyPulse);
    TEST_ASSERT_EQUAL_INT32(20, s.dryPulse);
    TEST_ASSERT_NULL(Climate::conflict(s, 900));
}

TEST(test_climate_resumed_fresh_air_is_due_at_once_and_a_due_pulse_still_goes_first)
{
    ClimateController controller;
    controller.resume(false);
    ClimateInput in;
    in.growActive = true;
    in.reading.state = SensorState::Ok;
    in.reading.humidityTenths = 950;
    TEST_ASSERT_TRUE(controller.update(in).fanReason == FanReason::FreshAir);

    ClimateController dry;
    dry.resume(false);
    in.reading.humidityTenths = 870;
    const ClimateDecision d = dry.update(in);
    TEST_ASSERT_TRUE(d.mister && !d.fans);
}

TEST(test_climate_a_resumed_suspicion_tests_at_once_and_clears_only_on_a_rise)
{
    Rig rig(700);
    rig.controller = ClimateController();
    rig.controller.resume(true);
    rig.ms = 0;
    rig.d = ClimateDecision();
    rig.tick();
    assertReason(MisterReason::TestPulse, rig);
    TEST_ASSERT_TRUE(rig.d.tankSuspected);
    rig.runOut();
    rig.wait(200);
    TEST_ASSERT_TRUE(rig.d.tankSuspected);
    TEST_ASSERT_FALSE(rig.d.mister);
    rig.humidity(750);
    rig.wait(1);
    TEST_ASSERT_FALSE(rig.d.tankSuspected);
}

TEST(test_climate_a_run_length_rounds_to_10_s)
{
    ClimateSettings s;
    s.freshRun = 14;
    TEST_ASSERT_EQUAL_INT32(10, Climate::sanitized(s, 900).freshRun);
    s.freshRun = 15;
    TEST_ASSERT_EQUAL_INT32(20, Climate::sanitized(s, 900).freshRun);
}

// Bands and the pulse cycle

TEST(test_climate_band_edges_are_exact)
{
    struct Case
    {
        uint16_t target;
        uint16_t humidity;
        Band band;
        uint32_t pulseMs;
    };
    constexpr Case kCases[] = {
        {900, 950, Band::Fine, 0},          {900, 900, Band::Fine, 0},
        {900, 899, Band::TopUp, 10000},     {900, 850, Band::TopUp, 10000},
        {900, 849, Band::Dry, 20000},       {900, 750, Band::Dry, 20000},
        {900, 749, Band::Emergency, 60000}, {700, 700, Band::Fine, 0},
        {700, 650, Band::TopUp, 10000},     {700, 649, Band::Dry, 20000},
        {700, 549, Band::Emergency, 60000},
    };
    for (const Case& c : kCases)
    {
        Rig rig;
        rig.in.settings.target = c.target;
        rig.in.settings.dryBelow = c.target - 50;
        rig.in.settings.veryDryBelow = c.target - 150;
        rig.humidity(c.humidity);
        rig.tick();
        TEST_ASSERT_TRUE(rig.d.band == c.band);
        TEST_ASSERT_EQUAL_UINT32(c.pulseMs, rig.d.pulseLengthMs);
        TEST_ASSERT_TRUE(rig.d.mister == (c.pulseMs > 0));
    }
}

TEST(test_climate_pulse_and_settle_are_exact)
{
    Rig rig(800);
    TEST_ASSERT_TRUE(rig.d.mister);
    assertReason(MisterReason::Pulse, rig);
    rig.after(19999);
    TEST_ASSERT_TRUE(rig.d.mister);
    TEST_ASSERT_EQUAL_UINT32(1, rig.d.pulseLeftMs);
    rig.after(1);
    TEST_ASSERT_FALSE(rig.d.mister);
    assertReason(MisterReason::Settling, rig);
    TEST_ASSERT_EQUAL_UINT32(180000, rig.d.nextCheckInMs);
    TEST_ASSERT_EQUAL_UINT32(20000, rig.d.lastPulseMs);
    TEST_ASSERT_EQUAL_UINT32(0, rig.d.lastPulseAgoMs);
    rig.after(179999);
    TEST_ASSERT_FALSE(rig.d.mister);
    TEST_ASSERT_EQUAL_UINT32(1, rig.d.nextCheckInMs);
    rig.after(1);
    TEST_ASSERT_TRUE(rig.d.mister);
}

TEST(test_climate_a_reading_from_before_the_end_of_the_wait_is_not_used)
{
    Rig rig(800);
    rig.to(20);
    rig.to(199);
    rig.in.readingAgeMs = 2000;
    rig.to(201);
    TEST_ASSERT_FALSE(rig.d.mister);
    assertReason(MisterReason::AwaitingReading, rig);
    rig.to(202);  // now it dates from the end of the wait
    TEST_ASSERT_TRUE(rig.d.mister);
}

TEST(test_climate_spread_burst_starts_5_s_after_the_pulse_and_lasts_5_s)
{
    Rig rig(800);
    rig.to(20);
    rig.after(4999);
    TEST_ASSERT_FALSE(rig.d.fans);
    rig.after(1);
    TEST_ASSERT_TRUE(rig.d.fans);
    assertFans(FanReason::Spread, rig);
    rig.after(4999);
    TEST_ASSERT_TRUE(rig.d.fans);
    rig.after(1);
    TEST_ASSERT_FALSE(rig.d.fans);
}

TEST(test_climate_spread_can_be_disabled)
{
    Rig rig(800);
    rig.in.settings.spread = 0;
    for (uint32_t s = 1; s < 60; ++s)
    {
        rig.to(s);
        TEST_ASSERT_FALSE(rig.d.fans);
    }
}

// Fresh air

TEST(test_climate_fresh_air_every_15_min_counted_from_the_end)
{
    Rig rig(950);
    TEST_ASSERT_EQUAL_UINT32(900000, rig.d.freshDueInMs);
    rig.to(899);
    TEST_ASSERT_FALSE(rig.d.fans);
    rig.to(900);
    TEST_ASSERT_TRUE(rig.d.fans);
    assertFans(FanReason::FreshAir, rig);
    assertReason(MisterReason::FreshAir, rig);
    TEST_ASSERT_EQUAL_UINT32(60000, rig.d.freshLeftMs);
    rig.to(959);
    TEST_ASSERT_TRUE(rig.d.fans);
    rig.to(960);
    TEST_ASSERT_FALSE(rig.d.fans);
    TEST_ASSERT_EQUAL_UINT32(900000, rig.d.freshDueInMs);
    TEST_ASSERT_EQUAL_UINT32(7200000, rig.d.forcedFreshInMs);
    TEST_ASSERT_EQUAL_UINT32(1860, rig.nextFresh());
}

TEST(test_climate_fresh_air_is_due_every_30_min_by_default)
{
    Rig rig(950);
    rig.in.settings = ClimateSettings();
    TEST_ASSERT_EQUAL_UINT32(1800, rig.nextFresh());
}

TEST(test_climate_a_10_s_run)
{
    Rig rig(950);
    rig.in.settings.freshRun = 10;
    TEST_ASSERT_EQUAL_UINT32(900, rig.nextFresh());
    rig.to(909);
    TEST_ASSERT_TRUE(rig.d.fans);
    rig.to(910);
    TEST_ASSERT_FALSE(rig.d.fans);
    TEST_ASSERT_EQUAL_UINT32(900000, rig.d.freshDueInMs);
    TEST_ASSERT_EQUAL_UINT32(7200000, rig.d.forcedFreshInMs);
}

TEST(test_climate_no_misting_during_fresh_air)
{
    Rig rig(950);
    rig.to(900);
    rig.humidity(860);
    rig.to(959);
    TEST_ASSERT_FALSE(rig.d.mister);
    rig.to(960);
    TEST_ASSERT_TRUE(rig.d.mister);
}

TEST(test_climate_fresh_air_due_mid_pulse_waits_for_the_pulse_and_its_wait)
{
    Rig rig(950);
    rig.to(895);
    rig.humidity(860);
    rig.tick();
    TEST_ASSERT_TRUE(rig.d.mister);
    rig.to(900);
    assertHold(FreshHold::Pulse, rig);
    TEST_ASSERT_FALSE(rig.d.fans);
    rig.to(906);
    assertHold(FreshHold::Settling, rig);
    TEST_ASSERT_EQUAL_UINT32(1085, rig.nextFresh());  // 895 + 10 + 180
    TEST_ASSERT_FALSE(rig.d.mister);
    TEST_ASSERT_EQUAL_UINT32(1145, rig.nextPulse());
}

TEST(test_climate_a_due_pulse_goes_first_but_only_one)
{
    Rig rig(950);
    rig.to(899);
    rig.humidity(860);
    rig.after(1000);
    TEST_ASSERT_TRUE(rig.d.mister);
    TEST_ASSERT_FALSE(rig.d.fans);
    assertHold(FreshHold::Pulse, rig);
    TEST_ASSERT_EQUAL_UINT32(1090, rig.nextFresh());
}

TEST(test_climate_fresh_air_is_put_off_below_target_minus_5)
{
    Rig rig(849);
    for (uint32_t s = 1; s < 3000; ++s)
    {
        rig.to(s);
        TEST_ASSERT_EQUAL_UINT32(0, rig.d.freshLeftMs);
        if (rig.d.mister) rig.humidity(849);
    }
    TEST_ASSERT_TRUE(rig.d.freshHold != FreshHold::None);
    rig.humidity(850);
    TEST_ASSERT_TRUE(rig.nextFresh(400) > 0);
}

TEST(test_climate_fresh_air_runs_before_any_further_pulse_once_recovered)
{
    Rig rig(800);
    rig.to(950);  // owed, put off
    assertHold(FreshHold::Settling, rig);
    rig.humidity(870);
    const uint32_t pulses = rig.d.lastPulseAgoMs;
    TEST_ASSERT_TRUE(pulses < 180000);
    for (uint32_t s = 951; s < 1400 && rig.d.freshLeftMs == 0; ++s)
    {
        rig.to(s);
        TEST_ASSERT_FALSE(rig.d.mister);
    }
    TEST_ASSERT_TRUE(rig.d.freshLeftMs > 0);
}

TEST(test_climate_a_run_stops_early_below_target_minus_15)
{
    Rig rig(950);
    rig.to(900);
    rig.humidity(750);
    rig.to(910);
    TEST_ASSERT_TRUE(rig.d.freshLeftMs > 0);
    rig.humidity(749);
    rig.to(911);
    TEST_ASSERT_EQUAL_UINT32(0, rig.d.freshLeftMs);
    TEST_ASSERT_TRUE(rig.d.mister);
    TEST_ASSERT_EQUAL_UINT32(7200000 - 911000, rig.d.forcedFreshInMs);  // cut: no reset
}

TEST(test_climate_after_2_h_a_full_run_happens_regardless_and_never_over_a_pulse)
{
    Rig rig(700);
    uint32_t started = 0;
    for (uint32_t s = 1; s < 8000 && started == 0; ++s)
    {
        rig.to(s);
        if (rig.d.freshLeftMs > 0) started = s;
        rig.in.refilled = true;  // keep it pulsing
    }
    TEST_ASSERT_TRUE(started >= 7200);
    TEST_ASSERT_TRUE(started <= 7200 + 60 + 180);
    TEST_ASSERT_TRUE(rig.d.freshForced);
    TEST_ASSERT_FALSE(rig.d.mister);
    TEST_ASSERT_TRUE(rig.d.lastPulseAgoMs >= 180000);
    rig.to(started + 59);
    TEST_ASSERT_TRUE(rig.d.fans);
    TEST_ASSERT_FALSE(rig.d.mister);
    rig.to(started + 60);
    TEST_ASSERT_EQUAL_UINT32(0, rig.d.freshLeftMs);
    TEST_ASSERT_EQUAL_UINT32(7200000, rig.d.forcedFreshInMs);
}

TEST(test_climate_a_normal_run_that_reaches_2_h_is_not_cut)
{
    Rig rig(950);
    rig.in.settings.freshInterval = 7200;
    rig.in.settings.freshRun = 300;
    rig.in.settings.freshMaxGap = 7260;
    rig.to(7200);
    TEST_ASSERT_TRUE(rig.d.freshLeftMs > 0);
    rig.to(7261);
    rig.humidity(600);
    rig.to(7499);
    TEST_ASSERT_TRUE(rig.d.fans);
    TEST_ASSERT_FALSE(rig.d.mister);
}

// Cooling

TEST(test_climate_cooling_edges)
{
    Rig rig(950);
    rig.temperature(350);
    rig.to(1);
    TEST_ASSERT_FALSE(rig.d.fans);
    rig.temperature(351);
    rig.to(2);
    assertFans(FanReason::Cooling, rig);
    rig.temperature(341);
    rig.to(3);
    TEST_ASSERT_TRUE(rig.d.fans);
    rig.temperature(340);
    rig.to(4);
    TEST_ASSERT_FALSE(rig.d.fans);
    rig.temperature(349);
    rig.to(5);
    TEST_ASSERT_FALSE(rig.d.fans);
}

TEST(test_climate_cooling_can_be_disabled_and_needs_a_working_sensor)
{
    Rig rig(950);
    rig.temperature(400);
    rig.to(1);
    TEST_ASSERT_TRUE(rig.d.fans);
    rig.in.settings.cooling = 0;
    rig.to(2);
    TEST_ASSERT_FALSE(rig.d.fans);
    rig.in.settings.cooling = 1;
    rig.sensor(SensorState::Failed);
    rig.to(3);
    TEST_ASSERT_FALSE(rig.d.fans);
    rig.sensor(SensorState::Waiting);
    rig.to(4);
    TEST_ASSERT_FALSE(rig.d.fans);
}

TEST(test_climate_cooling_does_not_block_misting_and_outranks_spread)
{
    Rig rig(800);
    rig.temperature(360);
    rig.tick();
    TEST_ASSERT_TRUE(rig.d.mister);
    TEST_ASSERT_TRUE(rig.d.fans);
    rig.to(27);
    assertFans(FanReason::Cooling, rig);
}

TEST(test_climate_cooling_counts_as_fresh_air_only_if_it_lasts_a_run)
{
    Rig rig(950);
    rig.to(100);
    rig.temperature(360);
    rig.to(159);
    rig.temperature(220);
    rig.to(160);  // 59 s of cooling
    TEST_ASSERT_EQUAL_UINT32(160000 - 60000, 900000 - rig.d.freshDueInMs - 60000);
    rig.to(200);
    rig.temperature(360);
    rig.to(261);
    rig.temperature(220);
    rig.to(263);
    TEST_ASSERT_TRUE(rig.d.freshDueInMs >= 897000);
    TEST_ASSERT_TRUE(rig.d.forcedFreshInMs >= 7197000);
}

TEST(test_climate_cooling_takes_over_a_fresh_run_and_lets_the_mister_in)
{
    Rig rig(950);
    rig.to(930);
    rig.temperature(360);
    rig.humidity(860);
    rig.to(931);
    assertFans(FanReason::Cooling, rig);
    TEST_ASSERT_EQUAL_UINT32(0, rig.d.freshLeftMs);
    TEST_ASSERT_TRUE(rig.d.mister);
    rig.to(1000);  // 100 s of venting in one go: a complete run
    rig.temperature(220);
    rig.tick();
    TEST_ASSERT_TRUE(rig.d.freshDueInMs > 800000);
}

TEST(test_climate_long_cooling_never_owes_fresh_air)
{
    Rig rig(950);
    rig.temperature(360);
    rig.to(10000);
    TEST_ASSERT_TRUE(rig.d.freshHold == FreshHold::None);
    TEST_ASSERT_TRUE(rig.d.forcedFreshInMs >= 7199000);
}

// Empty tank

TEST(test_climate_five_pulses_without_a_rise_suspect_the_tank)
{
    Rig rig(800);
    rig.pulses(4);
    rig.wait(181);
    TEST_ASSERT_FALSE(rig.d.tankSuspected);
    rig.runOut();
    TEST_ASSERT_FALSE(rig.d.tankSuspected);
    rig.wait(180);  // the last one gets its wait and a new reading
    TEST_ASSERT_TRUE(rig.d.tankSuspected);
    TEST_ASSERT_EQUAL_UINT8(5, rig.d.streakPulses);
    assertReason(MisterReason::TankEmpty, rig);
}

TEST(test_climate_two_minutes_of_misting_suspect_the_tank)
{
    Rig rig(700);
    rig.pulses(2);
    TEST_ASSERT_FALSE(rig.d.tankSuspected);  // not before the wait and a new reading
    rig.wait(179);
    TEST_ASSERT_FALSE(rig.d.tankSuspected);
    rig.wait(1);
    TEST_ASSERT_TRUE(rig.d.tankSuspected);
    TEST_ASSERT_EQUAL_UINT32(120000, rig.d.streakMs);
}

TEST(test_climate_a_rise_of_5_percent_resets_the_streak)
{
    Rig rig(700);
    rig.pulses(1);
    rig.humidity(749);
    rig.pulses(1);
    TEST_ASSERT_EQUAL_UINT8(2, rig.d.streakPulses);
    rig.humidity(750);
    rig.wait(1);
    TEST_ASSERT_EQUAL_UINT8(0, rig.d.streakPulses);
    TEST_ASSERT_FALSE(rig.d.tankSuspected);
}

TEST(test_climate_reaching_target_minus_5_resets_and_top_ups_never_count)
{
    Rig rig(845);
    rig.pulses(1);
    TEST_ASSERT_EQUAL_UINT8(1, rig.d.streakPulses);
    rig.humidity(850);
    rig.wait(1);
    TEST_ASSERT_EQUAL_UINT8(0, rig.d.streakPulses);
    rig.pulses(10);
    TEST_ASSERT_EQUAL_UINT8(0, rig.d.streakPulses);
    TEST_ASSERT_FALSE(rig.d.tankSuspected);
}

TEST(test_climate_a_suspected_tank_gets_one_test_pulse_an_hour)
{
    Rig rig(800);
    suspect(rig);
    const uint32_t since = rig.ms / kS;
    const uint32_t first = rig.nextPulse();
    TEST_ASSERT_TRUE(first >= since + 3598 && first <= since + 3660 + 240);
    assertReason(MisterReason::TestPulse, rig);
    rig.runOut();
    const uint32_t second = rig.nextPulse();
    TEST_ASSERT_UINT32_WITHIN(70, first + 3600, second);
}

TEST(test_climate_a_rise_after_a_test_pulse_clears_the_suspicion)
{
    Rig rig(800);
    suspect(rig);
    rig.humidity(700);
    TEST_ASSERT_TRUE(rig.nextPulse() > 0);
    rig.humidity(750);  // above the reading before the test pulse, not above the old one
    rig.wait(1);
    TEST_ASSERT_FALSE(rig.d.tankSuspected);
}

TEST(test_climate_refilled_clears_at_once)
{
    Rig rig(800);
    suspect(rig);
    rig.in.refilled = true;
    rig.wait(1);
    TEST_ASSERT_FALSE(rig.d.tankSuspected);
    TEST_ASSERT_TRUE(rig.d.mister);
    assertReason(MisterReason::Pulse, rig);
}

TEST(test_climate_a_suspected_tank_does_not_stop_fresh_air)
{
    Rig rig(800);
    suspect(rig);
    TEST_ASSERT_TRUE(rig.nextFresh(8000) > 0);
    TEST_ASSERT_TRUE(rig.d.freshForced);
}

// Sensor failure

TEST(test_climate_a_failed_sensor_gets_fallback_pulses_at_the_given_interval)
{
    Rig rig(950);
    rig.sensor(SensorState::Failed);
    rig.in.fallbackIntervalMs = 600000;
    TEST_ASSERT_EQUAL_UINT32(600, rig.nextPulse());
    assertReason(MisterReason::FallbackPulse, rig);
    TEST_ASSERT_EQUAL_UINT32(10000, rig.d.pulseLengthMs);
    rig.runOut();
    assertReason(MisterReason::FallbackWait, rig);
    TEST_ASSERT_EQUAL_UINT32(1200, rig.nextPulse());
    TEST_ASSERT_EQUAL_UINT8(0, rig.d.streakPulses);
}

TEST(test_climate_the_fallback_interval_is_bounded)
{
    Rig fast(950);
    fast.sensor(SensorState::Failed);
    fast.in.fallbackIntervalMs = 1;
    TEST_ASSERT_EQUAL_UINT32(300, fast.nextPulse());
    Rig slow(950);
    slow.sensor(SensorState::Failed);
    slow.in.fallbackIntervalMs = UINT32_MAX;
    TEST_ASSERT_EQUAL_UINT32(3600, slow.nextPulse());
}

TEST(test_climate_fresh_air_follows_its_timer_without_a_sensor)
{
    Rig rig(500);
    rig.sensor(SensorState::Failed);
    TEST_ASSERT_EQUAL_UINT32(900, rig.nextFresh());
    TEST_ASSERT_FALSE(rig.d.mister);
    rig.to(959);
    TEST_ASSERT_TRUE(rig.d.fans);
    TEST_ASSERT_EQUAL_UINT32(1860, rig.nextFresh());
}

TEST(test_climate_fallback_waits_for_fresh_air_and_fresh_air_for_the_fallback)
{
    Rig rig(950);
    rig.sensor(SensorState::Failed);
    rig.in.fallbackIntervalMs = 900000;
    rig.to(900);
    TEST_ASSERT_TRUE(rig.d.fans);
    TEST_ASSERT_FALSE(rig.d.mister);
    rig.to(960);
    TEST_ASSERT_TRUE(rig.d.mister);
    rig.to(1855);
    rig.in.fallbackIntervalMs = 895000;
    rig.tick();
    TEST_ASSERT_TRUE(rig.d.mister);
    rig.to(1860);
    TEST_ASSERT_EQUAL_UINT32(0, rig.d.freshLeftMs);
    assertHold(FreshHold::Pulse, rig);
    rig.to(1865);
    TEST_ASSERT_TRUE(rig.d.freshLeftMs > 0);
}

TEST(test_climate_recovery_settles_first)
{
    Rig rig(800);
    rig.sensor(SensorState::Failed);
    rig.to(500);
    rig.sensor(SensorState::Ok);
    rig.to(501);
    assertReason(MisterReason::Settling, rig);
    TEST_ASSERT_EQUAL_UINT32(681, rig.nextPulse());
}

TEST(test_climate_a_flapping_sensor_starves_neither_water_nor_air)
{
    struct Case
    {
        uint32_t failedS;
        uint32_t periodS;
    };
    constexpr Case kCases[] = {{12, 60},   {12, 150}, {12, 170},  {100, 200}, {60, 110},
                               {30, 59},   {20, 39},  {169, 170}, {200, 300}, {180, 181},
                               {170, 340}, {12, 100}, {1, 2}};
    for (const Case& c : kCases)
    {
        for (uint16_t humidity : {600, 950})
        {
            Rig rig(humidity);
            uint32_t pulses = 0;
            uint32_t runs = 0;
            bool misting = false;
            bool running = false;
            for (uint32_t s = 1; s < 86400; ++s)
            {
                rig.sensor(s % c.periodS < c.failedS ? SensorState::Failed : SensorState::Ok);
                rig.in.refilled = true;
                rig.to(s);
                if (rig.d.mister && !misting) ++pulses;
                if (rig.d.freshLeftMs > 0 && !running) ++runs;
                misting = rig.d.mister;
                running = rig.d.freshLeftMs > 0;
            }
            if (humidity == 600)
            {
                TEST_ASSERT_TRUE(pulses >= 60);  // the fallback's 72 a day, or better
                TEST_ASSERT_TRUE(runs >= 11);    // the 2 h limit
            }
            else
            {
                TEST_ASSERT_TRUE(runs >= 60);  // 96 a day when nothing is wrong
            }
        }
    }
}

TEST(test_climate_a_short_dropout_changes_nothing)
{
    Rig rig(950);
    rig.sensor(SensorState::Failed);
    rig.to(100);
    assertHold(FreshHold::None, rig);
    rig.humidity(800);
    rig.sensor(SensorState::Ok);
    TEST_ASSERT_EQUAL_UINT32(101, rig.nextPulse());
}

TEST(test_climate_a_run_owed_in_a_short_dropout_waits)
{
    Rig rig(600);
    rig.in.settings.fallbackInterval = 3600;
    rig.to(890);
    rig.sensor(SensorState::Failed);
    rig.to(1000);
    TEST_ASSERT_EQUAL_UINT32(0, rig.d.freshLeftMs);
    assertHold(FreshHold::Dropout, rig);
    rig.to(1071);  // gone 180 s from the first failed tick: the timer takes over
    TEST_ASSERT_TRUE(rig.d.freshLeftMs > 0);
}

TEST(test_climate_a_rise_across_a_dropout_is_still_a_rise)
{
    Rig rig(700);
    rig.pulses(1);
    rig.sensor(SensorState::Failed);
    rig.wait(12);
    rig.sensor(SensorState::Ok);
    rig.humidity(750);
    rig.wait(1);
    TEST_ASSERT_EQUAL_UINT8(0, rig.d.streakPulses);
}

TEST(test_climate_dropouts_cannot_hide_an_empty_tank)
{
    Rig rig(700);
    for (uint32_t s = 1; s < 2000; ++s)
    {
        rig.sensor(s % 300 < 12 ? SensorState::Failed : SensorState::Ok);
        rig.humidity(s % 300 < 20 ? 690 : 700);  // a step back up after each dropout
        rig.to(s);
    }
    TEST_ASSERT_TRUE(rig.d.tankSuspected);
}

TEST(test_climate_after_a_real_failure_the_tank_streak_starts_over)
{
    Rig rig(700);
    rig.pulses(1);
    rig.sensor(SensorState::Failed);
    rig.wait(600);
    rig.sensor(SensorState::Ok);
    rig.wait(1);
    TEST_ASSERT_EQUAL_UINT8(0, rig.d.streakPulses);
}

TEST(test_climate_waiting_requests_nothing)
{
    ClimateController controller;
    ClimateInput in;
    in.growActive = true;
    for (uint32_t s = 0; s < 9000; s += 7)
    {
        in.nowMs = s * 1000;
        const ClimateDecision d = controller.update(in);
        TEST_ASSERT_FALSE(d.mister || d.fans);
        TEST_ASSERT_TRUE(d.misterReason == MisterReason::SensorWaiting);
    }
}

TEST(test_climate_failure_and_recovery_in_every_phase)
{
    // Phases of a top-up cycle with a run due at 900 s.
    for (uint32_t failAt : {5u, 27u, 100u, 899u, 903u, 930u, 1000u})
    {
        for (uint32_t outage : {1u, 60u, 2000u})
        {
            Rig rig(860);
            rig.to(failAt);
            rig.sensor(SensorState::Failed);
            rig.to(failAt + outage);
            rig.sensor(SensorState::Ok);
            rig.tick();
            TEST_ASSERT_TRUE(rig.nextPulse(1000) > 0);
            TEST_ASSERT_TRUE(rig.nextFresh(2000) > 0);
        }
    }
}

TEST(test_climate_a_suspected_tank_and_a_failed_sensor_pulse_only_hourly)
{
    Rig rig(800);
    suspect(rig);
    rig.sensor(SensorState::Failed);
    const uint32_t first = rig.nextPulse();
    TEST_ASSERT_TRUE(rig.d.lastPulseAgoMs >= 3000000);
    TEST_ASSERT_UINT32_WITHIN(5, first + 3600, rig.nextPulse());
    TEST_ASSERT_TRUE(rig.d.tankSuspected);
}

TEST(test_climate_spread_shows_over_a_run_that_starts_after_a_fallback)
{
    Rig rig(950);
    rig.sensor(SensorState::Failed);
    rig.in.fallbackIntervalMs = 895000;
    rig.to(904);
    TEST_ASSERT_TRUE(rig.d.freshLeftMs == 0);
    TEST_ASSERT_TRUE(rig.d.mister);
    rig.in.fallbackIntervalMs = 3600000;
    rig.to(910);
    assertFans(FanReason::Spread, rig);
    TEST_ASSERT_TRUE(rig.d.freshLeftMs > 0);
    TEST_ASSERT_FALSE(rig.d.mister);
}

TEST(test_climate_cooling_supplies_an_overdue_run)
{
    Rig rig(700);
    rig.to(7199);
    rig.temperature(360);
    rig.to(7260 + 60);
    assertFans(FanReason::Cooling, rig);
    TEST_ASSERT_FALSE(rig.d.freshForced);
    TEST_ASSERT_TRUE(rig.d.forcedFreshInMs >= 7199000);
}

// Grow and overrides

TEST(test_climate_a_mister_held_on_does_not_put_off_fresh_air)
{
    Rig rig(950);
    rig.in.mister = {Override::On, 1000};
    TEST_ASSERT_EQUAL_UINT32(900, rig.nextFresh());
}

TEST(test_climate_misting_from_elsewhere_is_settled_after)
{
    Rig idle(950);
    idle.in.misterOn = true;
    idle.in.nowMs = idle.ms = 1000;
    idle.d = idle.controller.update(idle.in);
    idle.humidity(800);
    TEST_ASSERT_EQUAL_UINT32(181, idle.nextPulse());
}

TEST(test_climate_manual_misting_without_a_grow_is_settled_after)
{
    Rig rig(800);
    rig.in.growActive = false;
    rig.tick();
    rig.in.mister = {Override::On, 1000};
    rig.to(100);
    rig.in.mister = {};
    rig.to(110);
    rig.in.growActive = true;
    TEST_ASSERT_EQUAL_UINT32(280, rig.nextPulse());
}

TEST(test_climate_grow_off_and_on_keeps_the_wait_after_a_pulse)
{
    Rig rig(800);
    rig.to(30);
    rig.in.growActive = false;
    rig.to(40);
    rig.in.growActive = true;
    TEST_ASSERT_EQUAL_UINT32(200, rig.nextPulse());
}

TEST(test_climate_the_next_check_follows_the_pulse_and_its_wait)
{
    Rig rig(800);
    rig.to(5);
    TEST_ASSERT_EQUAL_UINT32(195000, rig.d.nextCheckInMs);
}

TEST(test_climate_a_refused_fallback_does_not_use_up_the_test_hour)
{
    Rig rig(800);
    suspect(rig);
    rig.sensor(SensorState::Failed);
    rig.refuse = true;
    TEST_ASSERT_TRUE(rig.nextPulse() > 0);
    rig.runOut();
    TEST_ASSERT_TRUE(rig.d.fallbackPulseInMs <= 1200000);
}

TEST(test_climate_an_overridden_test_pulse_is_still_owed)
{
    Rig rig(800);
    suspect(rig);
    rig.refuse = true;
    TEST_ASSERT_TRUE(rig.nextPulse() > 0);
    rig.in.mister = {Override::Off, 1000};
    rig.wait(1);
    rig.in.mister = {};
    rig.wait(1);
    TEST_ASSERT_TRUE(rig.d.testPulseInMs <= 180000);
}

TEST(test_climate_a_refused_test_pulse_is_still_owed)
{
    Rig rig(800);
    suspect(rig);
    rig.refuse = true;
    TEST_ASSERT_TRUE(rig.nextPulse() > 0);
    rig.runOut();
    TEST_ASSERT_TRUE(rig.d.testPulseInMs <= 180000);
}

TEST(test_climate_without_a_grow_only_overrides_work)
{
    Rig rig(500);
    rig.in.growActive = false;
    rig.temperature(400);
    rig.to(100);
    TEST_ASSERT_FALSE(rig.d.mister || rig.d.fans);
    assertReason(MisterReason::NoGrow, rig);
    assertFans(FanReason::NoGrow, rig);
    rig.in.fans = {Override::On, 5000};
    rig.in.mister = {Override::On, 5000};
    rig.to(101);
    TEST_ASSERT_TRUE(rig.d.mister && rig.d.fans);
    TEST_ASSERT_EQUAL_UINT32(5000, rig.d.fansOverrideLeftMs);
}

TEST(test_climate_starting_a_grow_starts_the_timers_afresh)
{
    Rig rig(950);
    rig.to(800);
    rig.in.growActive = false;
    rig.to(5000);
    rig.in.growActive = true;
    rig.to(5001);
    TEST_ASSERT_EQUAL_UINT32(900000, rig.d.freshDueInMs);
    TEST_ASSERT_EQUAL_UINT32(5901, rig.nextFresh());
}

TEST(test_climate_fans_override_beats_fresh_air_cooling_and_spread)
{
    Rig rig(800);
    rig.temperature(400);
    rig.in.fans = {Override::Off, 1000};
    rig.to(27);
    TEST_ASSERT_FALSE(rig.d.fans);
    assertFans(FanReason::Override, rig);
    rig.temperature(220);
    rig.humidity(950);
    rig.in.fans = {Override::Auto, 0};
    rig.to(900);
    TEST_ASSERT_TRUE(rig.d.fans);
    rig.in.fans = {Override::Off, 1000};
    rig.to(901);
    TEST_ASSERT_FALSE(rig.d.fans);
    TEST_ASSERT_EQUAL_UINT32(0, rig.d.freshLeftMs);
    assertHold(FreshHold::Override, rig);
}

TEST(test_climate_fans_forced_off_past_2_h_do_not_stop_misting)
{
    Rig rig(880);
    rig.in.fans = {Override::Off, 1000};
    rig.to(8000);
    TEST_ASSERT_TRUE(rig.nextPulse(300) > 0);
    rig.runOut();
    rig.in.fans = {Override::Auto, 0};
    TEST_ASSERT_TRUE(rig.nextFresh(300) > 0);
}

TEST(test_climate_fans_forced_on_count_as_fresh_air)
{
    Rig rig(950);
    rig.in.fans = {Override::On, 1000};
    rig.to(3000);
    rig.in.fans = {Override::Auto, 0};
    rig.to(3001);
    TEST_ASSERT_TRUE(rig.d.freshDueInMs >= 898000);
    TEST_ASSERT_FALSE(rig.d.fans);
}

TEST(test_climate_mister_override_beats_fresh_air_and_is_not_counted)
{
    Rig rig(950);
    rig.to(900);
    rig.in.mister = {Override::On, 1000};
    rig.to(901);
    TEST_ASSERT_TRUE(rig.d.mister);
    assertReason(MisterReason::Override, rig);
    TEST_ASSERT_TRUE(rig.d.fans);
    rig.humidity(700);
    rig.to(3000);
    TEST_ASSERT_EQUAL_UINT8(0, rig.d.streakPulses);
    TEST_ASSERT_FALSE(rig.d.tankSuspected);
    rig.in.mister = {Override::Auto, 0};
    TEST_ASSERT_UINT32_WITHIN(2, 3180, rig.nextPulse());  // settles first
}

TEST(test_climate_an_override_mid_pulse_drops_it_uncounted)
{
    Rig rig(800);
    rig.to(5);
    rig.in.mister = {Override::Off, 1000};
    rig.to(6);
    TEST_ASSERT_FALSE(rig.d.mister);
    TEST_ASSERT_EQUAL_UINT32(0, rig.d.pulseLengthMs);
    rig.in.mister = {Override::Auto, 0};
    TEST_ASSERT_EQUAL_UINT32(186, rig.nextPulse());
    TEST_ASSERT_EQUAL_UINT8(0, rig.d.streakPulses);
}

// The guard cutting and refusing

TEST(test_climate_a_refused_pulse_waits_then_runs_in_full)
{
    Rig rig(950);
    rig.refuse = true;
    rig.humidity(800);
    rig.to(50);
    TEST_ASSERT_TRUE(rig.d.mister);
    TEST_ASSERT_EQUAL_UINT32(20000, rig.d.pulseLeftMs);
    rig.refuse = false;
    rig.to(69);
    TEST_ASSERT_TRUE(rig.d.mister);
    rig.to(70);
    TEST_ASSERT_FALSE(rig.d.mister);
    TEST_ASSERT_EQUAL_UINT32(20000, rig.d.lastPulseMs);
}

TEST(test_climate_a_pulse_never_let_through_is_dropped_uncounted)
{
    Rig rig(700);
    rig.refuse = true;
    rig.to(89);
    TEST_ASSERT_TRUE(rig.d.mister);
    rig.to(90);
    TEST_ASSERT_FALSE(rig.d.mister);
    TEST_ASSERT_EQUAL_UINT8(0, rig.d.streakPulses);
    TEST_ASSERT_TRUE(rig.d.lastPulseKind == PulseKind::None);
    rig.to(5000);
    TEST_ASSERT_FALSE(rig.d.tankSuspected);
}

TEST(test_climate_a_cut_pulse_ends_and_counts_what_ran)
{
    Rig rig(700);
    rig.to(15);
    rig.refuse = true;
    rig.to(17);
    TEST_ASSERT_FALSE(rig.d.mister);
    TEST_ASSERT_EQUAL_UINT8(1, rig.d.streakPulses);
    TEST_ASSERT_UINT32_WITHIN(1000, 15000, rig.d.streakMs);
    rig.refuse = false;
    TEST_ASSERT_UINT32_WITHIN(1, 196, rig.nextPulse());
}

// Settings changed on the way

TEST(test_climate_a_pulse_keeps_its_length_and_a_wait_takes_the_new_one)
{
    Rig rig(800);
    rig.to(5);
    rig.in.settings.dryPulse = 60;
    rig.to(19);
    TEST_ASSERT_TRUE(rig.d.mister);
    rig.to(20);
    TEST_ASSERT_FALSE(rig.d.mister);
    rig.to(100);
    rig.in.settings.settle = 60;
    rig.to(101);
    TEST_ASSERT_TRUE(rig.d.mister);
    TEST_ASSERT_EQUAL_UINT32(60000, rig.d.pulseLengthMs);
    rig.to(161);
    rig.to(220);
    rig.in.settings.settle = 600;
    rig.to(400);
    TEST_ASSERT_FALSE(rig.d.mister);
    TEST_ASSERT_EQUAL_UINT32(361, rig.d.nextCheckInMs / kS);
}

TEST(test_climate_a_new_target_applies_at_the_next_decision)
{
    Rig rig(800);
    rig.to(100);
    rig.in.settings.target = 800;
    rig.to(600);
    TEST_ASSERT_FALSE(rig.d.mister);
    assertReason(MisterReason::Fine, rig);
}

TEST(test_climate_a_change_in_any_phase_never_stretches_a_pulse_or_run)
{
    ClimateSettings lowest;
    ClimateSettings highest;
    for (const SettingDef& def : kSettings)
    {
        lowest.*def.field = def.min;
        highest.*def.field = def.max;
    }
    // Pulsing, spread, settling, idle, fresh air.
    for (uint32_t at : {5u, 27u, 100u, 500u, 920u})
    {
        for (const ClimateSettings& next : {lowest, highest})
        {
            Rig rig(at > 500 ? 950 : 800);
            rig.to(at);
            const uint32_t pulse = rig.d.pulseLengthMs;
            const uint32_t runBefore = rig.d.freshLeftMs > 0 ? 60000 : 0;
            rig.in.settings = next;
            const uint32_t longest = Climate::sanitized(next, 1000).freshRun * 1000U;
            uint32_t ran = runBefore > 0 ? (at - 900) * 1000 : 0;
            for (uint32_t s = at + 1; s < at + 700; ++s)
            {
                const bool sameRun = rig.d.freshLeftMs > 0;
                rig.to(s);
                if (pulse > 0 && s < at + 60 && rig.d.mister)
                    TEST_ASSERT_TRUE(rig.d.pulseLengthMs <= pulse);
                if (runBefore > 0 && sameRun && rig.d.freshLeftMs > 0) ran += 1000;
                if (runBefore > 0 && rig.d.freshLeftMs == 0) break;
            }
            TEST_ASSERT_TRUE(ran <= (longest > runBefore ? longest : runBefore));
        }
    }
}

TEST(test_climate_a_change_mid_burst_does_not_start_another)
{
    Rig rig(800);
    rig.to(31);  // the burst is over
    rig.in.settings.spreadDelay = 30;
    rig.in.settings.spread = 30;
    for (uint32_t s = 32; s < 100; ++s)
    {
        rig.to(s);
        TEST_ASSERT_FALSE(rig.d.fans);
    }
}

// The sensor's dropouts

TEST(test_climate_a_short_dropout_starts_no_fallback_pulse)
{
    Rig rig(960);
    rig.to(1700);
    rig.sensor(SensorState::Failed);
    rig.to(1701);
    TEST_ASSERT_FALSE(rig.d.mister);
    assertReason(MisterReason::Dropout, rig);
}

TEST(test_climate_a_short_dropout_keeps_cooling_on)
{
    Rig rig(950);
    rig.temperature(360);
    rig.to(1);
    rig.temperature(345);
    rig.to(2);
    rig.sensor(SensorState::Failed);
    rig.to(5);
    assertFans(FanReason::Cooling, rig);
    rig.sensor(SensorState::Ok);
    rig.to(6);
    assertFans(FanReason::Cooling, rig);
    rig.sensor(SensorState::Failed);
    rig.to(186);
    TEST_ASSERT_FALSE(rig.d.fans);
}

TEST(test_climate_an_overdue_run_does_not_start_in_a_dropout)
{
    Rig rig(700);
    rig.in.settings.freshMaxGap = 7320;  // a minute after a pulse ends
    while (rig.ms < 7321000)
    {
        rig.in.refilled = true;
        rig.wait(1);
    }
    TEST_ASSERT_TRUE(rig.d.freshForced);
    TEST_ASSERT_EQUAL_UINT32(0, rig.d.freshLeftMs);
    rig.sensor(SensorState::Failed);
    rig.wait(2);
    TEST_ASSERT_EQUAL_UINT32(0, rig.d.freshLeftMs);
}

TEST(test_climate_fallback_misting_is_at_most_a_thirtieth)
{
    ClimateSettings s;
    s.fallbackPulse = 60;
    s.fallbackInterval = 300;
    TEST_ASSERT_NOT_NULL(Climate::conflict(s, 900));
    TEST_ASSERT_EQUAL_INT32(10, Climate::sanitized(s, 900).fallbackPulse);
    s.fallbackInterval = 1800;
    TEST_ASSERT_NULL(Climate::conflict(s, 900));

    Rig rig(950);
    s.freshInterval = 7200;  // out of the way
    rig.in.settings = s;
    rig.in.fallbackIntervalMs = 300000;  // a learned one is bound too
    rig.sensor(SensorState::Failed);
    const uint32_t first = rig.nextPulse();
    TEST_ASSERT_EQUAL_UINT32(1800, first);
    rig.runOut();
    TEST_ASSERT_EQUAL_UINT32(3600, rig.nextPulse());
}

TEST(test_climate_a_long_fallback_pulse_is_paid_off_before_a_shorter_setting)
{
    Rig rig(950);
    rig.in.settings.fallbackPulse = 60;
    rig.in.settings.fallbackInterval = 1800;
    rig.sensor(SensorState::Failed);
    TEST_ASSERT_EQUAL_UINT32(1800, rig.nextPulse());
    rig.in.settings.fallbackPulse = 10;
    rig.in.settings.fallbackInterval = 300;
    rig.runOut();
    TEST_ASSERT_EQUAL_UINT32(3600, rig.nextPulse());
}

TEST(test_climate_a_fallback_pulse_waits_after_manual_misting)
{
    Rig rig(950);
    rig.sensor(SensorState::Failed);
    rig.in.mister = {Override::On, 1000};
    rig.to(1500);
    rig.in.mister = {};
    TEST_ASSERT_EQUAL_UINT32(1680, rig.nextPulse());
}

TEST(test_climate_check_and_test_times_are_unknown_under_a_mister_override)
{
    Rig rig(800);
    suspect(rig);
    for (Override mode : {Override::On, Override::Off})
    {
        rig.in.mister = {mode, 1000};
        rig.wait(1);
        TEST_ASSERT_EQUAL_UINT32(Climate::kNever, rig.d.nextCheckInMs);
        TEST_ASSERT_EQUAL_UINT32(Climate::kNever, rig.d.testPulseInMs);
    }
}

// What must hold however the sensor flaps.
TEST(test_climate_randomised_flapping)
{
    std::mt19937 random(31012027);
    const auto pick = [&](uint32_t n) { return static_cast<uint32_t>(random() % n); };
    for (uint32_t round = 0; round < 40; ++round)
    {
        Rig rig(static_cast<uint16_t>(600 + pick(350)));
        // Long spells either way, then every rate down to a second.
        const uint32_t longestOk = 1 + pick(round % 2 ? 30 : 600);
        const uint32_t longestOut = 1 + pick(round % 4 < 2 ? 100 : 900);
        uint32_t left = 0;
        bool out = true;
        uint32_t fallbackStartMs = 0;
        uint32_t fallbackOnMs = 0;
        bool fallback = false;
        bool wasMisting = false;
        uint32_t ventMs = 0;
        uint32_t unventedMs = 0;
        for (uint32_t s = 1; s < 90000; ++s)
        {
            if (left == 0)
            {
                out = !out;
                left = 1 + pick(out ? longestOut : longestOk);
            }
            --left;
            rig.sensor(out ? SensorState::Failed : SensorState::Ok);
            rig.humidity(static_cast<uint16_t>(rig.in.reading.humidityTenths));
            rig.in.refilled = pick(1000) == 0;
            rig.refuse = pick(200) == 0;
            rig.to(s);
            const ClimateDecision& d = rig.d;
            if (d.mister && !wasMisting)
            {
                TEST_ASSERT_TRUE(d.sensor != SensorPhase::Holding);
                fallback = d.misterReason == MisterReason::FallbackPulse;
                if (fallback)
                {
                    if (fallbackOnMs > 0)
                        TEST_ASSERT_TRUE(s * 1000 - fallbackStartMs >= 30 * fallbackOnMs);
                    fallbackOnMs = 0;
                }
            }
            if (fallback && wasMisting && !rig.refuse)
            {
                if (fallbackOnMs == 0) fallbackStartMs = (s - 1) * 1000;
                fallbackOnMs += 1000;
            }
            wasMisting = d.mister;

            const bool venting = d.freshLeftMs > 0 || d.fanReason == FanReason::Cooling;
            ventMs = venting ? ventMs + 1000 : 0;
            unventedMs = ventMs >= 60000 ? 0 : unventedMs + 1000;
            // 2 h, a pulse and its wait, and the longest dropout that only holds.
            TEST_ASSERT_TRUE(unventedMs <= (7200 + 90 + 60 + 180 + 60 + 180) * 1000);
        }
    }
}

// Time

TEST(test_climate_late_ticks)
{
    Rig rig(860);
    rig.after(600000);  // the pulse is long over
    TEST_ASSERT_FALSE(rig.d.mister);
    rig.after(600000);
    TEST_ASSERT_TRUE(rig.d.mister || rig.d.freshLeftMs > 0);
    rig.after(100000000);
    rig.after(1);
    TEST_ASSERT_TRUE(rig.d.forcedFreshInMs <= 7200000);
}

TEST(test_climate_long_idle_past_the_wrap_stays_due)
{
    Rig rig(950);
    rig.in.fans = {Override::Off, 1};
    for (uint32_t i = 0; i < 100; ++i) rig.after(100000000);
    TEST_ASSERT_EQUAL_UINT32(0, rig.d.freshDueInMs);
    TEST_ASSERT_EQUAL_UINT32(0, rig.d.forcedFreshInMs);
}

// Random inputs: the invariants hold, and nothing depends on where millis() starts.
static void randomisedRun(bool changeSettings)
{
    std::mt19937 random(20261226);
    const auto pick = [&](uint32_t n) { return static_cast<uint32_t>(random() % n); };
    Rig rig(880);
    Rig wrapped(880, UINT32_MAX - 3000000);
    uint32_t outage = 0;
    uint32_t onMs = 0;          // of the automatic pulse in progress
    uint32_t sinceEndMs = 1e9;  // since the last one ended
    uint32_t ventMs = 0;
    uint32_t unventedMs = 0;
    bool wasPulse = false;
    bool wasVenting = false;
    uint32_t pulses = 0;
    uint32_t runs = 0;

    for (uint32_t i = 0; i < 400000; ++i)
    {
        if (pick(2000) == 0) outage = pick(8);
        ClimateInput in = rig.in;
        if (pick(50) == 0)
        {
            int32_t h = in.reading.humidityTenths + static_cast<int32_t>(pick(41)) - 20;
            if (pick(20) == 0) h = 500 + static_cast<int32_t>(pick(500));
            in.reading.humidityTenths = static_cast<uint16_t>(Climate::clampTo(h, 0, 1000));
        }
        if (pick(3000) == 0) in.reading.temperatureTenths = pick(5) == 0 ? 360 : 220;
        in.reading.state = outage == 1   ? SensorState::Failed
                           : outage == 2 ? SensorState::Waiting
                                         : SensorState::Ok;
        if (changeSettings && pick(3000) == 0)
        {
            const SettingDef& def = kSettings[pick(sizeof(kSettings) / sizeof(*kSettings))];
            in.settings.*def.field =
                def.min + static_cast<int32_t>(pick((def.max - def.min) / def.step + 1)) * def.step;
        }
        if (pick(20000) == 0) in.growActive = !in.growActive;
        if (pick(3000) == 0) in.growActive = true;
        if (pick(5000) == 0) in.fans = {static_cast<Override>(pick(3)), 1000};
        if (pick(5000) == 0) in.mister = {static_cast<Override>(pick(3)), 1000};
        if (pick(1000) == 0) in.fans = in.mister = {};
        in.refilled = pick(20000) == 0;
        in.readingAgeMs = pick(3000);
        const bool refuse = pick(100) == 0;
        const uint32_t delta = pick(500) == 0 ? 1 + pick(30000) : 500 + pick(1000);
        rig.in = wrapped.in = in;
        rig.refuse = wrapped.refuse = refuse;
        const bool misted = rig.d.mister && !refuse;

        rig.after(delta);
        wrapped.after(delta);
        const ClimateDecision& d = rig.d;
        TEST_ASSERT_TRUE(d.fans == wrapped.d.fans && d.mister == wrapped.d.mister);
        TEST_ASSERT_TRUE(d.misterReason == wrapped.d.misterReason);
        TEST_ASSERT_TRUE(d.fanReason == wrapped.d.fanReason);
        TEST_ASSERT_EQUAL_UINT32(d.forcedFreshInMs, wrapped.d.forcedFreshInMs);

        if (!in.growActive)
        {
            TEST_ASSERT_TRUE(in.mister.mode == Override::On || !d.mister);
            TEST_ASSERT_TRUE(in.fans.mode == Override::On || !d.fans);
        }
        const bool pulse = d.mister && in.mister.mode == Override::Auto;
        sinceEndMs = sinceEndMs > 1000000000 ? sinceEndMs : sinceEndMs + delta;
        if (wasPulse && misted) onMs += delta;
        if (pulse)
        {
            TEST_ASSERT_EQUAL_UINT32(0, d.freshLeftMs);
            TEST_ASSERT_TRUE(d.pulseLengthMs > 0 && d.pulseLengthMs <= 120000);
            // It stops asking at the first tick that sees the length reached.
            TEST_ASSERT_TRUE(onMs < d.pulseLengthMs);
            if (!wasPulse)
            {
                const uint32_t settle = Climate::sanitized(in.settings, 1000).settle;
                TEST_ASSERT_TRUE(!in.growActive || sinceEndMs >= settle * 1000);
                ++pulses;
            }
        }
        else
        {
            if (wasPulse) sinceEndMs = 0;
            onMs = 0;
        }
        wasPulse = pulse;

        const bool venting = d.freshLeftMs > 0 || d.fanReason == FanReason::Cooling ||
                             (d.fanReason == FanReason::Override && d.fans);
        if (wasVenting) ventMs += delta;
        wasVenting = venting;
        unventedMs += delta;
        if (ventMs >=
                static_cast<uint32_t>(Climate::sanitized(in.settings, 1000).freshRun) * 1000 ||
            !in.growActive || in.reading.state == SensorState::Waiting ||
            in.fans.mode == Override::Off)
            unventedMs = 0;
        if (!venting) ventMs = 0;
        // 2 h, a pulse with its wait for the guard and to settle, the run, and two late ticks.
        if (!changeSettings)
            TEST_ASSERT_TRUE(unventedMs <= 7200000 + 90000 + 60000 + 180000 + 60000 + 60000);
        if (d.freshLeftMs == 60000) ++runs;
    }
    if (changeSettings) return;
    TEST_ASSERT_TRUE(pulses > 200);
    TEST_ASSERT_TRUE(runs > 100);
}

TEST(test_climate_randomised_run) { randomisedRun(false); }

TEST(test_climate_randomised_run_with_changing_settings) { randomisedRun(true); }

TEST(test_climate_a_learned_interval_is_bounded_as_an_average_whatever_the_pulse)
{
    const struct
    {
        uint32_t learnedMs;
        uint32_t everyMs;
        FallbackSource source;
    } cases[] = {{0, 600000, FallbackSource::Timer},
                 {1000, 600000, FallbackSource::Most},
                 {975000, 975000, FallbackSource::Learned},
                 {UINT32_MAX, 7200000, FallbackSource::Least}};
    for (const auto& c : cases)
    {
        Rig rig(950);
        rig.in.settings.fallbackPulse = 20;
        rig.in.fallbackIntervalMs = c.learnedMs;
        rig.sensor(SensorState::Failed);
        rig.wait(1);
        TEST_ASSERT_EQUAL_UINT32(c.everyMs, rig.d.fallbackEveryMs);
        TEST_ASSERT_TRUE(rig.d.fallbackSource == c.source);
        TEST_ASSERT_EQUAL_UINT32(c.everyMs / 1000, rig.nextPulse(10000));
    }
}

TEST(test_climate_after_a_restart_the_first_blind_pulse_waits_half_an_interval)
{
    for (const uint32_t learnedMs : {0U, 3600000U, 300000U})
    {
        ClimateController controller;
        controller.resume(false);
        ClimateInput in;
        in.growActive = true;
        in.settings.fallbackInterval = 1200;
        in.fallbackIntervalMs = learnedMs;
        in.reading.state = SensorState::Failed;
        uint32_t second = 0;
        for (; second < 10000; ++second)
        {
            in.nowMs = second * 1000;
            if (controller.update(in).mister) break;
        }
        // Never sooner than the ceiling allows, so restarts can't break it.
        TEST_ASSERT_UINT32_WITHIN(1,
                                  learnedMs == 0         ? 600
                                  : learnedMs == 3600000 ? 600
                                                         : 300,
                                  second);
    }
}
