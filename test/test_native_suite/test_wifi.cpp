#include <unity.h>

#include <string>
#include <vector>

#define TEST_SUITE_NAME "test_wifi"
#include "../support/registry.h"
#include "wifi-connection.h"
#include "wifi-networks.h"

namespace
{
// The radio and the clock: joins never answer unless the test says so.
struct Rig
{
    WifiConnection wifi;
    uint32_t start;
    uint32_t nowMs;
    uint32_t networks = 1;
    bool linked = false;
    std::vector<uint32_t> joins;   // seconds since start
    std::vector<int32_t> indexes;  // which network
    uint32_t apAt = UINT32_MAX;

    explicit Rig(uint32_t startMs = 0) : start(startMs), nowMs(startMs) {}

    WifiConnection::Step tick(JoinFailure failure = JoinFailure::None, bool mayStart = true)
    {
        const WifiConnection::Step step = wifi.tick(nowMs, networks, linked, failure, mayStart);
        if (step.join >= 0)
        {
            joins.push_back((nowMs - start) / 1000);
            indexes.push_back(step.join);
        }
        if (wifi.accessPoint() && apAt == UINT32_MAX) apAt = (nowMs - start) / 1000;
        return step;
    }
    void run(uint32_t seconds)
    {
        for (uint32_t i = 0; i < seconds; ++i)
        {
            tick();
            nowMs += 1000;
        }
    }
};

void assertJoins(const Rig& rig, const std::vector<uint32_t>& expected)
{
    TEST_ASSERT_EQUAL_UINT32(expected.size(), rig.joins.size());
    for (size_t i = 0; i < expected.size(); ++i)
        TEST_ASSERT_EQUAL_UINT32(expected[i], rig.joins[i]);
}

const std::vector<uint32_t> kSchedule = {0,   60,  120, 180, 240,  300,  360,  420,
                                         480, 540, 600, 900, 1200, 1500, 1800, 2100};
}  // namespace

TEST(test_schedule_at_start)
{
    Rig rig;
    rig.run(2101);
    assertJoins(rig, kSchedule);
}

TEST(test_schedule_across_the_millis_wrap)
{
    for (const uint32_t start : {UINT32_MAX - 500, UINT32_MAX - 700000, UINT32_MAX - 1500000})
    {
        Rig rig(start);
        rig.run(2101);
        assertJoins(rig, kSchedule);
    }
}

TEST(test_schedule_goes_on_for_weeks)
{
    Rig rig;
    rig.run(60 * 86400);
    TEST_ASSERT_EQUAL_UINT32(11 + (60 * 86400 - 600 - 1) / 300, rig.joins.size());
}

TEST(test_schedule_starts_again_when_the_connection_is_lost)
{
    Rig rig;
    rig.run(5);
    rig.linked = true;
    rig.run(5000);
    TEST_ASSERT_TRUE(rig.wifi.online());
    rig.linked = false;
    rig.joins.clear();
    rig.start = rig.nowMs;
    rig.run(2101);
    assertJoins(rig, kSchedule);
}

TEST(test_a_round_tries_each_network_once_and_records_why)
{
    Rig rig;
    rig.networks = 3;
    rig.tick();
    rig.nowMs += 2000;
    TEST_ASSERT_EQUAL_INT8(1, rig.tick(JoinFailure::WrongPassword).join);
    rig.nowMs += 2000;
    WifiConnection::Step step = rig.tick(JoinFailure::NotFound);
    TEST_ASSERT_TRUE(step.leave);
    TEST_ASSERT_EQUAL_INT8(2, step.join);
    rig.nowMs += WifiConnection::kJoinMs - 1;
    TEST_ASSERT_FALSE(rig.tick().leave);
    rig.nowMs += 1;
    step = rig.tick();
    TEST_ASSERT_TRUE(step.leave);
    TEST_ASSERT_EQUAL_INT8(-1, step.join);
    TEST_ASSERT_TRUE(rig.wifi.result(0) == JoinFailure::WrongPassword);
    TEST_ASSERT_TRUE(rig.wifi.result(1) == JoinFailure::NotFound);
    TEST_ASSERT_TRUE(rig.wifi.result(2) == JoinFailure::Timeout);
}

TEST(test_disconnect_reasons)
{
    TEST_ASSERT_TRUE(joinFailure(201) == JoinFailure::NotFound);
    TEST_ASSERT_TRUE(joinFailure(15) == JoinFailure::WrongPassword);
    TEST_ASSERT_TRUE(joinFailure(202) == JoinFailure::WrongPassword);
    TEST_ASSERT_TRUE(joinFailure(8) == JoinFailure::None);
    TEST_ASSERT_TRUE(joinFailure(1) == JoinFailure::Other);
}

TEST(test_access_point_with_nothing_saved)
{
    Rig rig;
    rig.networks = 0;
    rig.run(10000);
    TEST_ASSERT_EQUAL_UINT32(0, rig.apAt);
    assertJoins(rig, {});

    rig.networks = 1;
    rig.wifi.restart(rig.nowMs);
    rig.start = rig.nowMs;
    rig.run(61);
    assertJoins(rig, {0, 60});
    TEST_ASSERT_TRUE(rig.wifi.accessPoint());
}

TEST(test_access_point_after_the_first_failed_round)
{
    Rig rig;
    rig.networks = 2;
    rig.run(15);
    TEST_ASSERT_FALSE(rig.wifi.accessPoint());
    rig.run(20);
    TEST_ASSERT_EQUAL_UINT32(30, rig.apAt);
}

TEST(test_access_point_a_minute_after_a_loss_and_gone_when_connected)
{
    Rig rig;
    rig.linked = true;
    rig.run(100);
    TEST_ASSERT_FALSE(rig.wifi.accessPoint());
    rig.linked = false;
    rig.start = rig.nowMs;
    rig.run(120);
    TEST_ASSERT_EQUAL_UINT32(60, rig.apAt);
    rig.linked = true;
    rig.run(1);
    TEST_ASSERT_FALSE(rig.wifi.accessPoint());
    // A short dropout never raises it.
    rig.linked = false;
    rig.run(59);
    rig.linked = true;
    rig.run(1);
    TEST_ASSERT_FALSE(rig.wifi.accessPoint());
}

TEST(test_the_access_point_stays_a_moment_for_who_is_setting_up)
{
    Rig rig;
    rig.run(70);
    rig.wifi.portalActivity(rig.nowMs);
    rig.linked = true;
    rig.run(30);
    TEST_ASSERT_TRUE(rig.wifi.accessPoint());
    rig.run(1);
    TEST_ASSERT_FALSE(rig.wifi.accessPoint());
}

TEST(test_portal_use_holds_retries_back)
{
    Rig rig(UINT32_MAX - 200000);
    rig.run(20);
    TEST_ASSERT_TRUE(rig.wifi.accessPoint());
    rig.joins.clear();
    for (uint32_t i = 0; i < 20; ++i)  // used every 30 s for 10 minutes
    {
        rig.wifi.portalActivity(rig.nowMs);
        rig.run(30);
    }
    assertJoins(rig, {});
    TEST_ASSERT_TRUE(rig.wifi.held());
    rig.run(400);
    // Last activity at 590 s: held up to 890 s, then tried at once, and on the schedule again.
    assertJoins(rig, {890, 906});  // 900 was due while the first still ran
}

TEST(test_portal_activity_without_the_access_point_holds_nothing)
{
    Rig rig;
    rig.linked = true;
    rig.run(10);
    rig.linked = false;
    rig.wifi.portalActivity(rig.nowMs);
    rig.start = rig.nowMs;
    rig.run(1);
    assertJoins(rig, {0});
}

TEST(test_a_network_added_on_the_setup_page_is_tried_at_once)
{
    Rig rig;
    rig.networks = 0;
    rig.run(10);
    rig.wifi.portalActivity(rig.nowMs);
    rig.networks = 1;
    rig.wifi.restart(rig.nowMs);
    rig.start = rig.nowMs;
    rig.run(200);
    assertJoins(rig, {0});
}

TEST(test_a_change_of_networks_abandons_the_attempt)
{
    Rig rig;
    rig.tick();
    rig.wifi.restart(rig.nowMs);
    const WifiConnection::Step step = rig.tick();
    TEST_ASSERT_TRUE(step.leave);
    TEST_ASSERT_EQUAL_INT8(0, step.join);
}

TEST(test_a_scan_delays_a_round)
{
    Rig rig;
    TEST_ASSERT_EQUAL_INT8(-1, rig.tick(JoinFailure::None, false).join);
    rig.nowMs += 3000;
    TEST_ASSERT_EQUAL_INT8(0, rig.tick().join);
}

TEST(test_saved_networks_keep_the_latest_first)
{
    WifiNetworks nets;
    for (const char* ssid : {"a", "b", "c", "d", "e"}) TEST_ASSERT_NULL(nets.add(ssid, ""));
    TEST_ASSERT_EQUAL_STRING("e", nets.list[0].ssid);
    TEST_ASSERT_NULL(nets.add("c", "new password"));
    TEST_ASSERT_EQUAL_UINT8(5, nets.count);
    TEST_ASSERT_EQUAL_STRING("c", nets.list[0].ssid);
    TEST_ASSERT_EQUAL_STRING("new password", nets.list[0].password);
    TEST_ASSERT_NULL(nets.add("f", ""));  // drops the oldest, "a"
    TEST_ASSERT_EQUAL_UINT8(5, nets.count);
    TEST_ASSERT_EQUAL_INT32(-1, nets.find("a"));
    TEST_ASSERT_TRUE(nets.promote(4));
    TEST_ASSERT_EQUAL_STRING("b", nets.list[0].ssid);
    TEST_ASSERT_FALSE(nets.promote(0));
    TEST_ASSERT_TRUE(nets.remove("b"));
    TEST_ASSERT_FALSE(nets.remove("b"));
    TEST_ASSERT_EQUAL_UINT8(4, nets.count);
    TEST_ASSERT_EQUAL_STRING("", nets.list[4].password);
    TEST_ASSERT_TRUE(nets.sound());
}

TEST(test_saved_networks_refuse_what_cannot_work)
{
    WifiNetworks nets;
    const std::string long33(33, 'a');
    const std::string hex(64, 'f');
    const std::string notHex(64, 'g');
    TEST_ASSERT_NOT_NULL(nets.add("", "password"));
    TEST_ASSERT_NOT_NULL(nets.add(long33.c_str(), "password"));
    TEST_ASSERT_NOT_NULL(nets.add("home", "seven77"));
    TEST_ASSERT_NOT_NULL(nets.add("home", notHex.c_str()));
    TEST_ASSERT_NOT_NULL(nets.add("home", (hex + "f").c_str()));
    TEST_ASSERT_EQUAL_UINT8(0, nets.count);
    TEST_ASSERT_NULL(nets.add(long33.substr(1).c_str(), hex.c_str()));
    TEST_ASSERT_TRUE(nets.sound());
    nets.count = 6;
    TEST_ASSERT_FALSE(nets.sound());
}

TEST(test_portal_use_before_a_connection_holds_nothing_after_it)
{
    Rig rig;
    rig.run(20);
    rig.wifi.portalActivity(rig.nowMs);
    rig.linked = true;
    rig.run(1);
    rig.linked = false;
    rig.joins.clear();
    rig.start = rig.nowMs;
    rig.run(121);
    assertJoins(rig, {0, 60, 120});
    TEST_ASSERT_FALSE(rig.wifi.held());
}

TEST(test_a_change_of_networks_while_connected_does_not_touch_the_connection)
{
    Rig rig;
    rig.linked = true;
    rig.run(2);
    rig.wifi.restart(rig.nowMs);
    const WifiConnection::Step step = rig.tick();
    TEST_ASSERT_FALSE(step.leave);
    TEST_ASSERT_EQUAL_INT8(-1, step.join);
    TEST_ASSERT_TRUE(rig.wifi.online());
}
