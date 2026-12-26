#include <unity.h>

#include <string>

#define TEST_SUITE_NAME "test_console"
#include "../support/registry.h"
#include "../support/sim-history.h"
#include "console.h"

namespace
{
constexpr TrustedRange kRange = {200, 900};

struct Rig
{
    FakeSensor real{kRange};
    Control control{real, kRange};
    SimGrows grows{control};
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
        const Console::DeviceInfo info{"v1",    "power-on", 1234, "checksum",      nullptr,
                                       nullptr, nullptr,    0,    &grows.lifecycle};
        action = Console::handle(line.c_str(), nowMs, control, info, out, sizeof(out));
        control.update(nowMs);
        grows.loop(nowMs / 1000);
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
        "\"inject_left_s\":0,\"crashes\":0,\"crash_loop\":false,\"storage\":\"ok\","
        "\"outage\":\"none\"}",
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

TEST(test_climate_shows_the_decision)
{
    Rig rig;
    rig.real.set(220, 870);
    rig.at(1000);
    assertHas(rig.run("climate"), "\"grow\":false");
    assertHas(rig.run("climate"), "\"mister_reason\":\"no-grow\"");
    TEST_ASSERT_TRUE(rig.ok("grow on"));
    const std::string reply = rig.run("#999999999 climate");
    assertHas(reply, "\"humidity\":87.0");
    assertHas(reply, "\"band\":\"top-up\"");
    assertHas(reply, "\"mister_reason\":\"pulse\"");
    assertHas(reply, "\"pulse_s\":10");
    assertHas(reply, "\"test_in_s\":null");
    assertHas(reply, "\"mister_override_s\":null}");
    TEST_ASSERT_TRUE(rig.control.requested().mister);
    TEST_ASSERT_TRUE(rig.ok("grow off"));
    TEST_ASSERT_FALSE(rig.control.requested().mister);
    TEST_ASSERT_TRUE(rig.ok("grow"));
    TEST_ASSERT_TRUE(rig.rejected("grow maybe"));
}

TEST(test_climate_the_longest_reply_fits)
{
    Rig rig;
    rig.run("grow on");
    rig.run("override fans on 14400");
    rig.run("override mister off 14400");
    rig.run("inject fail");
    assertHas(rig.run("#999999999 climate"), "{\"ok\":true");
}

TEST(test_override)
{
    Rig rig;
    TEST_ASSERT_TRUE(rig.ok("override fans on 14400"));
    TEST_ASSERT_TRUE(rig.control.requested().fans);
    rig.at(14399999);
    TEST_ASSERT_TRUE(rig.control.requested().fans);
    rig.at(14400000);
    TEST_ASSERT_FALSE(rig.control.requested().fans);
    TEST_ASSERT_TRUE(rig.ok("override mister on 60"));
    TEST_ASSERT_TRUE(rig.control.requested().mister);
    TEST_ASSERT_TRUE(rig.ok("override mister auto"));
    TEST_ASSERT_FALSE(rig.control.requested().mister);
    TEST_ASSERT_TRUE(rig.ok("override fans off 60"));
    for (const char* line : {"override", "override fans", "override light on 5", "override fans on",
                             "override fans on 0", "override fans on 14401", "override fans auto 5",
                             "override mister maybe 5"})
        TEST_ASSERT_TRUE_MESSAGE(rig.rejected(line), line);
}

TEST(test_injected_readings_drive_the_controller_and_refilled_clears_the_tank)
{
    Rig rig;
    rig.run("grow on");
    rig.run("inject reading 22 70");
    for (uint32_t ms = 100; ms <= 600000; ms += 100)
    {
        if (ms % 100000 == 0) rig.run("inject reading 22 70");
        rig.at(ms);
    }
    assertHas(rig.run("climate"), "\"tank_empty\":true");
    TEST_ASSERT_TRUE(rig.ok("refilled"));
    assertHas(rig.run("climate"), "\"tank_empty\":false");
    TEST_ASSERT_TRUE(rig.rejected("refilled now"));
}

TEST(test_settings_are_listed_and_described)
{
    Rig rig;
    const std::string reply = rig.run("#999999999 settings");
    assertHas(reply, "{\"ok\":true");
    for (const SettingDef& def : kSettings)
        assertHas(reply, ("\"" + std::string(def.name) + "\":").c_str());
    assertHas(reply, "\"target\":90.0");
    assertHas(rig.run("settings fresh_run"),
              "\"name\":\"fresh_run\",\"unit\":\"s\",\"value\":60,\"default\":60,\"min\":10,"
              "\"max\":300,\"step\":10}");
    TEST_ASSERT_TRUE(rig.rejected("settings nonsense"));
}

TEST(test_set_changes_or_rejects_and_never_clamps)
{
    Rig rig;
    TEST_ASSERT_TRUE(rig.ok("set target 87.5"));
    TEST_ASSERT_EQUAL_INT32(875, rig.control.settings.target);
    TEST_ASSERT_TRUE(rig.ok("set fresh_run 10"));
    TEST_ASSERT_TRUE(rig.ok("set override_max 100"));
    TEST_ASSERT_TRUE(rig.rejected("override fans on 101"));
    TEST_ASSERT_TRUE(rig.ok("override fans on 100"));
    for (const char* line :
         {"set", "set target", "set nonsense 1", "set target x", "set settle 59", "set settle 901",
          "set fresh_run 15", "set target 90.1", "set dry_below 90", "set very_dry_below 85",
          "set fresh_max_gap 1800", "set settle 100.5", "set settle -1"})
    {
        const bool shortGap = std::string(line) == "set fresh_max_gap 1800";
        if (shortGap) TEST_ASSERT_TRUE(rig.ok("set fresh_interval 3600"));
        TEST_ASSERT_TRUE_MESSAGE(rig.rejected(line), line);
    }
    TEST_ASSERT_EQUAL_INT32(875, rig.control.settings.target);
    TEST_ASSERT_EQUAL_INT32(180, rig.control.settings.settle);
    TEST_ASSERT_EQUAL_INT32(850, rig.control.settings.dryBelow);
    TEST_ASSERT_TRUE(rig.rejected("set defaults"));
    TEST_ASSERT_TRUE(rig.ok("set defaults yes"));
    TEST_ASSERT_EQUAL_INT32(900, rig.control.settings.target);
    TEST_ASSERT_EQUAL_INT32(60, rig.control.settings.freshRun);
}

TEST(test_set_rejects_more_than_a_thirtieth_of_fallback_misting)
{
    Rig rig;
    assertHas(rig.run("set fallback_pulse 60"), "1/30");
    TEST_ASSERT_TRUE(rig.ok("set fallback_interval 1800"));
    TEST_ASSERT_TRUE(rig.ok("set fallback_pulse 60"));
    assertHas(rig.run("set fallback_interval 1799"), "1/30");
    TEST_ASSERT_EQUAL_INT32(1800, rig.control.settings.fallbackInterval);
}

TEST(test_grow_start_names_it_and_stop_ends_it)
{
    Rig rig;
    TEST_ASSERT_TRUE(rig.ok("grow start \"test grow \\\"two\\\"\""));
    assertHas(rig.run("grow"),
              "\"grow\":true,\"finishing\":false,\"name\":\"test grow \\\"two\\\"\"");
    assertHas(rig.run("grow start other"), "already on");
    TEST_ASSERT_TRUE(rig.rejected("grow start"));
    TEST_ASSERT_TRUE(rig.ok("grow stop"));
    assertHas(rig.run("grow"), "\"grow\":false");
    TEST_ASSERT_TRUE(rig.rejected("grow start 123456789012345678901234567890123"));
    TEST_ASSERT_TRUE(rig.ok("grow start 12345678901234567890123456789012"));
}

TEST(test_saying_what_should_be_clears_lost_storage)
{
    Rig rig;
    rig.control.faults = Condition::kDamaged;
    assertHas(rig.run("status"), "\"storage\":\"all-lost\"");
    TEST_ASSERT_TRUE(rig.ok("grow stop"));
    assertHas(rig.run("status"), "\"storage\":\"settings-lost\"");
    TEST_ASSERT_TRUE(rig.ok("set defaults yes"));
    assertHas(rig.run("status"), "\"storage\":\"ok\"");
}

TEST(test_alerts_lists_shows_and_raises_a_test_fault)
{
    Rig rig;
    TEST_ASSERT_EQUAL_STRING("{\"ok\":true,\"cmd\":\"alerts\",\"active\":[],\"queued\":[]}",
                             rig.run("alerts").c_str());
    TEST_ASSERT_TRUE(rig.ok("alerts test hot 30"));
    assertHas(rig.run("alerts"),
              "\"active\":[{\"fault\":\"hot\",\"since_s\":0,\"fake\":true}],"
              "\"queued\":[\"test start hot\"]");
    const std::string shown = rig.run("alerts hot");
    assertHas(shown, "\"title\":\"Too hot\",\"text\":\"A test, nothing is wrong.");
    assertHas(shown, "\"message\":\"Sporacus: TEST, nothing is wrong. Too hot!");
    TEST_ASSERT_TRUE(rig.rejected("alerts test cold"));
    rig.at(31000);
    assertHas(rig.run("alerts"), "\"active\":[],\"queued\":[\"test summary hot\"]");
    for (const char* bad : {"alerts nonsense", "alerts test", "alerts test nonsense",
                            "alerts test hot 601", "alerts test hot 0", "alerts test hot 5 5"})
        TEST_ASSERT_TRUE_MESSAGE(rig.rejected(bad), bad);
}

TEST(test_alerts_the_longest_replies_fit)
{
    Rig rig;
    rig.control.grow = true;
    rig.control.faults = Condition::kCrashLoop | Condition::kDamaged;
    for (uint32_t ms = 0; ms < 3 * 3600000; ms += 1000)
    {
        if (ms % 600000 == 0)
            rig.control.sensor.injectReading(ms, 600000, 450, 300);  // fake, so shown
        rig.at(ms);
    }
    TEST_ASSERT_TRUE(rig.ok("alerts test sensor"));
    TEST_ASSERT_TRUE(rig.ok("#999999999 alerts"));
    for (const char* fault : AlertConsole::kFaultNames)
        TEST_ASSERT_TRUE(rig.ok(std::string("#999999999 alerts ") + fault));
}

TEST(test_light_previews_a_state_for_a_while)
{
    Rig rig;
    TEST_ASSERT_EQUAL_STRING(
        "{\"ok\":true,\"cmd\":\"light\",\"state\":\"no-grow\",\"preview\":false,"
        "\"brightness\":30}",
        rig.run("light").c_str());
    assertHas(rig.run("light misting 2"), "\"state\":\"misting\",\"preview\":true");
    rig.at(2000);
    assertHas(rig.run("light"), "\"state\":\"no-grow\"");
    rig.run("light fault");
    assertHas(rig.run("light auto"), "\"preview\":false");
    for (const char* bad : {"light pink", "light good 31", "light good 1 1"})
        TEST_ASSERT_TRUE_MESSAGE(rig.rejected(bad), bad);
}

TEST(test_numbers_are_read_as_the_app_reads_them)
{
    Rig rig;
    TEST_ASSERT_TRUE(rig.ok("set target 85.500"));
    TEST_ASSERT_EQUAL_INT32(855, rig.control.settings.target);
    TEST_ASSERT_TRUE(rig.ok("#1234567890 override fans on 0000000060"));
    // Too big for a setting, and not wrapped into one below zero.
    assertHas(rig.run("set light 4294967295"), "not a number");
    assertHas(rig.run("set target 9999999"), "out of range");
    for (const char* bad : {"set target 85.55", "set target 12345678", "set light 4294967296"})
        assertHas(rig.run(bad), "not a number");
    // A number with something after it is none, not its digits.
    assertHas(rig.run("override mister on 30x"), "override_max");
    assertHas(rig.run("alerts test tank 30x"), "seconds must be 1 to 600");
    TEST_ASSERT_TRUE(rig.control.misterOverride.state(rig.nowMs).mode == Override::Auto);
    TEST_ASSERT_FALSE(rig.control.alerts.testing(Fault::TankEmpty));
}
