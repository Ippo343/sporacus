#include <unity.h>

#include <vector>

#define TEST_SUITE_NAME "test_event_recorder"
#include "../support/registry.h"
#include "dht11-decoder.h"
#include "event-recorder.h"
#include "fake-sensor.h"

namespace
{
struct Rig
{
    FakeSensor real{Dht11Decoder::kTrustedRange};
    Control control{real, Dht11Decoder::kTrustedRange};
    EventRecorder recorder;
    std::vector<Event> events;
    uint64_t ms = 0;

    Rig()
    {
        real.set(215, 950);
        step(1);
    }

    void step(uint32_t seconds)
    {
        for (uint32_t i = 0; i < seconds * 10; ++i)
        {
            ms += 100;
            control.update(static_cast<uint32_t>(ms));
            recorder.update(ms, control, [this](const Event& e) { events.push_back(e); });
        }
    }

    std::vector<Event> of(EventKind kind) const
    {
        std::vector<Event> found;
        for (const Event& e : events)
            if (e.kind == kind) found.push_back(e);
        return found;
    }
};

void inject(Rig& rig, uint16_t humidityTenths, uint32_t seconds)
{
    rig.control.sensor.injectReading(static_cast<uint32_t>(rig.ms), seconds * 1000, 215,
                                     humidityTenths);
}
}  // namespace

TEST(test_a_pulse_is_logged_with_what_the_relay_did)
{
    Rig rig;
    rig.control.mister.start(static_cast<uint32_t>(rig.ms), 100000);
    rig.step(20);  // boot rest: nothing yet
    TEST_ASSERT_EQUAL_UINT32(0, rig.events.size());
    rig.step(100);
    const std::vector<Event> pulses = rig.of(EventKind::MistPulse);
    TEST_ASSERT_EQUAL_UINT32(1, pulses.size());
    TEST_ASSERT_EQUAL_UINT16(60, pulses[0].value);  // cut by the guard
    TEST_ASSERT_EQUAL_UINT8(0, pulses[0].code);     // the console's
    TEST_ASSERT_FALSE(pulses[0].fake);
}

TEST(test_climate_pulses_and_fan_runs_carry_their_reason)
{
    Rig rig;
    rig.control.grow = true;
    rig.step(40);
    inject(rig, 800, 600);
    rig.step(40);
    TEST_ASSERT_EQUAL_UINT32(1, rig.of(EventKind::GrowStarted).size());
    const std::vector<Event> pulses = rig.of(EventKind::MistPulse);
    TEST_ASSERT_EQUAL_UINT32(1, pulses.size());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(MisterReason::Pulse), pulses[0].code);
    TEST_ASSERT_EQUAL_UINT16(20, pulses[0].value);
    TEST_ASSERT_TRUE(pulses[0].fake);
    bool spread = false;
    for (const Event& e : rig.of(EventKind::FanRun))
        spread = spread || e.code == static_cast<uint8_t>(FanReason::Spread);
    TEST_ASSERT_TRUE(spread);
}

TEST(test_overrides_settings_and_refills)
{
    Rig rig;
    const uint32_t now = static_cast<uint32_t>(rig.ms);
    rig.control.fansOverride.start(now, true, 30000);
    rig.step(10);
    rig.control.fansOverride.start(static_cast<uint32_t>(rig.ms), true, 30000);  // again
    rig.step(40);
    rig.control.settings.target = 880;
    rig.control.refilled();
    rig.step(1);
    TEST_ASSERT_EQUAL_UINT32(2, rig.of(EventKind::OverrideSet).size());
    TEST_ASSERT_EQUAL_UINT8(kOverrideOn, rig.of(EventKind::OverrideSet)[0].code);
    TEST_ASSERT_EQUAL_UINT16(30, rig.of(EventKind::OverrideSet)[0].value);
    TEST_ASSERT_EQUAL_UINT32(1, rig.of(EventKind::OverrideEnded).size());
    const std::vector<Event> changed = rig.of(EventKind::Setting);
    TEST_ASSERT_EQUAL_UINT32(1, changed.size());
    TEST_ASSERT_EQUAL_INT16(900, changed[0].before);
    TEST_ASSERT_EQUAL_INT16(880, changed[0].after);
    TEST_ASSERT_EQUAL_UINT32(1, rig.of(EventKind::Refilled).size());
    const std::vector<Event> runs = rig.of(EventKind::FanRun);
    TEST_ASSERT_EQUAL_UINT32(1, runs.size());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(FanReason::Override), runs[0].code);
    TEST_ASSERT_EQUAL_UINT16(39, runs[0].value);  // 2 s after boot until the end
}

TEST(test_faults_from_a_fake_sensor_are_marked_and_real_ones_are_not)
{
    Rig rig;
    rig.control.sensor.injectFailure(static_cast<uint32_t>(rig.ms), 300000);
    rig.step(310);
    std::vector<Event> raised = rig.of(EventKind::FaultRaised);
    std::vector<Event> cleared = rig.of(EventKind::FaultCleared);
    TEST_ASSERT_EQUAL_UINT32(1, raised.size());
    TEST_ASSERT_EQUAL_UINT32(1, cleared.size());
    TEST_ASSERT_TRUE(raised[0].fake && cleared[0].fake);

    rig.events.clear();
    rig.real.fail();
    rig.step(200);
    raised = rig.of(EventKind::FaultRaised);
    TEST_ASSERT_EQUAL_UINT32(1, raised.size());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Fault::SensorFailed), raised[0].code);
    TEST_ASSERT_FALSE(raised[0].fake);
}

TEST(test_a_mist_run_is_split_when_someone_else_takes_it_over)
{
    Rig rig;
    rig.step(40);
    rig.control.mister.start(static_cast<uint32_t>(rig.ms), 30000);
    rig.step(10);
    rig.control.misterOverride.start(static_cast<uint32_t>(rig.ms), true, 10000);
    rig.step(60);
    const std::vector<Event> pulses = rig.of(EventKind::MistPulse);
    TEST_ASSERT_EQUAL_UINT32(3, pulses.size());
    TEST_ASSERT_EQUAL_UINT8(0, pulses[0].code);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(MisterReason::Override), pulses[1].code);
    TEST_ASSERT_EQUAL_UINT8(0, pulses[2].code);
    TEST_ASSERT_EQUAL_UINT32(30, pulses[0].value + pulses[1].value + pulses[2].value);
}

TEST(test_temperature_alerts_are_logged_once_each_way)
{
    Rig rig;
    rig.control.grow = true;
    rig.real.set(320, 950);
    rig.step(3600);
    rig.real.set(270, 950);
    rig.step(3600);
    const std::vector<Event> raised = rig.of(EventKind::FaultRaised);
    const std::vector<Event> cleared = rig.of(EventKind::FaultCleared);
    TEST_ASSERT_EQUAL_UINT32(1, raised.size());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(Fault::TooHot), raised[0].code);
    TEST_ASSERT_EQUAL_UINT32(1, cleared.size());
    TEST_ASSERT_FALSE(cleared[0].fake);
}

TEST(test_a_real_fault_during_its_test_is_logged_as_real)
{
    Rig rig;
    rig.control.grow = true;
    rig.step(1);
    rig.control.alerts.startTest(Fault::TooHot, 600000);
    rig.real.set(320, 950);
    rig.step(400);
    const std::vector<Event> raised = rig.of(EventKind::FaultRaised);
    TEST_ASSERT_EQUAL_UINT32(2, raised.size());
    TEST_ASSERT_TRUE(raised[0].fake);
    TEST_ASSERT_FALSE(raised[1].fake);
}

TEST(test_a_failed_sensor_is_logged_with_the_blind_misting_it_means)
{
    for (const bool learned : {false, true})
    {
        Rig rig;
        rig.control.grow = true;
        if (learned) TEST_ASSERT_TRUE(rig.control.learner.restore(900, 86400));
        rig.step(10);
        rig.real.fail();
        rig.step(200);
        const std::vector<Event> faults = rig.of(EventKind::FaultRaised);
        TEST_ASSERT_EQUAL_UINT32(1, faults.size());
        TEST_ASSERT_EQUAL_UINT16(learned ? kEventLearned | 16 : 20, faults[0].value);
    }
}
