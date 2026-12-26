#include <unity.h>

#include <cstring>
#include <random>

#define TEST_SUITE_NAME "test_simulator"
#include "../support/registry.h"
#include "simulator.h"

using namespace Sim;

namespace
{
const Scenario& scenario(const char* name)
{
    for (const Scenario& s : kScenarios)
        if (std::strcmp(s.name, name) == 0) return s;
    TEST_FAIL_MESSAGE("no such scenario");
    return kScenarios[0];
}

// What must hold on the relays in every scenario. The limits are PLAN.md's, not the settings'.
void checkSafety(const Stats& s, bool forced = false)
{
    TEST_ASSERT_TRUE(s.longestRunMs <= 60000);
    TEST_ASSERT_TRUE(s.shortestRestMs >= 30000);
    if (s.closestBlindStartsMs != kNone)
        TEST_ASSERT_TRUE(s.closestBlindStartsMs >= 30 * s.longestBlindRunMs);
    TEST_ASSERT_TRUE(s.blindMistMs * 30 <= s.goneMs + 30 * 10000);
    // Fresh air does start while the mister is forced on by hand.
    if (!forced) TEST_ASSERT_TRUE(s.mistInFreshMs == 0);
    // The forced run at 2 h, after a pulse and its wait at most.
    TEST_ASSERT_TRUE(s.longestGapMs <= 2 * kHour + 5 * kMinute);
}

void runChecked(Simulation& sim, const char* name, uint64_t untilMs)
{
    run(sim, scenario(name), untilMs);
    checkSafety(sim.stats);
}

double runsADay(const Stats& s) { return s.freshRuns * static_cast<double>(kDay) / s.growMs; }
}  // namespace

TEST(test_sim_box_stops_misting_when_the_tank_is_empty)
{
    BoxModel box;
    box.tankLeftSeconds = 2;
    for (int32_t i = 0; i < 20; ++i) box.step(0.5, false, true);
    TEST_ASSERT_TRUE(box.tankLeftSeconds == 0);
    TEST_ASSERT_TRUE(box.air.humidity + box.droplets < 55 + 2.1);
}

TEST(test_sim_sensor_rounds_saturates_and_fails_like_a_dht11)
{
    SensorElement element(1);
    element.noiseRh = 0;
    element.offsetRh = 2;
    SimDht11 sensor(element);
    element.felt = {80.4, 21};
    for (uint32_t t = 0; t <= 2000; t += 500) sensor.update(t);
    TEST_ASSERT_EQUAL_UINT16(820, sensor.reading().humidityTenths);
    element.felt = {100, 21};
    for (uint32_t t = 2500; t <= 4000; t += 500) sensor.update(t);
    TEST_ASSERT_EQUAL_UINT16(950, sensor.reading().humidityTenths);
    TEST_ASSERT_TRUE(sensor.reading().range == HumidityRange::Above);
    element.dead = true;
    for (uint32_t t = 4500; t <= 14000; t += 500) sensor.update(t);
    TEST_ASSERT_TRUE(sensor.reading().state == SensorState::Failed);
}

TEST(test_sim_is_reproducible)
{
    Simulation a(7), b(7), c(8);
    runChecked(a, "normal", 6 * kHour);
    runChecked(b, "normal", 6 * kHour);
    runChecked(c, "normal", 6 * kHour);
    TEST_ASSERT_TRUE(a.stats.humiditySum == b.stats.humiditySum);
    TEST_ASSERT_TRUE(a.stats.humiditySum != c.stats.humiditySum);
}

// Requests that never stop, unlike the controller's pulses: the guard cuts and rests them.
TEST(test_sim_forced_misting_is_cut_and_rested_by_the_guard)
{
    Simulation sim;
    run(sim, scenario("manual"), 12 * kHour);
    TEST_ASSERT_TRUE(sim.stats.mistMs > 40 * kMinute);  // the override
    const uint64_t before = sim.stats.mistMs;
    run(sim, scenario("manual"), 12 * kHour + 2 * kMinute);
    TEST_ASSERT_TRUE(sim.stats.mistMs - before >= 90000);  // the console's 120 s, one rest
    checkSafety(sim.stats, true);
}

TEST(test_sim_normal_and_very_dry_rooms_are_kept_humid_and_aired)
{
    Simulation normal, dry;
    runChecked(normal, "normal", 2 * kDay);
    runChecked(dry, "dry", 2 * kDay);
    for (const Stats* s : {&normal.stats, &dry.stats})
    {
        TEST_ASSERT_TRUE(s->averageHumidity() > 88);
        TEST_ASSERT_TRUE(s->share(s->humidMs85) > 90);
        TEST_ASSERT_TRUE(runsADay(*s) > 40);
        TEST_ASSERT_TRUE(s->suspectedMs == 0 && s->goneMs == 0);
    }
    TEST_ASSERT_TRUE(dry.stats.mistMs > normal.stats.mistMs);
}

TEST(test_sim_hot_day_is_vented_and_still_misted)
{
    Simulation sim;
    runChecked(sim, "hot", 2 * kDay);
    TEST_ASSERT_TRUE(sim.stats.maxTemperature > 35);
    TEST_ASSERT_TRUE(sim.stats.fanMs > 2 * 7 * kHour);  // cooling, most of both hot spells
    TEST_ASSERT_TRUE(sim.stats.averageHumidity() > 80);
    TEST_ASSERT_TRUE(sim.stats.suspectedMs == 0);
}

TEST(test_sim_empty_tank_is_noticed_and_the_refill_found)
{
    Simulation sim;
    // With noise, one 1 % flicker clears the alarm (tank_rise is the DHT11's resolution) and the
    // dry misting is two to three times this bound: `simulate tank` shows it.
    sim.element.noiseRh = 0;
    runChecked(sim, "tank", 36 * kHour);
    TEST_ASSERT_TRUE(sim.board->control.decision().tankSuspected);
    // What led to the alarm, then one test pulse an hour.
    TEST_ASSERT_TRUE(sim.stats.dryMistMs < 5 * kMinute + 24 * kMinute);
    runChecked(sim, "tank", 38 * kHour);
    TEST_ASSERT_FALSE(sim.board->control.decision().tankSuspected);
    TEST_ASSERT_TRUE(sim.box.air.humidity > 85);
}

TEST(test_sim_dead_sensor_gets_sparse_blind_misting_and_recovers)
{
    Simulation sim;
    runChecked(sim, "sensor-dies", 3 * kDay);
    TEST_ASSERT_TRUE(sim.stats.goneMs > 47 * kHour);
    TEST_ASSERT_TRUE(sim.stats.blindMistMs >= 48 * 10000);  // at least 10 s an hour
    runChecked(sim, "sensor-dies", 4 * kDay);
    TEST_ASSERT_TRUE(sim.board->control.decision().sensor == SensorPhase::Ok);
    TEST_ASSERT_FALSE(sim.board->control.decision().tankSuspected);
    TEST_ASSERT_TRUE(sim.box.air.humidity > 85);
}

TEST(test_sim_short_dropouts_are_not_a_failure)
{
    Simulation sim;
    runChecked(sim, "dropouts", kDay);
    TEST_ASSERT_TRUE(sim.stats.holdingMs > kHour);
    TEST_ASSERT_TRUE(sim.stats.goneMs == 0);
    TEST_ASSERT_TRUE(sim.stats.averageHumidity() > 88);
    TEST_ASSERT_TRUE(runsADay(sim.stats) > 40);
}

TEST(test_sim_millis_wrap_changes_nothing)
{
    Simulation plain, wrapping(1, scenario("wrap").startMs);
    runChecked(plain, "wrap", 6 * kHour);
    runChecked(wrapping, "wrap", 6 * kHour);
    TEST_ASSERT_TRUE(wrapping.clockMs() < scenario("wrap").startMs);
    TEST_ASSERT_TRUE(plain.stats.humiditySum == wrapping.stats.humiditySum);
    TEST_ASSERT_TRUE(plain.stats.mistMs == wrapping.stats.mistMs);
    TEST_ASSERT_TRUE(plain.stats.fanMs == wrapping.stats.fanMs);
}

TEST(test_sim_without_a_grow_nothing_runs)
{
    Simulation sim;
    runChecked(sim, "no-grow", kDay);
    TEST_ASSERT_TRUE(sim.stats.mistMs == 0 && sim.stats.fanMs == 0);
    runChecked(sim, "no-grow", 2 * kDay);
    TEST_ASSERT_TRUE(sim.stats.mistMs > 0 && sim.stats.freshRuns > 40);
}

TEST(test_sim_box_hovering_under_the_target_still_gets_fresh_air)
{
    Simulation sim;
    runChecked(sim, "hover", kDay);
    TEST_ASSERT_TRUE(sim.stats.share(sim.stats.humidMs90) < 5);
    TEST_ASSERT_TRUE(sim.stats.averageHumidity() > 80);
    TEST_ASSERT_TRUE(runsADay(sim.stats) > 35);
    TEST_ASSERT_TRUE(sim.stats.longestGapMs < 45 * kMinute);
}

TEST(test_sim_settings_apply_mid_run_and_nonsense_is_sanitised)
{
    Simulation sim;
    runChecked(sim, "settings", 12 * kHour);
    const uint32_t before = sim.stats.freshRuns;
    runChecked(sim, "settings", 24 * kHour);
    TEST_ASSERT_TRUE(sim.stats.freshRuns - before > before * 3 / 2);  // twice as often
    runChecked(sim, "settings", 2 * kDay);
    TEST_ASSERT_EQUAL_UINT16(500, sim.board->control.decision().targetTenths);
}

namespace
{
uint32_t count(const Stats& s, Fault fault, AlertMessage::Kind kind)
{
    return s.messages[static_cast<uint8_t>(fault)][static_cast<uint8_t>(kind)];
}
}  // namespace

TEST(test_sim_a_normal_week_with_a_warm_box_sends_nothing)
{
    Simulation sim;
    run(sim, scenario("normal"), 7 * kDay);
    for (uint32_t i = 0; i < kFaultCount; ++i)
    {
        TEST_ASSERT_EQUAL_UINT32(0, sim.stats.alertStarts[i]);
        for (const uint32_t messages : sim.stats.messages[i]) TEST_ASSERT_EQUAL_UINT32(0, messages);
    }
}

TEST(test_sim_an_empty_tank_is_one_alert_despite_sensor_noise)
{
    for (const uint32_t seed : {1U, 2U, 3U})
    {
        Simulation sim(seed);
        run(sim, scenario("tank"), 3 * kDay);
        const Stats& s = sim.stats;
        TEST_ASSERT_EQUAL_UINT32(1, s.alertStarts[static_cast<uint8_t>(Fault::TankEmpty)]);
        TEST_ASSERT_EQUAL_UINT32(1, count(s, Fault::TankEmpty, AlertMessage::Kind::Start));
        TEST_ASSERT_EQUAL_UINT32(1, count(s, Fault::TankEmpty, AlertMessage::Kind::Cleared));
    }
}

TEST(test_sim_a_dead_sensor_is_one_start_and_hourly_reminders)
{
    Simulation sim;
    run(sim, scenario("sensor-dies"), 5 * kDay);
    const Stats& s = sim.stats;
    TEST_ASSERT_EQUAL_UINT32(1, count(s, Fault::SensorFailed, AlertMessage::Kind::Start));
    TEST_ASSERT_EQUAL_UINT32(48, count(s, Fault::SensorFailed, AlertMessage::Kind::Reminder));
    TEST_ASSERT_EQUAL_UINT32(1, count(s, Fault::SensorFailed, AlertMessage::Kind::Cleared));
}

// Power cuts at random moments, half of them in the middle of a write, with the clock back at once,
// later or never. The grow and the settings are saved once and must be there every time.
TEST(test_sim_random_power_cuts_lose_neither_the_grow_nor_the_settings)
{
    for (uint32_t seed = 1; seed <= 3; ++seed)
    {
        std::mt19937 random(seed);
        const auto pick = [&](uint32_t below) { return random() % below; };
        Simulation sim(seed);
        setRoom(sim, 55, 21);
        std::strcpy(sim.board->control.growInfo.name, "g");
        run(sim, scenario("normal"), kMinute);
        int32_t target = 900;

        for (uint32_t cut = 0; cut < 40; ++cut)
        {
            const uint64_t mistBefore = sim.stats.mistMs;
            const uint64_t up = pick(4) == 0 ? 500 + pick(60000) : 20 * kMinute + pick(kHour);
            run(sim, scenario("normal"), sim.timeMs + up);
            if (up >= 20 * kMinute) TEST_ASSERT_TRUE(sim.stats.mistMs > mistBefore);

            int32_t next = target;
            if (pick(2) == 0)
            {
                next = 860 + static_cast<int32_t>(pick(41));
                sim.board->control.settings.target = next;
                sim.saved.store.torn = static_cast<MemStore::Torn>(pick(MemStore::kTorn));
                sim.saved.store.writesLeft = pick(5);
                run(sim, scenario("normal"), sim.timeMs + kSaveMs + kStepMs);
            }
            sim.clockAfterMs = pick(3) == 0 ? 0 : pick(2) == 0 ? 10 * kMinute : kNone;
            sim.powerCut(pick(4) == 0 ? 500 + pick(5000) : kMinute * (1 + pick(120)));

            const Control& control = sim.board->control;
            TEST_ASSERT_TRUE(control.grow);
            TEST_ASSERT_EQUAL_STRING("g", control.growInfo.name);
            TEST_ASSERT_EQUAL_UINT32(1, control.growInfo.id);
            TEST_ASSERT_EQUAL_UINT8(0, control.faults);
            TEST_ASSERT_TRUE(control.settings.target == target || control.settings.target == next);
            target = control.settings.target;
            checkSafety(sim.stats);
        }
    }
}

TEST(test_sim_a_suspected_tank_outlives_a_power_cut)
{
    Simulation sim;
    sim.element.noiseRh = 0;
    runChecked(sim, "tank", 24 * kHour);
    TEST_ASSERT_TRUE(sim.board->control.decision().tankSuspected);
    sim.powerCut(10 * kMinute);
    const uint64_t dry = sim.stats.dryMistMs;
    runChecked(sim, "tank", sim.timeMs + 3 * kHour);
    TEST_ASSERT_TRUE(sim.board->control.decision().tankSuspected);
    TEST_ASSERT_TRUE(sim.stats.dryMistMs - dry <= 4 * kMinute);  // the tests only
}

namespace
{
// Runs a room at `humidity`, with the sensor dead or not.
void live(Simulation& sim, double humidity, bool dead, uint64_t forMs)
{
    for (const uint64_t until = sim.timeMs + forMs; sim.timeMs < until;)
    {
        setRoom(sim, humidity, 21);
        sim.element.dead = dead;
        sim.step();
    }
}
}  // namespace

TEST(test_sim_a_dead_sensor_mists_about_as_much_as_the_day_before)
{
    for (const double room : {55.0, 30.0})
    {
        Simulation sim;
        live(sim, room, false, kDay);
        const uint64_t before = sim.stats.mistMs;
        live(sim, room, false, kDay);
        const uint64_t healthy = sim.stats.mistMs - before;
        live(sim, room, true, kDay);
        const uint64_t blind = sim.stats.mistMs - before - healthy;
        // A very dry room needs more than the ceiling of 2880 s a day.
        const uint64_t expected = healthy < 2880000 ? healthy : 2880000;
        TEST_ASSERT_UINT32_WITHIN(expected / 8, expected, blind);
        TEST_ASSERT_TRUE(sim.box.air.humidity > (room > 50 ? 80 : 65));
        checkSafety(sim.stats);
    }
}

// Cuts while learning, then while blind. What is blind stays between 10 s an hour and 10 s every
// 5 min of the time it had power, and what was learned is not lost.
TEST(test_sim_random_power_cuts_keep_the_learned_misting_and_its_bounds)
{
    for (uint32_t seed = 1; seed <= 3; ++seed)
    {
        std::mt19937 random(seed);
        const auto pick = [&](uint32_t below) { return random() % below; };
        Simulation sim(seed);
        setRoom(sim, 55, 21);
        live(sim, 55, false, kMinute);
        for (uint32_t cut = 0; cut < 12; ++cut)
        {
            live(sim, 55, false, 70 * kMinute + pick(kHour));
            sim.powerCut(kMinute * (1 + pick(60)));
        }
        const uint32_t pulseMs = 10000;
        const uint32_t learned = sim.board->control.learner.intervalMs(pulseMs);
        TEST_ASSERT_TRUE(learned != 0 && learned < 3600000);

        const uint64_t blindBefore = sim.stats.blindMistMs;
        const uint64_t goneBefore = sim.stats.goneMs;
        for (uint32_t cut = 0; cut < 24; ++cut)
        {
            live(sim, 55, true, 40 * kMinute + pick(kHour));
            // Frozen, and after a cut what was saved of it.
            TEST_ASSERT_UINT32_WITHIN(learned / 5, learned,
                                      sim.board->control.learner.intervalMs(pulseMs));
            checkSafety(sim.stats);
            sim.powerCut(pick(2) == 0 ? 500 + pick(5000) : kMinute * (1 + pick(60)));
        }
        const uint64_t blind = sim.stats.blindMistMs - blindBefore;
        const uint64_t gone = sim.stats.goneMs - goneBefore;
        TEST_ASSERT_TRUE(blind * 30 <= gone + 30 * pulseMs);
        TEST_ASSERT_TRUE(blind * 360 >= gone);
    }
}
