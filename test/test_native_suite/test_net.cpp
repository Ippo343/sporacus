#include <unity.h>

#include <cstring>
#include <string>

#define TEST_SUITE_NAME "test_net"
#include "../support/registry.h"
#include "console.h"

namespace
{
constexpr TrustedRange kRange = {200, 900};
constexpr uint32_t kNoon = 1798977600;  // 2027-01-03 12:00:00 UTC
constexpr char kSecret[] = "not-a-real-secret";

struct Rig
{
    FakeSensor real{kRange};
    Control control{real, kRange};
    NetCore net;
    NetCore::Orders orders{};
    uint32_t nowMs = 0;
    char out[Console::kReplySize] = {};

    Rig() { run(1); }
    void run(uint32_t seconds)
    {
        for (uint32_t i = 0; i < seconds; ++i)
        {
            orders = net.tick(nowMs, nowMs / 1000);
            control.update(nowMs);
            nowMs += 1000;
        }
    }
    std::string send(const std::string& line)
    {
        const Console::DeviceInfo info{"v1", "power-on", 1234, "none", nullptr, &net};
        Console::handle(line.c_str(), nowMs, control, info, out, sizeof(out));
        TEST_ASSERT_NULL_MESSAGE(std::strstr(out, kSecret), out);
        return out;
    }
};

void assertHas(const std::string& text, const char* part)
{
    TEST_ASSERT_TRUE_MESSAGE(text.find(part) != std::string::npos, text.c_str());
}
}  // namespace

TEST(test_console_saves_and_removes_networks_without_telling_passwords)
{
    Rig rig;
    TEST_ASSERT_TRUE(rig.orders.accessPoint);
    const std::string add = std::string("wifi add \"Test \\\"net\\\" one\" ") + kSecret;
    assertHas(rig.send(add), "\"ok\":true");
    assertHas(rig.send("wifi add open-net"), "\"ok\":true");
    TEST_ASSERT_TRUE(rig.net.networksDirty);
    TEST_ASSERT_EQUAL_STRING("Test \"net\" one", rig.net.networks.list[1].ssid);
    TEST_ASSERT_EQUAL_STRING(kSecret, rig.net.networks.list[1].password);
    const std::string status = rig.send("wifi");
    assertHas(status, "{\"ssid\":\"open-net\",\"open\":true");
    assertHas(status, "{\"ssid\":\"Test \\\"net\\\" one\",\"open\":false");
    assertHas(rig.send(std::string("wifi add x ") + kSecret + " extra"), "\"ok\":false");
    assertHas(rig.send("wifi add x short"), "8 to 64");
    assertHas(rig.send("wifi add \"x"), "unbalanced quotes");
    assertHas(rig.send("wifi remove open-net"), "\"ok\":true");
    assertHas(rig.send("wifi remove open-net"), "not a saved network");
    assertHas(rig.send("wifi remove \"Test \\\"net\\\" one\""), "\"ok\":true");
    assertHas(rig.send("wifi"), "\"saved\":[]");
}

TEST(test_a_joined_network_moves_to_the_front_and_the_status_follows)
{
    Rig rig;
    rig.net.addNetwork("second", "");
    rig.net.addNetwork("first", "");
    rig.net.networksDirty = false;
    rig.run(1);
    TEST_ASSERT_EQUAL_INT8(0, rig.orders.join);
    assertHas(rig.send("wifi"), "\"state\":\"connecting\",\"ap\":true,\"network\":\"first\"");
    rig.net.radio.reason = 201;
    rig.run(1);
    TEST_ASSERT_EQUAL_INT8(1, rig.orders.join);
    assertHas(rig.send("wifi"), "\"failed\":\"not-found\"");
    rig.net.radio.linked = true;
    rig.net.radio.ip = 0x0100a8c0;
    rig.net.radio.rssi = -50;
    std::strcpy(rig.net.radio.ssid, "second");
    rig.run(1);
    TEST_ASSERT_FALSE(rig.orders.accessPoint);
    TEST_ASSERT_TRUE(rig.net.networksDirty);
    TEST_ASSERT_EQUAL_STRING("second", rig.net.networks.list[0].ssid);
    assertHas(rig.send("wifi"),
              "\"state\":\"connected\",\"ap\":false,\"network\":\"second\","
              "\"ip\":\"192.168.0.1\",\"rssi\":-50");
}

TEST(test_simulated_loss)
{
    Rig rig;
    rig.net.addNetwork("home", "");
    rig.net.radio.linked = true;
    rig.run(2);
    assertHas(rig.send("wifi loss 100"), "\"ok\":true");
    rig.run(1);
    TEST_ASSERT_TRUE(rig.orders.leave);
    TEST_ASSERT_EQUAL_INT8(-1, rig.orders.join);  // the radio is left alone
    TEST_ASSERT_FALSE(rig.net.status().connected);
    rig.run(70);
    TEST_ASSERT_TRUE(rig.orders.accessPoint);
    assertHas(rig.send("wifi"), "\"failed\":\"not-found\"");
    assertHas(rig.send("wifi loss off"), "\"ok\":true");
    rig.run(1);
    TEST_ASSERT_TRUE(rig.net.status().connected);
    for (const char* bad : {"wifi loss", "wifi loss 0", "wifi loss x", "wifi loss 86401",
                            "wifi loss 99999999999", "wifi nonsense"})
        assertHas(rig.send(bad), "\"ok\":false");
}

TEST(test_scan)
{
    Rig rig;
    assertHas(rig.send("wifi scan results"), "\"found\":null");
    rig.send("wifi scan");
    rig.run(1);
    TEST_ASSERT_TRUE(rig.orders.scan);
    rig.run(1);
    TEST_ASSERT_FALSE(rig.orders.scan);
    const NetCore::Found found[] = {{"near\x01", -40, true}, {"far", -80, false}};
    rig.net.scanDone(found, 2);
    assertHas(rig.send("wifi scan results"),
              "\"found\":[{\"ssid\":\"near\\u0001\",\"rssi\":-40,\"open\":true},"
              "{\"ssid\":\"far\",\"rssi\":-80,\"open\":false}]");
    // One that never answers ends by itself.
    rig.send("wifi scan");
    rig.run(12);
    TEST_ASSERT_TRUE(rig.net.scanState() == NetCore::Scan::Done);
}

TEST(test_name_verb)
{
    Rig rig;
    assertHas(rig.send("name"), "\"name\":\"Sporacus\",\"host\":\"sporacus.local\"");
    TEST_ASSERT_FALSE(rig.net.nameDirty);
    assertHas(rig.send("name \"Box no. 2\""), "\"name\":\"Box no. 2\",\"host\":\"box-no-2.local\"");
    TEST_ASSERT_TRUE(rig.net.nameDirty && rig.net.nameChanged);
    assertHas(rig.send("name \"\""), "\"ok\":false");
    assertHas(rig.send("name a b"), "\"ok\":false");
    TEST_ASSERT_EQUAL_STRING("Box no. 2", rig.net.name());
    TEST_ASSERT_EQUAL_STRING("Box no. 2", rig.net.status().network);  // the access point
}

TEST(test_time_and_timezone_verbs)
{
    Rig rig;
    assertHas(rig.send("time"),
              "\"source\":\"unknown\",\"unix\":null,\"timezone\":\"\",\"local\":null");
    assertHas(rig.send("time set 1000"), "\"ok\":false");
    assertHas(rig.send("time set 99999999999999999999"), "\"ok\":false");
    assertHas(rig.send("time set " + std::to_string(kNoon)), "\"source\":\"phone\"");
    TEST_ASSERT_TRUE(rig.net.clockDirty);
    assertHas(rig.send("time"), "\"local\":null");  // no zone, no local time
    TEST_ASSERT_EQUAL_INT32(-1, rig.net.localSeconds());
    assertHas(rig.send("timezone Mars/Base"), "unknown zone");
    assertHas(rig.send("timezone Europe/Kiev"), "\"timezone\":\"Europe/Kyiv\",\"local\":\"14:00:");
    TEST_ASSERT_TRUE(rig.net.zoneDirty);
    TEST_ASSERT_TRUE(rig.net.ntpTime(kNoon));
    assertHas(rig.send("time set " + std::to_string(kNoon)), "NTP has set the clock");
}

TEST(test_explain_gives_clock_times_only_with_a_local_time)
{
    Rig rig;
    rig.control.grow = true;
    rig.real.set(215, 870);
    rig.run(100);
    const std::string without = rig.send("explain");
    rig.net.phoneTime(kNoon);
    TEST_ASSERT_EQUAL_STRING(without.c_str(), rig.send("explain").c_str());
    rig.net.setZone("UTC");
    assertHas(rig.send("explain"), " at 12:0");
}

TEST(test_a_clock_that_appears_or_jumps_changes_no_output)
{
    Rig plain;
    Rig jumping;
    for (Rig* rig : {&plain, &jumping})
    {
        rig->control.grow = true;
        rig->real.set(215, 700);
    }
    jumping.net.setZone("Europe/Berlin");
    for (uint32_t i = 0; i < 4000; ++i)
    {
        if (i == 500) jumping.net.phoneTime(kNoon);
        if (i == 1500) jumping.net.phoneTime(kNoon + 86400 * 40);
        if (i == 2500) jumping.net.ntpTime(kNoon - 86400);
        plain.run(1);
        jumping.run(1);
        TEST_ASSERT_EQUAL(plain.control.outputs().mister, jumping.control.outputs().mister);
        TEST_ASSERT_EQUAL(plain.control.outputs().fans, jumping.control.outputs().fans);
    }
}

TEST(test_a_scan_asked_for_while_joining_waits_for_its_turn)
{
    Rig rig;
    rig.net.addNetwork("first", "");
    rig.net.addNetwork("second", "");
    rig.run(1);
    rig.send("wifi scan");
    rig.run(25);  // two attempts that never answer, longer than a scan's time limit
    TEST_ASSERT_TRUE(rig.net.scanState() == NetCore::Scan::Running);
    bool ordered = false;
    for (uint32_t i = 0; i < 10 && !ordered; ++i)
    {
        rig.run(1);
        ordered = rig.orders.scan;
    }
    TEST_ASSERT_TRUE(ordered);
    rig.run(5);  // its time counts from the order, not from the request
    TEST_ASSERT_TRUE(rig.net.scanState() == NetCore::Scan::Running);
}
