#include <unity.h>

#include <memory>
#include <string>

#define TEST_SUITE_NAME "test_wiring_setup"
#include "../support/grow-rig.h"
#include "../support/registry.h"
#include "console.h"
#include "dht11.h"
#include "status-light.h"
#include "web-api.h"
#include "web-state.h"

namespace
{
using State = WiringStore::State;

constexpr Wiring kWiring = {1, 7, 8, 9, 0};

bool has(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }

// A board that boots by its saved wiring, and its console.
struct Rig : GrowRig::Rig
{
    NetCore net;
    Console::Action action = Console::Action::None;
    char out[Console::kReplySize] = {};

    Rig()
    {
        media.wiring = true;
        reboot();
    }
    Control& control() { return board->control; }
    std::string run(const char* line)
    {
        const Console::DeviceInfo info{"v1",
                                       "power-on",
                                       0,
                                       "none",
                                       board.get(),
                                       &net,
                                       nullptr,
                                       0,
                                       &board->lifecycle,
                                       board->now(),
                                       &board->wiring};
        action = Console::handle(line, board->uptimeS * 1000, control(), info, out, sizeof(out));
        board->step();
        return out;
    }
    bool ok(const char* line) { return has(run(line), "{\"ok\":true"); }
    bool refused(const char* line, const char* why)
    {
        const std::string reply = run(line);
        return has(reply, "{\"ok\":false") && has(reply, why) && action == Console::Action::None;
    }
    void wire()
    {
        TEST_ASSERT_TRUE(ok("wiring set dht11 7 8 9 low"));
        TEST_ASSERT_TRUE(action == Console::Action::Reboot);
        reboot();
    }
    void damage()
    {
        media.store.blobs["wira"][9] ^= 1;
        media.store.blobs["wirb"][9] ^= 1;
    }
};

const Fault kShownFaults[] = {Fault::SensorFailed, Fault::StorageDamaged};
}  // namespace

TEST(test_wiring_setup_a_new_box_runs_nothing_and_says_so)
{
    Rig rig;
    TEST_ASSERT_FALSE(rig.control().wired);
    rig.board->idle(3600);
    TEST_ASSERT_TRUE(rig.control().sensor.reading().state == SensorState::Waiting);
    TEST_ASSERT_EQUAL_UINT8(0, rig.control().faults);
    for (const Fault fault : kShownFaults) TEST_ASSERT_FALSE(rig.control().alerts.active(fault));
    TEST_ASSERT_TRUE(has(rig.run("explain"), "\"say\":\"Wiring not set\""));
    TEST_ASSERT_TRUE(
        has(rig.run("wiring"),
            "\"state\":\"unset\",\"sensor\":null,\"sensor_pin\":null,\"fans_pin\":null,"
            "\"mister_pin\":null,\"relay_on\":null,\"suggested\":{\"sensor\":\"dht11\","
            "\"sensor_pin\":4,\"fans_pin\":5,\"mister_pin\":6},\"sensors\":[\"dht11\"],"
            "\"allowed_pins\":[1,2,4,"));
}

TEST(test_wiring_setup_without_wiring_the_outputs_are_refused)
{
    Rig rig;
    for (const char* line : {"fans on 10", "mister on 10", "override fans on 10",
                             "override mister off 10", "grow start test", "grow on"})
        TEST_ASSERT_TRUE_MESSAGE(rig.refused(line, "the wiring is not set"), line);
    TEST_ASSERT_TRUE(rig.ok("fans off"));
    TEST_ASSERT_TRUE(rig.ok("override fans auto"));
    TEST_ASSERT_FALSE(rig.control().grow);
    // Nor does anything else that asks.
    rig.control().fans.start(rig.board->uptimeS * 1000, 60000);
    rig.control().mister.start(rig.board->uptimeS * 1000, 60000);
    rig.board->idle(40);
    TEST_ASSERT_FALSE(rig.control().requested().fans || rig.control().requested().mister);
    TEST_ASSERT_FALSE(rig.control().outputs().fans || rig.control().outputs().mister);
    TEST_ASSERT_FALSE(rig.control().relays().fans || rig.control().relays().mister);
}

TEST(test_wiring_setup_without_wiring_a_refill_is_refused_and_the_alert_stays)
{
    Rig rig;
    rig.wire();
    TEST_ASSERT_TRUE(rig.ok("grow start test"));
    rig.control().resume(true);
    rig.control().alerts.restore(1U << static_cast<uint8_t>(Fault::TankEmpty));
    rig.board->idle();
    rig.media.store.blobs.erase("wira");
    rig.media.store.blobs.erase("wirb");
    rig.reboot();
    rig.board->idle();
    TEST_ASSERT_TRUE(rig.refused("refilled", "the wiring is not set"));
    rig.board->idle(60);
    TEST_ASSERT_EQUAL_UINT32(0, rig.control().refills());
    TEST_ASSERT_TRUE(rig.control().tankSuspected());
    TEST_ASSERT_TRUE(rig.control().alerts.active(Fault::TankEmpty));
    AlertMessage message;
    while (rig.control().alerts.next(message))
    {
        TEST_ASSERT_FALSE(message.fault == Fault::TankEmpty &&
                          message.kind == AlertMessage::Kind::Cleared);
        rig.control().alerts.sent(message);
    }
}

TEST(test_wiring_setup_the_console_sets_it_for_the_next_start)
{
    Rig rig;
    rig.wire();
    TEST_ASSERT_TRUE(rig.control().wired);
    TEST_ASSERT_EQUAL_UINT8(7, rig.board->wiring.wiring().sensorPin);
    TEST_ASSERT_TRUE(has(rig.run("wiring"),
                         "\"state\":\"set\",\"sensor\":\"dht11\",\"sensor_pin\":7,\"fans_pin\":8,"
                         "\"mister_pin\":9,\"relay_on\":\"low\""));
    TEST_ASSERT_TRUE(rig.ok("grow start test"));
    TEST_ASSERT_EQUAL_UINT16(kSensorTypes[0].trusted.maxTenths, rig.control().sensorTopTenths);
}

TEST(test_wiring_setup_the_console_refuses_with_the_reason)
{
    Rig rig;
    const struct
    {
        const char* line;
        const char* why;
    } cases[] = {
        {"wiring set sht31 7 8 9 low", "unknown sensor"},
        {"wiring set dht11 0 8 9 low", "the sensor's pin"},
        {"wiring set dht11 7 21 9 low", "the fans' pin"},
        {"wiring set dht11 7 8 x low", "the mister's pin"},
        {"wiring set dht11 7 8 263 low", "the mister's pin"},
        {"wiring set dht11 7 7 9 low", "only once"},
        {"wiring set dht11 7 8 9", "high or a low"},
        {"wiring set dht11 7 8 9 up", "high or a low"},
        {"wiring set dht11 7 8", "expected:"},
        {"wiring set dht11 7 8 9 low junk", "expected:"},
        {"wiring dht11 7 8 9 low", "expected:"},
    };
    for (const auto& c : cases) TEST_ASSERT_TRUE_MESSAGE(rig.refused(c.line, c.why), c.line);
    TEST_ASSERT_EQUAL_UINT32(0, rig.media.store.writes);
}

TEST(test_wiring_setup_a_failed_save_asks_for_no_restart)
{
    Rig rig;
    rig.media.store.writesLeft = 0;
    TEST_ASSERT_TRUE(rig.refused("wiring set dht11 7 8 9 low", "could not save"));
}

TEST(test_wiring_setup_refused_while_a_grow_is_on_or_finishing_or_on_the_fast_clock)
{
    Rig rig;
    rig.wire();
    TEST_ASSERT_TRUE(rig.ok("grow start test"));
    TEST_ASSERT_TRUE(rig.refused("wiring set dht11 4 5 6 low", "a grow is on"));
    rig.board->idle();
    TEST_ASSERT_TRUE(rig.ok("grow finish"));
    TEST_ASSERT_TRUE(rig.refused("wiring set dht11 4 5 6 low", "being finished"));
    TEST_ASSERT_TRUE(rig.board->run());
    TEST_ASSERT_TRUE(rig.ok("inject reading 21 80"));
    TEST_ASSERT_TRUE(rig.ok("clock fast 60"));
    TEST_ASSERT_TRUE(rig.ok("wiring"));
    TEST_ASSERT_TRUE(rig.refused("wiring set dht11 4 5 6 low", "fast clock"));
}

TEST(test_wiring_setup_damaged_with_a_grow_on)
{
    Rig rig;
    rig.wire();
    TEST_ASSERT_TRUE(rig.ok("grow start test"));
    rig.board->idle();
    rig.damage();
    rig.reboot();

    TEST_ASSERT_FALSE(rig.control().wired);
    TEST_ASSERT_TRUE(rig.board->wiring.state() == State::Damaged);
    TEST_ASSERT_TRUE(rig.control().grow);
    rig.board->idle(3600);
    TEST_ASSERT_FALSE(rig.control().relays().fans || rig.control().relays().mister);
    TEST_ASSERT_TRUE(rig.control().alerts.active(Fault::StorageDamaged));
    TEST_ASSERT_FALSE(rig.control().alerts.active(Fault::SensorFailed));
    AlertMessage message;
    TEST_ASSERT_TRUE(rig.control().alerts.next(message));
    TEST_ASSERT_TRUE(message.fault == Fault::StorageDamaged);
    TEST_ASSERT_TRUE(has(rig.run("alerts storage"), "The saved wiring could not be read."));
    TEST_ASSERT_TRUE(has(rig.run("wiring"), "\"state\":\"damaged\",\"sensor\":null"));

    rig.wire();
    TEST_ASSERT_TRUE(rig.control().wired);
    TEST_ASSERT_TRUE(rig.control().grow);
    TEST_ASSERT_EQUAL_STRING("test", rig.control().growInfo.name);
    TEST_ASSERT_EQUAL_UINT8(0, rig.control().faults);
}

TEST(test_wiring_setup_damage_is_shown_without_a_grow)
{
    Rig rig;
    rig.wire();
    rig.damage();
    rig.reboot();
    rig.board->idle();
    TEST_ASSERT_TRUE(rig.control().alerts.active(Fault::StorageDamaged));
    AlertMessage message;
    TEST_ASSERT_FALSE(rig.control().alerts.next(message));
}

// As an upgrade from the firmware that had its pins built in.
TEST(test_wiring_setup_an_old_grow_without_a_sensor_alert_until_wired)
{
    Rig rig;
    rig.wire();
    TEST_ASSERT_TRUE(rig.ok("grow start test"));
    rig.control().alerts.restore(1U << static_cast<uint8_t>(Fault::SensorFailed));
    rig.board->idle();
    TEST_ASSERT_EQUAL_UINT8(1U << static_cast<uint8_t>(Fault::SensorFailed),
                            rig.control().alerts.told());
    rig.media.store.blobs.erase("wira");
    rig.media.store.blobs.erase("wirb");
    rig.reboot();
    rig.board->idle(7200);
    TEST_ASSERT_TRUE(rig.control().grow);
    TEST_ASSERT_FALSE(rig.control().alerts.active(Fault::SensorFailed));
    // The lost wiring is what gets reported.
    AlertMessage message;
    TEST_ASSERT_TRUE(rig.control().alerts.next(message));
    TEST_ASSERT_TRUE(message.fault == Fault::StorageDamaged);
    rig.wire();
}

TEST(test_wiring_setup_a_grow_with_no_wiring_is_a_fault)
{
    Rig rig;
    rig.wire();
    TEST_ASSERT_TRUE(rig.ok("grow start test"));
    rig.board->idle();
    rig.media.store.blobs.erase("wira");
    rig.media.store.blobs.erase("wirb");
    rig.reboot();
    rig.board->idle();

    TEST_ASSERT_TRUE(rig.board->wiring.state() == State::Unset);
    TEST_ASSERT_TRUE(rig.control().alerts.active(Fault::StorageDamaged));
    TEST_ASSERT_TRUE(StatusLight::state(rig.control(), false) == Light::Fault);
    AlertMessage message;
    TEST_ASSERT_TRUE(rig.control().alerts.next(message));
    TEST_ASSERT_TRUE(message.fault == Fault::StorageDamaged);
    TEST_ASSERT_TRUE(has(rig.run("alerts storage"),
                         "The wiring is not set. Nothing is switched until the wiring is set on "
                         "the Hardware page."));
    TEST_ASSERT_TRUE(has(rig.run("status"), "\"storage\":\"wiring-lost\""));
    TEST_ASSERT_TRUE(has(rig.run("alerts storage"), "\"title\":\"Wiring not set\""));
    TEST_ASSERT_TRUE(has(rig.run("alerts storage"), "Sporacus: Wiring not set! "));

    rig.wire();
    rig.board->idle();
    TEST_ASSERT_EQUAL_UINT8(0, rig.control().damage());
}

TEST(test_wiring_setup_a_new_box_with_no_grow_is_not_at_fault)
{
    Rig rig;
    rig.board->idle(3600);
    TEST_ASSERT_FALSE(rig.control().alerts.active(Fault::StorageDamaged));
    TEST_ASSERT_TRUE(StatusLight::state(rig.control(), false) == Light::NoGrow);
    TEST_ASSERT_TRUE(has(rig.run("status"), "\"storage\":\"ok\""));
}

TEST(test_wiring_setup_damage_elsewhere_is_named_too)
{
    for (const char* key : {"grow", "settings"})
    {
        Rig rig;
        rig.wire();
        TEST_ASSERT_TRUE(rig.ok("set rest 45"));
        TEST_ASSERT_TRUE(rig.ok("grow start test"));
        rig.board->idle();
        rig.damage();
        uint32_t damaged = 0;
        for (auto& blob : rig.media.store.blobs)
            if (blob.first.compare(0, 3, key, 3) == 0 ||
                blob.first.compare(0, 3, std::string(key) == "grow" ? "sta" : "set") == 0)
                blob.second.assign(blob.second.size(), 0xA5), ++damaged;
        TEST_ASSERT_EQUAL_UINT32(2, damaged);
        rig.reboot();
        rig.board->idle();
        TEST_ASSERT_TRUE(has(rig.run("alerts storage"),
                             "The saved wiring could not be read. Saved settings or the grow could "
                             "not be read either, please check them. Nothing is switched"));
        TEST_ASSERT_TRUE(has(rig.run("status"), "\"storage\":\"several-lost\""));
    }
}

TEST(test_wiring_setup_damaged_wiring_is_not_reported_as_ok_storage)
{
    Rig rig;
    rig.wire();
    rig.damage();
    rig.reboot();
    TEST_ASSERT_TRUE(has(rig.run("status"), "\"storage\":\"wiring-lost\""));
}

// The history task takes its turns from the start of each gap between reads.
TEST(test_wiring_setup_an_unwired_sensor_keeps_the_pace_of_reads)
{
    ReadPace pace;
    pace.start(0);
    uint32_t turns = 0;
    bool was = false;
    for (uint32_t nowMs = 0; nowMs < 20000; ++nowMs)
    {
        pace.due(nowMs);
        const bool quiet = pace.idleFor(nowMs, 1000);
        turns += quiet && !was;
        was = quiet;
    }
    TEST_ASSERT_EQUAL_UINT32(10, turns);
}

TEST(test_wiring_setup_resetting_the_settings_leaves_it)
{
    Rig rig;
    rig.wire();
    TEST_ASSERT_TRUE(rig.ok("set rest 45"));
    TEST_ASSERT_TRUE(rig.ok("set defaults yes"));
    rig.reboot();
    TEST_ASSERT_TRUE(rig.control().wired);
    TEST_ASSERT_EQUAL_UINT8(8, rig.board->wiring.wiring().fansPin);
}

namespace
{
// The web app's side of the same board.
std::string web(Rig& rig, std::string message, bool& restart)
{
    static std::unique_ptr<WebApi> api;
    api = std::make_unique<WebApi>(WebApi::Env{
        rig.control(), rig.net, nullptr, rig.board->lifecycle, *rig.board, rig.board->wiring});
    restart = api->handle(1, &message[0], {rig.board->uptimeS * 1000, 0, rig.board->now()}) ==
              WebApi::Action::Restart;
    const std::string reply = api->reply();
    rig.board->step();
    return reply;
}

std::string wiringSet(const char* pins, const char* more = ",\"confirm\":true")
{
    return std::string("{\"cmd\":\"wiring_set\",\"sensor\":\"dht11\",") + pins + more + "}";
}

std::string state(Rig& rig)
{
    static WebState builder;
    char out[WebState::kSize];
    builder.build({rig.control(), rig.net, nullptr, rig.board->lifecycle, "v9"}, 0,
                  rig.board->now(), out, sizeof(out));
    return out;
}

constexpr const char* kPins =
    "\"sensor_pin\":7,\"fans_pin\":8,\"mister_pin\":9,\"relay_on\":\"high\"";
}  // namespace

TEST(test_wiring_setup_the_web_reads_and_sets_it_by_the_same_rules)
{
    Rig rig;
    bool restart = false;
    TEST_ASSERT_TRUE(has(state(rig), "\"wiring\":\"unset\""));
    TEST_ASSERT_TRUE(
        has(web(rig, "{\"cmd\":\"wiring\"}", restart), "\"state\":\"unset\",\"sensor\":null"));
    TEST_ASSERT_TRUE(has(web(rig, "{\"cmd\":\"grow_start\",\"name\":\"test\"}", restart),
                         "the wiring is not set"));
    TEST_ASSERT_TRUE(has(web(rig,
                             "{\"cmd\":\"override\",\"output\":\"fans\",\"mode\":\"on\","
                             "\"seconds\":10}",
                             restart),
                         "the wiring is not set"));

    TEST_ASSERT_TRUE(has(web(rig, wiringSet(kPins, ""), restart), "confirm"));
    TEST_ASSERT_FALSE(restart);
    TEST_ASSERT_TRUE(has(web(rig,
                             wiringSet("\"sensor_pin\":7,\"fans_pin\":7,\"mister_pin\":9,"
                                       "\"relay_on\":\"high\""),
                             restart),
                         "only once"));
    TEST_ASSERT_TRUE(
        has(web(rig, wiringSet("\"sensor_pin\":7,\"relay_on\":1"), restart), "must be text"));
    TEST_ASSERT_TRUE(has(web(rig, wiringSet("\"sensor_pin\":7"), restart), "the fans' pin"));
    TEST_ASSERT_FALSE(restart);
    TEST_ASSERT_TRUE(has(web(rig, wiringSet(kPins), restart), "\"ok\":true"));
    TEST_ASSERT_TRUE(restart);

    TEST_ASSERT_TRUE(has(web(rig, "{\"cmd\":\"refilled\"}", restart), "the wiring is not set"));

    rig.reboot();
    TEST_ASSERT_TRUE(has(state(rig), "\"wiring\":\"set\""));
    TEST_ASSERT_TRUE(
        has(web(rig, "{\"cmd\":\"wiring\"}", restart), "\"mister_pin\":9,\"relay_on\":\"high\""));
    TEST_ASSERT_TRUE(rig.ok("grow start test"));
    TEST_ASSERT_TRUE(has(web(rig, wiringSet(kPins), restart), "a grow is on"));
    TEST_ASSERT_FALSE(restart);

    rig.damage();
    rig.reboot();
    TEST_ASSERT_TRUE(has(state(rig), "\"wiring\":\"damaged\""));
    TEST_ASSERT_TRUE(has(web(rig, wiringSet(kPins), restart), "\"ok\":true"));
    TEST_ASSERT_TRUE(restart);
}
