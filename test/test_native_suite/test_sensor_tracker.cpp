#include <unity.h>

#define TEST_SUITE_NAME "test_sensor_tracker"
#include "../support/registry.h"
#include "sensor-tracker.h"

namespace
{
constexpr uint32_t kSettle = 180000;

struct Rig
{
    SensorTracker tracker;
    SensorTracker::Result at(uint32_t ms, SensorState state, uint32_t settle = kSettle)
    {
        return tracker.update(ms, state, settle);
    }
};

void assertPhase(SensorPhase expected, const SensorTracker::Result& result)
{
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(expected), static_cast<uint8_t>(result.phase));
}
}  // namespace

TEST(test_tracker_waits_for_the_first_reading)
{
    Rig rig;
    assertPhase(SensorPhase::Waiting, rig.at(0, SensorState::Waiting));
    assertPhase(SensorPhase::Waiting, rig.at(10000000, SensorState::Waiting));
    const SensorTracker::Result first = rig.at(10000001, SensorState::Ok);
    assertPhase(SensorPhase::Ok, first);
    TEST_ASSERT_FALSE(first.recovered);
}

TEST(test_tracker_a_sensor_dead_from_the_start_is_gone_after_the_settle_time)
{
    Rig rig;
    assertPhase(SensorPhase::Waiting, rig.at(0, SensorState::Waiting));
    assertPhase(SensorPhase::Holding, rig.at(15000, SensorState::Failed));
    assertPhase(SensorPhase::Holding, rig.at(kSettle - 1, SensorState::Failed));
    assertPhase(SensorPhase::Gone, rig.at(kSettle, SensorState::Failed));
    TEST_ASSERT_TRUE(rig.at(kSettle + 1, SensorState::Ok).recovered);
}

TEST(test_tracker_edges_are_exact_and_recovery_is_reported_once)
{
    Rig rig;
    rig.at(1000, SensorState::Ok);
    assertPhase(SensorPhase::Holding, rig.at(1001, SensorState::Failed));
    assertPhase(SensorPhase::Holding, rig.at(1000 + kSettle - 1, SensorState::Failed));
    assertPhase(SensorPhase::Gone, rig.at(1000 + kSettle, SensorState::Failed));
    assertPhase(SensorPhase::Gone, rig.at(1000 + kSettle + 1, SensorState::Waiting));
    const SensorTracker::Result back = rig.at(1000 + kSettle + 2, SensorState::Ok);
    assertPhase(SensorPhase::Ok, back);
    TEST_ASSERT_TRUE(back.recovered);
    TEST_ASSERT_FALSE(rig.at(1000 + kSettle + 3, SensorState::Ok).recovered);
}

TEST(test_tracker_flapping_at_any_rate)
{
    for (uint32_t failed : {1u, 2u, 30u, 178u, 179u, 180u, 181u, 500u})
    {
        for (uint32_t good : {1u, 2u, 60u, 500u})
        {
            Rig rig;
            uint32_t s = 0;
            rig.at(0, SensorState::Ok);
            for (uint32_t cycle = 0; cycle < 5; ++cycle)
            {
                bool gone = false;
                for (uint32_t i = 1; i <= failed; ++i)
                {
                    const SensorPhase phase = rig.at(++s * 1000, SensorState::Failed).phase;
                    TEST_ASSERT_TRUE(phase == (i < 180 ? SensorPhase::Holding : SensorPhase::Gone));
                    gone = phase == SensorPhase::Gone;
                }
                for (uint32_t i = 0; i < good; ++i)
                {
                    const SensorTracker::Result result = rig.at(++s * 1000, SensorState::Ok);
                    assertPhase(SensorPhase::Ok, result);
                    TEST_ASSERT_TRUE(result.recovered == (gone && i == 0));
                }
            }
        }
    }
}

TEST(test_tracker_is_right_across_the_wrap_and_stays_gone)
{
    Rig rig;
    rig.at(UINT32_MAX - 1000, SensorState::Ok);
    assertPhase(SensorPhase::Holding, rig.at(kSettle - 1002, SensorState::Failed));
    assertPhase(SensorPhase::Gone, rig.at(kSettle - 1001, SensorState::Failed));
    assertPhase(SensorPhase::Gone, rig.at(kSettle - 1002, SensorState::Failed));  // a full turn
}

TEST(test_tracker_takes_a_changed_settle_time)
{
    Rig rig;
    rig.at(0, SensorState::Ok);
    assertPhase(SensorPhase::Holding, rig.at(100000, SensorState::Failed));
    assertPhase(SensorPhase::Gone, rig.at(100001, SensorState::Failed, 60000));
    assertPhase(SensorPhase::Gone, rig.at(100002, SensorState::Failed, 900000));  // latched
    rig.at(100003, SensorState::Ok);
    assertPhase(SensorPhase::Holding, rig.at(400000, SensorState::Failed, 900000));
}
