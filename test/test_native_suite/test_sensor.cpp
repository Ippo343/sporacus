#include <unity.h>

#define TEST_SUITE_NAME "test_sensor"
#include "../support/registry.h"
#include "fake-sensor.h"
#include "sensor.h"

namespace
{
constexpr TrustedRange kRange = {200, 900};

bool is(const SensorHealth& health, SensorState state) { return health.reading().state == state; }
}  // namespace

TEST(test_humidity_range_limits_are_inside)
{
    TEST_ASSERT_TRUE(classifyHumidity(0, kRange) == HumidityRange::Below);
    TEST_ASSERT_TRUE(classifyHumidity(199, kRange) == HumidityRange::Below);
    TEST_ASSERT_TRUE(classifyHumidity(200, kRange) == HumidityRange::Within);
    TEST_ASSERT_TRUE(classifyHumidity(900, kRange) == HumidityRange::Within);
    TEST_ASSERT_TRUE(classifyHumidity(901, kRange) == HumidityRange::Above);
    TEST_ASSERT_TRUE(classifyHumidity(1000, kRange) == HumidityRange::Above);
}

TEST(test_good_read_is_reported)
{
    SensorHealth health(kRange);
    health.tick(0);
    TEST_ASSERT_TRUE(is(health, SensorState::Waiting));
    health.success(2000, -15, 950);
    const SensorReading& r = health.reading();
    TEST_ASSERT_TRUE(r.state == SensorState::Ok);
    TEST_ASSERT_TRUE(r.range == HumidityRange::Above);
    TEST_ASSERT_EQUAL_INT16(-15, r.temperatureTenths);
    TEST_ASSERT_EQUAL_UINT16(950, r.humidityTenths);
    TEST_ASSERT_EQUAL_UINT32(2000, r.timeMs);
}

TEST(test_isolated_failures_keep_the_last_good_value)
{
    SensorHealth health(kRange);
    health.success(1000, 220, 850);
    for (uint32_t i = 1; i <= 4; ++i) health.failure(1000 + i * 2000);
    TEST_ASSERT_TRUE(is(health, SensorState::Ok));
    TEST_ASSERT_EQUAL_UINT16(850, health.reading().humidityTenths);
    TEST_ASSERT_EQUAL_UINT32(1000, health.reading().timeMs);
}

TEST(test_fifth_failure_in_a_row_fails_the_sensor)
{
    SensorHealth health(kRange);
    health.success(1000, 220, 850);
    for (uint32_t i = 1; i <= 5; ++i) health.failure(1000 + i);
    TEST_ASSERT_TRUE(is(health, SensorState::Failed));
}

TEST(test_a_good_read_restarts_the_failure_count)
{
    SensorHealth health(kRange);
    for (uint32_t round = 0; round < 3; ++round)
    {
        health.success(round * 100, 220, 850);
        for (uint32_t i = 1; i <= 4; ++i) health.failure(round * 100 + i);
    }
    TEST_ASSERT_TRUE(is(health, SensorState::Ok));
}

TEST(test_silence_fails_the_sensor_at_exactly_15_s)
{
    SensorHealth health(kRange);
    health.success(1000, 220, 850);
    health.tick(15999);
    TEST_ASSERT_TRUE(is(health, SensorState::Ok));
    health.tick(16000);
    TEST_ASSERT_TRUE(is(health, SensorState::Failed));
}

TEST(test_never_reading_fails_15_s_after_the_first_tick)
{
    SensorHealth health(kRange);
    health.tick(500);
    health.tick(15499);
    TEST_ASSERT_TRUE(is(health, SensorState::Waiting));
    health.tick(15500);
    TEST_ASSERT_TRUE(is(health, SensorState::Failed));
}

TEST(test_failed_sensor_recovers_on_the_next_good_read)
{
    SensorHealth health(kRange);
    for (uint32_t i = 0; i < 300; ++i) health.failure(i * 2000);
    TEST_ASSERT_TRUE(is(health, SensorState::Failed));
    health.success(600000, 210, 700);
    TEST_ASSERT_TRUE(is(health, SensorState::Ok));
    health.failure(602000);
    TEST_ASSERT_TRUE(is(health, SensorState::Ok));
}

TEST(test_silence_is_timed_across_the_wrap)
{
    SensorHealth health(kRange);
    const uint32_t good = UINT32_MAX - 5000;
    health.success(good, 220, 850);
    health.tick(good + 14999);
    TEST_ASSERT_TRUE(is(health, SensorState::Ok));
    health.tick(good + 15000);
    TEST_ASSERT_TRUE(is(health, SensorState::Failed));
}

TEST(test_failed_stays_failed_when_millis_comes_round_again)
{
    SensorHealth health(kRange);
    health.success(1000, 220, 850);
    health.tick(20000);
    health.tick(1001);
    TEST_ASSERT_TRUE(is(health, SensorState::Failed));
}

TEST(test_fake_sensor_says_what_it_is_told)
{
    FakeSensor fake(kRange);
    SensorSource& source = fake;
    source.update(1);
    TEST_ASSERT_TRUE(source.reading().state == SensorState::Waiting);

    fake.set(235, 150);
    source.update(2000);
    TEST_ASSERT_TRUE(source.reading().state == SensorState::Ok);
    TEST_ASSERT_TRUE(source.reading().range == HumidityRange::Below);
    TEST_ASSERT_EQUAL_INT16(235, source.reading().temperatureTenths);
    TEST_ASSERT_EQUAL_UINT16(150, source.reading().humidityTenths);
    TEST_ASSERT_EQUAL_UINT32(2000, source.reading().timeMs);

    fake.fail();
    source.update(4000);
    TEST_ASSERT_TRUE(source.reading().state == SensorState::Failed);
    TEST_ASSERT_EQUAL_UINT32(2000, source.reading().timeMs);

    fake.set(235, 850);
    source.update(6000);
    TEST_ASSERT_TRUE(source.reading().state == SensorState::Ok);
    TEST_ASSERT_TRUE(source.reading().range == HumidityRange::Within);
}
