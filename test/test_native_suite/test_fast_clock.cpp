#include <unity.h>

#include <string>

#define TEST_SUITE_NAME "test_fast_clock"
#include "../support/grow-rig.h"
#include "../support/registry.h"
#include "../support/sim-history.h"
#include "console.h"
#include "event-recorder.h"
#include "outage.h"
#include "status-light.h"

namespace
{
constexpr uint32_t kDayMs = 86400000;

// The real sensor, noting when it was last given the time.
struct Noted : SensorSource
{
    FakeSensor inner{GrowRig::kRange};
    uint32_t atMs = 0;

    void update(uint32_t nowMs) override
    {
        atMs = nowMs;
        inner.update(nowMs);
    }
    const SensorReading& reading() const override { return inner.reading(); }
};

struct Rig
{
    Noted real;
    Control control{real, GrowRig::kRange};
    SimGrows grows{control};
    uint32_t nowMs;
    Console::Action action = Console::Action::None;

    explicit Rig(uint32_t startMs = 0, bool looped = true) : nowMs(startMs)
    {
        real.inner.set(215, 800);
        if (looped) control.update(nowMs);
    }
    std::string run(const std::string& line)
    {
        char out[Console::kReplySize] = {};
        const Console::DeviceInfo info{"v1",    "power-on", 1234, "none",          nullptr,
                                       nullptr, nullptr,    0,    &grows.lifecycle};
        action = Console::handle(line.c_str(), nowMs, control, info, out, sizeof(out));
        control.update(nowMs);
        grows.loop(nowMs / 1000);
        return out;
    }
    bool ok(const std::string& line) { return run(line).rfind("{\"ok\":true", 0) == 0; }
    bool refused(const std::string& line, const char* why)
    {
        const std::string reply = run(line);
        return reply.rfind("{\"ok\":false", 0) == 0 && reply.find(why) != std::string::npos;
    }
    // Real time passing, with loops `loopMs` apart; false if a relay was asked on.
    bool pass(uint32_t ms, uint32_t loopMs = 2)
    {
        bool quiet = true;
        for (uint32_t i = 0; i < ms / loopMs; ++i)
        {
            const GuardResult got = control.update(nowMs += loopMs);
            // A request the guard refused would say why.
            quiet = quiet && !got.fans && !got.mister && got.misterReason == GuardReason::None &&
                    got.fansReason == GuardReason::None;
        }
        return quiet;
    }
};
}  // namespace

TEST(test_fast_clock_is_refused_without_a_fake_reading_or_on_a_grow)
{
    Rig rig;
    TEST_ASSERT_TRUE(rig.refused("clock fast 60", "fake reading"));
    TEST_ASSERT_TRUE(rig.ok("inject reading 22 80"));
    TEST_ASSERT_TRUE(rig.refused("clock fast 1", "2 to 600"));
    TEST_ASSERT_TRUE(rig.refused("clock fast 601", "2 to 600"));
    TEST_ASSERT_TRUE(rig.ok("grow on"));
    TEST_ASSERT_TRUE(rig.refused("clock fast 60", "a grow is on"));
    rig.control.finishing = true;
    TEST_ASSERT_TRUE(rig.refused("clock fast 60 yes", "finished"));
    rig.control.finishing = false;
    TEST_ASSERT_FALSE(rig.control.fast.on());
    TEST_ASSERT_TRUE(rig.ok("clock fast 60 yes"));
    TEST_ASSERT_TRUE(rig.refused("clock fast 90", "already"));
    TEST_ASSERT_TRUE(rig.control.grow);
}

TEST(test_fast_clock_never_asks_the_relays_on_whatever_is_commanded)
{
    Rig rig;
    rig.pass(3000);
    TEST_ASSERT_TRUE(rig.ok("fans on 600"));
    TEST_ASSERT_TRUE(rig.ok("inject reading 22 70"));
    TEST_ASSERT_TRUE(rig.control.relays().fans);
    TEST_ASSERT_TRUE(rig.ok("clock fast 600"));
    rig.pass(3000);  // the guard holds the fans for up to 2 s
    for (const char* command :
         {"override fans on 3600", "override mister on 3600", "mister on 120", "fans on 600",
          "refilled", "inject reading 45 30", "inject fail", "inject reading 22 70"})
    {
        TEST_ASSERT_TRUE_MESSAGE(rig.ok(command), command);
        TEST_ASSERT_TRUE_MESSAGE(rig.pass(20000), command);
    }
    TEST_ASSERT_TRUE(rig.control.fast.totals().mistMs > 0);
    TEST_ASSERT_TRUE(rig.control.fast.totals().fanMs > 0);
    TEST_ASSERT_TRUE(StatusLight::state(rig.control, false) != Light::Misting);
    TEST_ASSERT_TRUE(StatusLight::state(rig.control, false) != Light::Fans);
    TEST_ASSERT_TRUE(rig.run("outputs").find("\"relay\":true") == std::string::npos);
}

TEST(test_fast_clock_refuses_what_is_saved_and_keeps_the_fake_reading)
{
    Rig rig;
    TEST_ASSERT_TRUE(rig.ok("inject reading 22 70 5"));
    TEST_ASSERT_TRUE(rig.ok("clock fast 600"));
    for (const char* command :
         {"set rest 40", "set defaults yes", "grow on", "grow start x", "grow stop yes",
          "note add x", "history clear yes", "history fill events 1", "alerts test hot",
          "telegram off", "wifi portal", "name new", "time set 1800000000", "timezone UTC",
          "light misting", "inject off"})
        TEST_ASSERT_TRUE_MESSAGE(rig.refused(command, "fast clock"), command);
    TEST_ASSERT_TRUE(rig.refused("inject reading 22 80 5", "until replaced"));
    for (const char* command : {"status", "sensor", "outputs", "climate", "explain", "rules 1",
                                "grow", "settings", "settings rest", "alerts", "light", "clock"})
        TEST_ASSERT_TRUE_MESSAGE(rig.ok(command), command);
    rig.pass(20000);  // over 3 hours of control time
    TEST_ASSERT_TRUE(rig.control.sensor.injected());
    TEST_ASSERT_TRUE(rig.run("status").find("\"inject_left_s\":null") != std::string::npos);
    TEST_ASSERT_FALSE(rig.control.grow);
    TEST_ASSERT_TRUE(rig.run("explain").find("fast clock") != std::string::npos);
}

TEST(test_fast_clock_writes_nothing)
{
    GrowRig::Media media;
    GrowRig::Power power;
    GrowRig::Board board{media, power};
    EventRecorder events;
    uint32_t logged = 0;
    // main.cpp's loop. The history's own feed is the device half's, which looks at fast.on()
    // itself.
    const auto turn = [&]
    {
        Control& control = board.control;
        control.update(++board.uptimeS * 1000);
        board.persistence.update(control, {board.uptimeS, 0, board.history.boot(), 0});
        board.lifecycle.update(board.uptimeS);
        board.persistence.save(control);
        board.grows_.window(board.worker.window());
        events.update(board.uptimeS * 1000ULL, board.control, [&](const Event&) { ++logged; });
    };
    TEST_ASSERT_NULL(board.lifecycle.start("g"));
    for (uint32_t i = 0; i < 40; ++i) turn();
    board.control.sensor.injectReading(board.uptimeS * 1000, 600000, 220, 700);
    turn();
    const uint32_t before = logged;
    const uint32_t id = board.control.growInfo.id;

    power.left = 1000000;  // counts every write of flash and NVS
    board.control.startFast(board.uptimeS * 1000, 600);
    board.control.settings.misterRest = 45;  // whoever got one through
    for (uint32_t i = 0; i < 1800; ++i) turn();
    TEST_ASSERT_TRUE(board.control.fast.totals().pulses > 0);
    TEST_ASSERT_EQUAL_UINT32(1000000, power.left);
    TEST_ASSERT_EQUAL_UINT32(before, logged);
    TEST_ASSERT_EQUAL_UINT32(id, board.control.growInfo.id);
}

TEST(test_fast_clock_decides_over_a_day_as_at_normal_speed)
{
    Rig normal(0, false);  // so that both guards see their first loop at the same time
    Rig fast(0, false);
    for (Rig* rig : {&normal, &fast}) rig->control.sensor.injectReading(0, UINT32_MAX, 220, 800);
    normal.control.grow = true;
    fast.control.startFast(0, 600);

    uint32_t timeMs = 0;
    uint32_t differed = 0;
    uint32_t hour = 0;
    while (timeMs < kDayMs)
    {
        fast.control.update(fast.nowMs += 5);
        while (timeMs < fast.control.fast.timeMs()) normal.control.update(timeMs += 100);
        const ClimateDecision& a = normal.control.decision();
        const ClimateDecision& b = fast.control.decision();
        const GuardResult& x = normal.control.outputs();
        const GuardResult& y = fast.control.outputs();
        differed += a.misterReason != b.misterReason || a.fanReason != b.fanReason ||
                    x.mister != y.mister || x.fans != y.fans;
        if (timeMs / 3600000 == hour) continue;
        // Wetter and drier by turns, so that the tank does not count as empty.
        const uint16_t humidity = ++hour % 3 == 0 ? 950 : 800;
        for (Rig* rig : {&normal, &fast})
            rig->control.sensor.injectReading(timeMs, UINT32_MAX, 220, humidity);
    }
    TEST_ASSERT_EQUAL_UINT32(0, differed);
    TEST_ASSERT_TRUE(fast.control.fast.totals().pulses > 20);
    TEST_ASSERT_TRUE(fast.control.fast.totals().freshRuns > 10);
    TEST_ASSERT_EQUAL_UINT32(600, fast.control.fast.reached());
}

TEST(test_fast_clock_goes_on_over_a_millis_wrap)
{
    Rig rig(UINT32_MAX - 5000);
    TEST_ASSERT_TRUE(rig.ok("inject reading 22 95"));
    TEST_ASSERT_TRUE(rig.ok("clock fast 600"));
    TEST_ASSERT_TRUE(rig.pass(144000));  // a day
    TEST_ASSERT_UINT32_WITHIN(2, 86400, rig.control.fast.elapsedMs() / 1000);
    TEST_ASSERT_UINT32_WITHIN(4, 45, rig.control.fast.totals().freshRuns);
    TEST_ASSERT_EQUAL_UINT32(0, rig.control.fast.totals().pulses);
}

TEST(test_fast_clock_steps_are_small_and_bounded_and_the_real_sensor_keeps_real_time)
{
    FastClock clock;
    clock.start(1000, 600);
    uint32_t last = 1000;
    uint32_t steps = 0;
    const auto step = [&](uint32_t ms)
    {
        TEST_ASSERT_EQUAL_UINT32(FastClock::kStepMs, ms - last);
        last = ms;
        ++steps;
    };
    clock.run(61000, step);  // a loop that stalled for a minute
    TEST_ASSERT_EQUAL_UINT32(FastClock::kMaxSteps, steps);
    for (uint32_t i = 1; i <= 10; ++i) clock.run(61000 + i * 100, step);
    TEST_ASSERT_EQUAL_UINT32(11 * FastClock::kMaxSteps, steps);
    TEST_ASSERT_TRUE(clock.reached() < 10);  // and says so

    Rig rig;
    TEST_ASSERT_TRUE(rig.ok("inject reading 22 80"));
    TEST_ASSERT_TRUE(rig.ok("clock fast 600"));
    rig.pass(1000);
    TEST_ASSERT_EQUAL_UINT32(rig.nowMs, rig.real.atMs);
    TEST_ASSERT_TRUE(rig.control.fast.timeMs() > rig.nowMs);
}

TEST(test_leaving_the_fast_clock_is_a_restart_and_it_ends_by_itself)
{
    Rig rig;
    TEST_ASSERT_TRUE(rig.ok("clock normal"));
    TEST_ASSERT_TRUE(rig.action == Console::Action::None);
    TEST_ASSERT_TRUE(rig.ok("inject reading 22 80"));
    TEST_ASSERT_TRUE(rig.ok("clock fast 2"));
    TEST_ASSERT_TRUE(rig.ok("clock normal"));
    TEST_ASSERT_TRUE(rig.action == Console::Action::Reboot);
    TEST_ASSERT_TRUE(rig.control.fast.on());  // until the restart
    TEST_ASSERT_TRUE(rig.pass(FastClock::kMaxRealMs - 2));
    TEST_ASSERT_FALSE(rig.control.fast.over());
    TEST_ASSERT_TRUE(rig.pass(2));
    TEST_ASSERT_TRUE(rig.control.fast.over());
    const uint32_t ended = rig.control.fast.timeMs();
    TEST_ASSERT_TRUE(rig.pass(10000));
    TEST_ASSERT_EQUAL_UINT32(ended, rig.control.fast.timeMs());
}

TEST(test_the_gap_the_fast_clock_leaves_is_no_outage)
{
    Rig rig;
    PastTime past;
    past.any = true;
    past.unixS = GrowRig::kUnix;
    const uint32_t laterS = GrowRig::kUnix + 1800;
    struct Start
    {
        bool powerLost, leftFast;
        OutageState expected;
    };
    for (const Start& start :
         {Start{false, false, OutageState::Known}, Start{false, true, OutageState::None},
          Start{true, true, OutageState::Unknown}})
    {
        OutageWatch watch;
        watch.begin(start.powerLost, rig.control, start.leftFast);
        watch.update(rig.control, &past, laterS, 1);
        TEST_ASSERT_TRUE(rig.control.outage.state == start.expected);
        TEST_ASSERT_TRUE(rig.control.outage.undatable == (start.powerLost && start.leftFast));
    }
}
