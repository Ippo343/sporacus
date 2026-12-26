#include <unity.h>

#define TEST_SUITE_NAME "test_output_guard"
#include "../support/registry.h"
#include "output-guard.h"

namespace
{
constexpr uint32_t kRun = 60000;
constexpr uint32_t kRest = 30000;
constexpr OutputRequest kOff = {false, false};
constexpr OutputRequest kMist = {false, true};
constexpr OutputRequest kFans = {true, false};
constexpr OutputRequest kBoth = {true, true};

// A guard past its boot rest; `now` is the time of the last tick.
struct Ready
{
    OutputGuard guard;
    uint32_t now;

    explicit Ready(uint32_t boot = 0, const GuardLimits& limits = GuardLimits())
        : guard(limits), now(boot + 3600000)
    {
        guard.update(boot, kOff);
        guard.update(now, kOff);
    }
};

// Holds a mister request from `start`, ticking every `step`, and returns how long it stayed on.
uint32_t runLength(OutputGuard& guard, uint32_t start, uint32_t step = 1)
{
    uint32_t elapsed = 0;
    TEST_ASSERT_TRUE(guard.update(start, kMist).mister);
    while (guard.update(start + elapsed, kMist).mister)
    {
        elapsed += step;
        TEST_ASSERT_TRUE(elapsed <= 200000);
    }
    return elapsed;
}

void checkRestsAfterBoot(uint32_t boot)
{
    OutputGuard guard;
    GuardResult r = guard.update(boot, kMist);
    TEST_ASSERT_FALSE(r.mister);
    TEST_ASSERT_TRUE(r.misterReason == GuardReason::BootRest);
    TEST_ASSERT_FALSE(guard.update(boot + kRest - 1, kMist).mister);
    r = guard.update(boot + kRest, kMist);
    TEST_ASSERT_TRUE(r.mister);
    TEST_ASSERT_TRUE(r.misterReason == GuardReason::None);
}
}  // namespace

TEST(test_off_requests_give_off_outputs_without_a_reason)
{
    OutputGuard guard;
    const GuardResult r = guard.update(5, kOff);
    TEST_ASSERT_FALSE(r.fans);
    TEST_ASSERT_FALSE(r.mister);
    TEST_ASSERT_TRUE(r.fansReason == GuardReason::None);
    TEST_ASSERT_TRUE(r.misterReason == GuardReason::None);
}

TEST(test_mister_rests_after_boot) { checkRestsAfterBoot(0); }

TEST(test_boot_rest_starts_at_the_first_tick_and_survives_the_wrap)
{
    checkRestsAfterBoot(123456);
    checkRestsAfterBoot(UINT32_MAX - 10);
}

// Each boot is a new guard: a crash loop faster than the rest never mists.
TEST(test_reboot_loop_never_mists)
{
    for (int32_t boot = 0; boot < 20; ++boot)
    {
        OutputGuard guard;
        for (uint32_t t = 0; t < kRest; t += 100) TEST_ASSERT_FALSE(guard.update(t, kMist).mister);
    }
}

TEST(test_held_request_is_cut_exactly_at_the_limit)
{
    Ready r;
    TEST_ASSERT_TRUE(r.guard.update(r.now, kMist).mister);
    TEST_ASSERT_TRUE(r.guard.update(r.now + kRun - 1, kMist).mister);
    const GuardResult cut = r.guard.update(r.now + kRun, kMist);
    TEST_ASSERT_FALSE(cut.mister);
    TEST_ASSERT_TRUE(cut.misterReason == GuardReason::MaxRun);
}

TEST(test_cut_request_runs_again_only_after_the_rest)
{
    Ready r;
    r.guard.update(r.now, kMist);
    const uint32_t cutAt = r.now + kRun;
    r.guard.update(cutAt, kMist);
    const GuardResult resting = r.guard.update(cutAt + kRest - 1, kMist);
    TEST_ASSERT_FALSE(resting.mister);
    TEST_ASSERT_TRUE(resting.misterReason == GuardReason::MaxRun);
    TEST_ASSERT_TRUE(r.guard.update(cutAt + kRest, kMist).mister);
    // And the second run is limited like the first.
    TEST_ASSERT_TRUE(r.guard.update(cutAt + kRest + kRun - 1, kMist).mister);
    TEST_ASSERT_FALSE(r.guard.update(cutAt + kRest + kRun, kMist).mister);
}

TEST(test_shortest_run_still_needs_a_full_rest)
{
    Ready r;
    r.guard.update(r.now, kMist);
    TEST_ASSERT_FALSE(r.guard.update(r.now + 1, kOff).mister);
    const GuardResult early = r.guard.update(r.now + kRest, kMist);
    TEST_ASSERT_FALSE(early.mister);
    TEST_ASSERT_TRUE(early.misterReason == GuardReason::Rest);
    TEST_ASSERT_TRUE(r.guard.update(r.now + 1 + kRest, kMist).mister);
}

TEST(test_flapping_request_cannot_beat_the_limits)
{
    Ready r;
    uint32_t onMs = 0;
    bool wasOn = false;
    uint32_t offAt = 0;
    uint32_t longest = 0;
    bool ran = false;
    for (uint32_t i = 0; i < 1200000; ++i)
    {
        // Alternates between held long enough to be cut and dropping every third tick.
        const bool wanted = (i / 200000) % 2 ? i % 3 != 0 : i % 79999 != 0;
        const uint32_t now = r.now + i;
        const bool on = r.guard.update(now, {false, wanted}).mister;
        if (on && !wasOn)
        {
            if (ran) TEST_ASSERT_TRUE(now - offAt >= kRest);
            onMs = 0;
        }
        if (on) TEST_ASSERT_TRUE(++onMs <= kRun);
        if (on && onMs > longest) longest = onMs;
        if (!on && wasOn)
        {
            offAt = now;
            ran = true;
        }
        wasOn = on;
    }
    TEST_ASSERT_EQUAL_UINT32(kRun, longest);
}

TEST(test_late_tick_cuts_at_once_and_rests_from_then)
{
    Ready r;
    r.guard.update(r.now, kMist);
    const uint32_t late = r.now + kRun + 90000;
    TEST_ASSERT_FALSE(r.guard.update(late, kMist).mister);
    TEST_ASSERT_FALSE(r.guard.update(late + kRest - 1, kMist).mister);
    TEST_ASSERT_TRUE(r.guard.update(late + kRest, kMist).mister);
}

TEST(test_irregular_ticks_keep_the_limit)
{
    Ready r;
    TEST_ASSERT_EQUAL_UINT32(63000, runLength(r.guard, r.now, 7000));
}

TEST(test_run_and_rest_are_exact_across_the_wrap)
{
    // The run, then the rest, straddles the wrap.
    for (const uint32_t start : {UINT32_MAX - kRun / 2, UINT32_MAX - kRun - kRest / 2, UINT32_MAX})
    {
        OutputGuard guard;
        guard.update(start - 3600000, kOff);
        TEST_ASSERT_EQUAL_UINT32(kRun, runLength(guard, start));
        TEST_ASSERT_FALSE(guard.update(start + kRun + kRest - 1, kMist).mister);
        TEST_ASSERT_TRUE(guard.update(start + kRun + kRest, kMist).mister);
    }
}

// Once rested, no amount of idle time may make it look as if it were resting again.
TEST(test_long_idle_past_the_wrap_is_still_rested)
{
    Ready r;
    r.guard.update(r.now, kBoth);
    r.guard.update(r.now + 5000, kOff);
    uint32_t t = r.now + 5000;
    // 1.5 times the range of millis() in steps of a day or so.
    for (int32_t i = 0; i < 75; ++i) r.guard.update(t += 86000000, kOff);
    // Now just after the old switch-off time, modulo the wrap.
    t = r.now + 5001;
    r.guard.update(t - 1000, kOff);
    const GuardResult result = r.guard.update(t, kBoth);
    TEST_ASSERT_TRUE(result.mister);
    TEST_ASSERT_TRUE(result.fans);
}

TEST(test_fans_have_no_maximum_run)
{
    Ready r;
    for (uint32_t i = 0; i < 1000; ++i)
        TEST_ASSERT_TRUE(r.guard.update(r.now + i * 10000000U, kFans).fans);
}

TEST(test_fans_wait_between_switches_both_ways)
{
    Ready r;
    TEST_ASSERT_TRUE(r.guard.update(r.now, kFans).fans);
    GuardResult result = r.guard.update(r.now + 1999, kOff);
    TEST_ASSERT_TRUE(result.fans);
    TEST_ASSERT_TRUE(result.fansReason == GuardReason::MinSwitch);
    result = r.guard.update(r.now + 2000, kOff);
    TEST_ASSERT_FALSE(result.fans);
    TEST_ASSERT_TRUE(result.fansReason == GuardReason::None);
    result = r.guard.update(r.now + 3999, kFans);
    TEST_ASSERT_FALSE(result.fans);
    TEST_ASSERT_TRUE(result.fansReason == GuardReason::MinSwitch);
    TEST_ASSERT_TRUE(r.guard.update(r.now + 4000, kFans).fans);
}

TEST(test_fans_wait_after_boot)
{
    OutputGuard guard;
    TEST_ASSERT_FALSE(guard.update(100, kFans).fans);
    TEST_ASSERT_FALSE(guard.update(2099, kFans).fans);
    TEST_ASSERT_TRUE(guard.update(2100, kFans).fans);
}

TEST(test_flapping_fan_request_cannot_chatter)
{
    Ready r;
    bool was = false;
    uint32_t switchedAt = 0;
    int32_t switches = 0;
    for (uint32_t i = 0; i < 60000; ++i)
    {
        const bool on = r.guard.update(r.now + i, {i % 2 == 0, false}).fans;
        if (on == was) continue;
        if (switches++ > 0) TEST_ASSERT_TRUE(i - switchedAt >= 2000);
        switchedAt = i;
        was = on;
    }
    TEST_ASSERT_TRUE(switches > 1);
}

TEST(test_fan_minimum_never_delays_the_mister_off)
{
    Ready r;
    r.guard.update(r.now, kBoth);
    const GuardResult result = r.guard.update(r.now + 1, kOff);
    TEST_ASSERT_TRUE(result.fans);
    TEST_ASSERT_FALSE(result.mister);
}

TEST(test_configured_limits_apply)
{
    Ready r(0, {5000, 15000, 4000});
    r.guard.update(r.now, kFans);
    TEST_ASSERT_TRUE(r.guard.update(r.now + 3999, kOff).fans);
    TEST_ASSERT_FALSE(r.guard.update(r.now + 4000, kOff).fans);
    TEST_ASSERT_EQUAL_UINT32(5000, runLength(r.guard, r.now + 4000));
    TEST_ASSERT_FALSE(r.guard.update(r.now + 9000 + 14999, kMist).mister);
    TEST_ASSERT_TRUE(r.guard.update(r.now + 9000 + 15000, kMist).mister);
}

TEST(test_no_config_exceeds_the_hard_limits)
{
    Ready r(0, {UINT32_MAX, 0, 0});
    TEST_ASSERT_EQUAL_UINT32(120000, runLength(r.guard, r.now));
    TEST_ASSERT_FALSE(r.guard.update(r.now + 120000 + 9999, kMist).mister);
    TEST_ASSERT_TRUE(r.guard.update(r.now + 120000 + 10000, kMist).mister);
    r.guard.update(r.now + 200000, kFans);
    TEST_ASSERT_TRUE(r.guard.update(r.now + 201999, kOff).fans);
}

TEST(test_no_config_shortens_the_run_to_nothing)
{
    Ready r(0, {0, 0, 0});
    TEST_ASSERT_EQUAL_UINT32(1000, runLength(r.guard, r.now));
}

TEST(test_absurdly_long_waits_are_capped_at_an_hour)
{
    OutputGuard guard({kRun, UINT32_MAX, UINT32_MAX});
    guard.update(0, kBoth);
    const GuardResult result = guard.update(3600000, kBoth);
    TEST_ASSERT_TRUE(result.mister);
    TEST_ASSERT_TRUE(result.fans);
}

TEST(test_guard_new_limits_only_tighten_the_run_and_rest_in_progress)
{
    Ready ready;
    OutputGuard& guard = ready.guard;
    uint32_t now = ready.now;
    const auto on = [&](uint32_t atMs) { return guard.update(atMs, {false, true}).mister; };
    TEST_ASSERT_TRUE(on(now));
    guard.setMisterLimits(120000, 30000);  // longer: not for this run
    TEST_ASSERT_TRUE(on(now + 59999));
    TEST_ASSERT_FALSE(on(now + 60000));
    now += 60000;
    guard.setMisterLimits(120000, 10000);  // shorter: not for this rest
    TEST_ASSERT_FALSE(on(now + 29999));
    TEST_ASSERT_TRUE(on(now + 30000));
    now += 30000;
    guard.setMisterLimits(20000, 10000);  // shorter run: at once
    TEST_ASSERT_TRUE(on(now + 19999));
    TEST_ASSERT_FALSE(on(now + 20000));
    now += 20000;
    guard.setMisterLimits(500000, 40000);  // longer rest: also now
    TEST_ASSERT_FALSE(on(now + 39999));
    TEST_ASSERT_TRUE(on(now + 40000));
    now += 40000;
    TEST_ASSERT_TRUE(on(now + 119999));
    TEST_ASSERT_FALSE(on(now + 120000));
    guard.setMisterLimits(60000, 1);  // never below 10 s
    now += 120000 + 40000;
    TEST_ASSERT_TRUE(on(now));
    TEST_ASSERT_FALSE(on(now + 60000));
    TEST_ASSERT_TRUE(on(now + 100000));
}
