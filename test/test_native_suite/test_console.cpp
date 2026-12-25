#include <unity.h>

#include <string>

#define TEST_SUITE_NAME "test_console"
#include "../support/registry.h"
#include "console.h"

namespace
{
constexpr TrustedRange kRange = {200, 900};

struct Rig
{
    FakeSensor real{kRange};
    Control control{real, kRange};
    uint32_t nowMs = 0;
    Console::Action action = Console::Action::None;
    char out[Console::kReplySize] = {};

    Rig() { at(0); }
    void at(uint32_t ms)
    {
        nowMs = ms;
        control.update(ms);
    }
    std::string run(const std::string& line)
    {
        const Console::DeviceInfo info{"v1", "power-on", 1234, "checksum"};
        action = Console::handle(line.c_str(), nowMs, control, info, out, sizeof(out));
        control.update(nowMs);
        return out;
    }
    bool ok(const std::string& line) { return has(run(line), "{\"ok\":true"); }
    bool rejected(const std::string& line) { return has(run(line), "{\"ok\":false"); }
    static bool has(const std::string& text, const char* part)
    {
        return text.find(part) != std::string::npos;
    }
};

void assertHas(const std::string& text, const char* part)
{
    TEST_ASSERT_TRUE_MESSAGE(Rig::has(text, part), text.c_str());
}
}  // namespace

TEST(test_help_lists_every_verb)
{
    Rig rig;
    const std::string reply = rig.run("help");
    assertHas(reply, "{\"ok\":true,\"cmd\":\"help\",\"verbs\":[\"help\"");
    for (const auto& verb : Console::detail::kVerbs) assertHas(reply, verb.usage);
    assertHas(reply, "]}");
}

TEST(test_status)
{
    Rig rig;
    rig.at(5000);
    TEST_ASSERT_EQUAL_STRING(
        "{\"ok\":true,\"cmd\":\"status\",\"version\":\"v1\",\"uptime_ms\":5000,"
        "\"reset_reason\":\"power-on\",\"free_heap\":1234,\"sensor_source\":\"real\","
        "\"inject_left_s\":0}",
        rig.run("status").c_str());
}

TEST(test_blank_lines_get_no_reply)
{
    Rig rig;
    TEST_ASSERT_EQUAL_STRING("", rig.run("").c_str());
    TEST_ASSERT_EQUAL_STRING("", rig.run(" \t ").c_str());
}

TEST(test_an_id_is_echoed)
{
    Rig rig;
    assertHas(rig.run("#42 status"), "{\"ok\":true,\"id\":42,\"cmd\":\"status\"");
    assertHas(rig.run("#7 nonsense"), "{\"ok\":false,\"id\":7,\"error\":");
    TEST_ASSERT_TRUE(rig.rejected("#x status"));
    TEST_ASSERT_TRUE(rig.rejected("#"));
    TEST_ASSERT_TRUE(rig.rejected("#1"));
}

TEST(test_bad_commands_are_rejected_and_change_nothing)
{
    Rig rig;
    const char* const bad[] = {
        "nonsense",
        "STATUS",
        "status now",
        "help me",
        "sensor x",
        "outputs x",
        "banner x",
        "reboot now",
        "fans",
        "fans on",
        "fans on 0",
        "fans on 601",
        "fans on -1",
        "fans on 5s",
        "fans on 1000000000000",
        "fans on 5 5",
        "fans off 1",
        "mister on 121",
        "mister on 1.5",
        "inject",
        "inject reading",
        "inject reading 20",
        "inject reading 20 101",
        "inject reading 81 50",
        "inject reading -41 50",
        "inject reading a 50",
        "inject reading 20 -1",
        "inject reading 20 50 0",
        "inject reading 20 50 601",
        "inject reading 20 50 5 5",
        "inject reading 20. 50",
        "inject reading 20.55 50",
        "inject fail 0",
        "inject fail 601",
        "inject fail 5 5",
        "inject off 1",
        "inject boom",
        "a b c d e f g",
    };
    for (const char* line : bad)
    {
        TEST_ASSERT_TRUE_MESSAGE(rig.rejected(line), line);
        TEST_ASSERT_TRUE_MESSAGE(rig.action == Console::Action::None, line);
        TEST_ASSERT_FALSE_MESSAGE(rig.control.fans.running(), line);
        TEST_ASSERT_FALSE_MESSAGE(rig.control.mister.running(), line);
        TEST_ASSERT_FALSE_MESSAGE(rig.control.sensor.injected(), line);
    }
    TEST_ASSERT_TRUE(rig.rejected(std::string(500, 'x')));
}

TEST(test_fans_on_and_off)
{
    Rig rig;
    rig.at(3000);
    TEST_ASSERT_TRUE(rig.ok("fans on 600"));
    assertHas(rig.run("outputs"),
              "\"fans\":{\"requested\":true,\"on\":true,\"reason\":\"none\",\"left_s\":600}");
    TEST_ASSERT_TRUE(rig.ok("fans off"));
    assertHas(rig.run("outputs"),
              "\"fans\":{\"requested\":false,\"on\":true,\"reason\":\"min-switch\",\"left_s\":0}");
}

TEST(test_no_command_gets_past_the_guard)
{
    Rig rig;
    TEST_ASSERT_TRUE(rig.ok("mister on 120"));
    assertHas(rig.run("outputs"),
              "\"mister\":{\"requested\":true,\"on\":false,\"reason\":\"boot-rest\"");
    rig.at(30000);
    TEST_ASSERT_TRUE(rig.control.outputs().mister);
    rig.at(90000);
    TEST_ASSERT_TRUE(rig.ok("mister off"));
    TEST_ASSERT_TRUE(rig.ok("mister on 120"));  // asking again does not end the rest
    assertHas(rig.run("outputs"),
              "\"mister\":{\"requested\":true,\"on\":false,\"reason\":\"max-run\"");
}

TEST(test_inject_and_sensor)
{
    Rig rig;
    assertHas(rig.run("sensor"),
              "\"source\":\"real\",\"state\":\"waiting\",\"temperature_c\":null");
    TEST_ASSERT_TRUE(rig.ok("inject reading -0.5 95.5"));
    rig.at(2000);
    TEST_ASSERT_EQUAL_STRING(
        "{\"ok\":true,\"cmd\":\"sensor\",\"source\":\"injected\",\"state\":\"ok\","
        "\"temperature_c\":-0.5,\"humidity\":95.5,\"range\":\"above\",\"age_ms\":0,"
        "\"real_last_error\":\"checksum\"}",
        rig.run("sensor").c_str());
    assertHas(rig.run("status"), "\"sensor_source\":\"injected\",\"inject_left_s\":598");
    TEST_ASSERT_TRUE(rig.ok("inject reading 20 10"));
    assertHas(rig.run("sensor"), "\"range\":\"below\"");
    TEST_ASSERT_TRUE(rig.ok("inject fail 5"));
    assertHas(rig.run("sensor"),
              "\"source\":\"injected\",\"state\":\"failed\",\"temperature_c\":null");
    rig.at(7000);
    assertHas(rig.run("sensor"), "\"source\":\"real\"");
    TEST_ASSERT_TRUE(rig.ok("inject fail"));
    TEST_ASSERT_TRUE(rig.ok("inject off"));
    TEST_ASSERT_FALSE(rig.control.sensor.injected());
}

TEST(test_reboot_and_banner_are_left_to_the_caller)
{
    Rig rig;
    TEST_ASSERT_TRUE(rig.ok("reboot"));
    TEST_ASSERT_TRUE(rig.action == Console::Action::Reboot);
    TEST_ASSERT_TRUE(rig.ok("banner"));
    TEST_ASSERT_TRUE(rig.action == Console::Action::Banner);
}

TEST(test_the_longest_replies_fit)
{
    Rig rig;
    rig.at(UINT32_MAX - 1000);
    const Console::DeviceInfo info{"v0.0.0-1234-g0123456789abcdef-dirty", "interrupt watchdog",
                                   UINT32_MAX, "no response from sensor"};
    for (const char* verb : {"help", "status", "sensor", "outputs"})
    {
        const std::string line = std::string("#999999999 ") + verb;
        Console::handle(line.c_str(), rig.nowMs, rig.control, info, rig.out, sizeof(rig.out));
        assertHas(rig.out, "{\"ok\":true");
    }
}
