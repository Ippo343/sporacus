#include <unity.h>

#define TEST_SUITE_NAME "test_mist_learner"
#include "../support/registry.h"
#include "control.h"
#include "fake-sensor.h"

namespace
{
constexpr uint32_t kMinute = 60000;
constexpr uint32_t kHour = 3600000;

struct Feed
{
    MistLearner learner;
    uint32_t ms = UINT32_MAX - kHour;  // wraps on the way

    void operator()(uint32_t durationMs, bool counts, bool mister)
    {
        learner.update(ms, counts, mister);
        ms += durationMs;
        learner.update(ms, false, false);
    }
};

struct Box
{
    FakeSensor real{{200, 900}};
    Control control{real, {200, 900}};
    uint32_t ms = 0;

    Box()
    {
        real.set(215, 950);
        control.grow = true;
        wait(1);
    }
    void wait(uint32_t seconds)
    {
        for (uint32_t i = 0; i < seconds; ++i) control.update(ms += 1000);
    }
    // How much of `seconds` was learned from.
    uint32_t learned(uint32_t seconds)
    {
        const uint32_t before = control.learner.usableS();
        wait(seconds);
        return control.learner.usableS() - before;
    }
};
}  // namespace

TEST(test_learner_needs_six_usable_hours_and_then_repeats_the_same_share)
{
    Feed feed;
    feed(15 * kMinute, true, true);
    feed(5 * kHour, true, false);
    feed(20 * kHour, false, true);  // none of it counts
    TEST_ASSERT_EQUAL_UINT32(0, feed.learner.intervalMs(10000));
    feed(45 * kMinute, true, false);
    // 15 min of mist in 6 h: a 24th of the time.
    TEST_ASSERT_EQUAL_UINT32(6 * 3600, feed.learner.usableS());
    TEST_ASSERT_EQUAL_UINT32(900, feed.learner.mistS());
    TEST_ASSERT_EQUAL_UINT32(240000, feed.learner.intervalMs(10000));
}

TEST(test_learner_keeps_the_last_24_usable_hours)
{
    Feed feed;
    feed(kHour, true, true);
    feed(23 * kHour, true, false);
    TEST_ASSERT_EQUAL_UINT32(3600, feed.learner.mistS());
    feed(1000, true, false);
    TEST_ASSERT_EQUAL_UINT32(0, feed.learner.mistS());
    TEST_ASSERT_EQUAL_UINT32(23 * 3600 + 1, feed.learner.usableS());
    TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, feed.learner.intervalMs(10000));
}

TEST(test_learner_says_once_an_hour_to_save)
{
    Feed feed;
    uint32_t saves = 0;
    for (uint32_t i = 0; i < 10 * 60; ++i)
    {
        feed(kMinute, true, false);
        if (feed.learner.hourDone()) ++saves;
    }
    TEST_ASSERT_EQUAL_UINT32(10, saves);
}

TEST(test_learner_saved_totals_come_back_and_absurd_ones_do_not)
{
    MistLearner learner;
    TEST_ASSERT_TRUE(learner.restore(900, 7 * 3600 + 100));
    TEST_ASSERT_EQUAL_UINT32(7 * 3600 + 100, learner.usableS());
    TEST_ASSERT_UINT32_WITHIN(1, 900, learner.mistS());
    TEST_ASSERT_TRUE(learner.restore(86400, 86400));
    TEST_ASSERT_EQUAL_UINT32(86400, learner.mistS());
    TEST_ASSERT_FALSE(learner.restore(1, 86401));
    TEST_ASSERT_FALSE(learner.restore(101, 100));
    TEST_ASSERT_FALSE(learner.restore(UINT32_MAX, UINT32_MAX));
    TEST_ASSERT_EQUAL_UINT32(0, learner.usableS());
}

TEST(test_learner_counts_only_what_the_controller_did_on_its_own_by_a_working_sensor)
{
    Box box;
    TEST_ASSERT_EQUAL_UINT32(600, box.learned(600));

    box.control.misterOverride.start(box.ms, false, 600000);
    TEST_ASSERT_UINT32_WITHIN(1, 0, box.learned(600));
    TEST_ASSERT_UINT32_WITHIN(3, 420, box.learned(600));  // after the settle time

    box.control.mister.start(box.ms, 60000);
    TEST_ASSERT_UINT32_WITHIN(1, 0, box.learned(60));
    box.wait(200);
    TEST_ASSERT_EQUAL_UINT32(0, box.control.learner.mistS());

    box.control.fansOverride.start(box.ms, true, 600000);
    TEST_ASSERT_UINT32_WITHIN(1, 0, box.learned(600));
    box.wait(200);
    box.control.fans.start(box.ms, 60000);
    TEST_ASSERT_UINT32_WITHIN(1, 0, box.learned(60));
    box.wait(200);

    box.control.sensor.injectReading(box.ms, 600000, 215, 700);
    TEST_ASSERT_UINT32_WITHIN(1, 0, box.learned(600));
    box.wait(200);

    box.real.fail();
    box.wait(1);
    TEST_ASSERT_UINT32_WITHIN(1, 0, box.learned(3600));  // blind pulses and all
    box.real.set(215, 950);
    box.wait(200);
    TEST_ASSERT_UINT32_WITHIN(1, 600, box.learned(600));

    box.control.finishing = true;
    TEST_ASSERT_UINT32_WITHIN(1, 0, box.learned(600));
    box.control.finishing = false;
    box.control.grow = false;
    TEST_ASSERT_UINT32_WITHIN(1, 0, box.learned(600));
}

TEST(test_learner_counts_the_relay_and_stops_for_an_empty_tank)
{
    Box box;
    box.real.set(215, 700);
    box.wait(3600);
    TEST_ASSERT_TRUE(box.control.decision().tankSuspected);
    const uint32_t mist = box.control.learner.mistS();
    TEST_ASSERT_TRUE(mist >= 100 && mist <= 180);        // what it took to notice
    TEST_ASSERT_EQUAL_UINT32(0, box.learned(3 * 3600));  // the test pulses too
    box.control.refilled();
    box.real.set(215, 950);
    box.wait(1000);
    TEST_ASSERT_TRUE(box.learned(600) > 0);
}
