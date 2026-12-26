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

TEST(test_an_override_mist_asked_during_a_rest_still_runs_its_time)
{
    Rig rig;
    rig.at(0);
    rig.control.misterOverride.start(0, true, 10000);
    uint32_t onMs = 0;
    for (uint32_t ms = 0; ms <= 40000; ms += 100)
        if (rig.at(ms).mister) onMs += 100;
    TEST_ASSERT_EQUAL_UINT32(10000, onMs);
    TEST_ASSERT_TRUE(rig.control.misterOverride.state(40000).mode == Override::Auto);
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

TEST(test_boot_rest_delays_the_first_pulse_without_losing_it)
{
    FakeSensor real(TrustedRange{200, 900});
    real.set(220, 800);
    Control control(real, TrustedRange{200, 900});
    control.grow = true;
    uint32_t onMs = 0;
    for (uint32_t ms = 0; ms <= 100000; ms += 100)
        if (control.update(ms).mister) onMs += 100;
    TEST_ASSERT_EQUAL_UINT32(20000, onMs);
    TEST_ASSERT_EQUAL_UINT32(20000, control.decision().lastPulseMs);
}

TEST(test_a_console_mist_is_settled_after_before_the_controller_mists)
{
    FakeSensor real(TrustedRange{200, 900});
    real.set(220, 950);
    Control control(real, TrustedRange{200, 900});
    control.grow = true;
    control.update(0);
    control.mister.start(40000, 40000);
    for (uint32_t ms = 40000; ms < 80000; ms += 100) control.update(ms);
    real.set(220, 800);
    for (uint32_t ms = 80000; ms < 250000; ms += 100) TEST_ASSERT_FALSE(control.update(ms).mister);
    for (uint32_t ms = 250000; ms < 270000; ms += 100) control.update(ms);
    TEST_ASSERT_TRUE(control.requested().mister);
}
