#include <unity.h>

#define TEST_SUITE_NAME "test_control"
#include "../support/registry.h"
#include "control.h"

namespace
{
constexpr TrustedRange kRange = {200, 900};

struct Rig
{
    FakeSensor real{kRange};
    Control control{real, kRange};

    Rig() { real.set(200, 800); }
    GuardResult at(uint32_t nowMs) { return control.update(nowMs); }
};
}  // namespace

TEST(test_requests_join_by_either_asking)
{
    const OutputRequest joined = joinRequests({true, false}, {false, true});
    TEST_ASSERT_TRUE(joined.fans && joined.mister);
    const OutputRequest none = joinRequests({false, false}, {false, false});
    TEST_ASSERT_FALSE(none.fans || none.mister);
}

TEST(test_countdown_stays_stopped_when_millis_comes_round)
{
    Countdown countdown;
    countdown.start(UINT32_MAX - 100, 1000);
    countdown.update(898);
    TEST_ASSERT_TRUE(countdown.running());
    TEST_ASSERT_EQUAL_UINT32(1, countdown.leftMs(898));
    countdown.update(899);
    TEST_ASSERT_FALSE(countdown.running());
    countdown.update(UINT32_MAX - 100);
    TEST_ASSERT_FALSE(countdown.running());
    TEST_ASSERT_EQUAL_UINT32(0, countdown.leftMs(UINT32_MAX - 100));
}

TEST(test_a_fan_request_expires_on_its_own)
{
    Rig rig;
    rig.at(0);
    rig.control.fans.start(3000, 5000);
    TEST_ASSERT_TRUE(rig.at(3000).fans);
    TEST_ASSERT_TRUE(rig.at(7999).fans);
    TEST_ASSERT_FALSE(rig.at(8000).fans);
    TEST_ASSERT_FALSE(rig.control.requested().fans);
}

TEST(test_a_mister_request_goes_through_the_guard)
{
    Rig rig;
    rig.at(0);
    rig.control.mister.start(0, 120000);
    TEST_ASSERT_FALSE(rig.at(29999).mister);
    TEST_ASSERT_TRUE(rig.control.outputs().misterReason == GuardReason::BootRest);
    TEST_ASSERT_TRUE(rig.at(30000).mister);
    TEST_ASSERT_FALSE(rig.at(90000).mister);
    TEST_ASSERT_TRUE(rig.control.outputs().misterReason == GuardReason::MaxRun);
    TEST_ASSERT_TRUE(rig.at(119999).mister == false);
    TEST_ASSERT_FALSE(rig.at(120000).mister);  // rested, but the request has expired
    TEST_ASSERT_FALSE(rig.control.requested().mister);
}

TEST(test_injection_replaces_the_sensor_and_expires)
{
    Rig rig;
    rig.at(0);
    rig.control.sensor.injectReading(1000, 5000, 250, 950);
    TEST_ASSERT_EQUAL_UINT16(950, rig.control.sensor.reading().humidityTenths);
    TEST_ASSERT_TRUE(rig.control.sensor.reading().range == HumidityRange::Above);
    TEST_ASSERT_EQUAL_UINT32(1000, rig.control.sensor.reading().timeMs);
    rig.real.set(200, 700);
    rig.at(5999);
    TEST_ASSERT_TRUE(rig.control.sensor.injected());
    rig.at(6000);
    TEST_ASSERT_FALSE(rig.control.sensor.injected());
    TEST_ASSERT_EQUAL_UINT16(700, rig.control.sensor.reading().humidityTenths);
}

TEST(test_injected_failure_and_return_to_the_real_sensor)
{
    Rig rig;
    rig.at(0);
    rig.control.sensor.injectFailure(0, 1000);
    TEST_ASSERT_TRUE(rig.control.sensor.reading().state == SensorState::Failed);
    rig.control.sensor.clear();
    TEST_ASSERT_TRUE(rig.control.sensor.reading().state == SensorState::Ok);
}
