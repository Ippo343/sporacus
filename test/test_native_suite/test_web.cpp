#include <unity.h>

#include <memory>
#include <string>

#define TEST_SUITE_NAME "test_web"
#include "../support/grow-rig.h"
#include "../support/registry.h"
#include "event-recorder.h"
#include "http-conditional.h"
#include "web-csv.h"
#include "web-hub.h"
#include "web-inbox.h"
#include "web-state.h"

namespace
{
bool has(const std::string& text, const std::string& part)
{
    return text.find(part) != std::string::npos;
}

// The API over a whole board, as the loop drives both.
struct Web
{
    GrowRig::Media media;
    GrowRig::Power power;
    GrowRig::Board board{media, power};
    NetCore net;
    Telegram telegram;
    EventRecorder events;
    WebApi api{{board.control, net, &telegram, board.lifecycle, board, board.wiring}};
    std::string seen;  // every reply and state
    bool restart = false;

    Web()
    {
        board.clockKnown(GrowRig::kUnix);
        step();  // the recorder's first look is not news
    }

    void step(uint32_t seconds = 1, bool fans = false, bool mister = false,
              const SensorReading* reading = nullptr)
    {
        board.step(seconds, fans, mister, reading);
        events.update(board.uptimeS * 1000ULL, board.control,
                      [&](const Event& event) { board.history.append(event); });
    }
    WebApi::Now now() const { return {board.uptimeS * 1000, 123456, board.now()}; }

    std::string send(const std::string& message)
    {
        std::string text = message;
        restart = api.handle(1, &text[0], now()) == WebApi::Action::Restart;
        for (uint32_t i = 0, client = 0; api.busy() && i < 10000; ++i) api.work(now(), client);
        const std::string reply = api.reply();
        seen += reply + "\n";
        step();
        step();
        return reply;
    }
    bool ok(const std::string& message) { return has(send(message), "\"ok\":true"); }
    bool refused(const std::string& message, const char* why = "")
    {
        const std::string reply = send(message);
        return has(reply, "\"ok\":false") && has(reply, why);
    }

    std::string state()
    {
        static WebState builder;
        char out[WebState::kSize];
        builder.build({board.control, net, &telegram, board.lifecycle, "v9"}, board.uptimeS * 1000,
                      board.now(), out, sizeof(out));
        seen += std::string(out) + "\n";
        return out;
    }

    std::string csv(const char* what, uint32_t report = 0, uint32_t chunk = 512)
    {
        CsvDownload download;
        if (!download.open(board, what, report)) return "?";
        std::string all;
        std::string buffer(chunk, '\0');
        for (uint32_t i = 0; i < 100000; ++i)
        {
            const int32_t n = download.read(&buffer[0], chunk);
            if (n == 0) break;
            if (n > 0) all.append(buffer, 0, static_cast<uint32_t>(n));
        }
        seen += all;
        return all;
    }
};

uint32_t count(const std::string& text, const std::string& part)
{
    uint32_t n = 0;
    for (size_t at = 0; (at = text.find(part, at)) != std::string::npos; at += part.size()) ++n;
    return n;
}
}  // namespace

TEST(a_request_is_a_flat_object_and_nothing_else)
{
    const auto parses = [](std::string text)
    {
        WebRequest request;
        return request.parse(&text[0]);
    };
    TEST_ASSERT_TRUE(parses("{}"));
    TEST_ASSERT_TRUE(parses(" { \"a\" : 1 , \"b\":\"x\",\"c\":true,\"d\":null } "));
    for (const char* bad :
         {"",
          "[]",
          "{",
          "{\"a\"}",
          "{\"a\":}",
          "{\"a\":1,}",
          "{\"a\":{}}",
          "{\"a\":[1]}",
          "{\"a\":1}x",
          "{a:1}",
          "{\"a\":nope}",
          "{\"a\":\"x}",
          "{\"a\":\"\\x\"}",
          "{\"a\":\"\\u0000\"}",
          "{\"a\":\"\\ud800\"}",
          "{\"a\":\"\\udc00\"}",
          "{\"a\":\"\n\"}",
          "{\"a\":\"\\u12\"}",
          "{\"a\":1 2}",
          "{\"a\":1,\"b\":1,\"c\":1,\"d\":1,\"e\":1,\"f\":1,\"g\":1,\"h\":1,\"i\":1}"})
        TEST_ASSERT_FALSE_MESSAGE(parses(bad), bad);
}

TEST(a_request_decodes_text_and_numbers)
{
    std::string text =
        "{\"s\":\"a\\\"b\\\\c\\n\\u00e9\\u20ac\\ud83c\\udf44\",\"n\":4294967295,\"t\":-12.5,"
        "\"big\":4294967296,\"b\":false}";
    WebRequest r;
    TEST_ASSERT_TRUE(r.parse(&text[0]));
    TEST_ASSERT_EQUAL_STRING("a\"b\\c\n\xC3\xA9\xE2\x82\xAC\xF0\x9F\x8D\x84", r.text("s"));
    uint32_t n = 0;
    int32_t tenths = 0;
    bool b = true;
    TEST_ASSERT_TRUE(r.number("n", n));
    TEST_ASSERT_EQUAL_UINT32(4294967295U, n);
    TEST_ASSERT_FALSE(r.number("big", n));
    TEST_ASSERT_FALSE(r.number("s", n));
    TEST_ASSERT_TRUE(r.tenths("t", tenths));
    TEST_ASSERT_EQUAL_INT32(-125, tenths);
    TEST_ASSERT_FALSE(r.tenths("big", tenths));
    TEST_ASSERT_TRUE(r.flag("b", b));
    TEST_ASSERT_FALSE(b);
    TEST_ASSERT_NULL(r.text("n"));
}

TEST(only_our_own_pages_may_talk_to_the_box)
{
    const WebGuard::Us us{{0x3201A8C0, 0x0104A8C0, 0}, "spore-box", false};
    for (const char* host :
         {"192.168.1.50", "192.168.4.1:80", "Spore-Box.local", "spore-box.local"})
        TEST_ASSERT_TRUE_MESSAGE(WebGuard::hostAllowed(host, us), host);
    for (const char* host : {"", "evil.com", "192.168.1.51", "192.168.1.50.evil.com",
                             "spore-box.local.evil.com", "spore-box", "127.0.0.1", "localhost",
                             "192.168.1.50:", "192.168.1.50:8a", "192.168.1.50@evil.com"})
        TEST_ASSERT_FALSE_MESSAGE(WebGuard::hostAllowed(host, us), host);
    TEST_ASSERT_TRUE(WebGuard::originAllowed(nullptr, "192.168.1.50", us));
    TEST_ASSERT_TRUE(WebGuard::originAllowed("http://192.168.1.50", "192.168.1.50", us));
    TEST_ASSERT_TRUE(WebGuard::originAllowed("HTTP://SPORE-BOX.local", "spore-box.local", us));
    for (const char* origin : {"null", "http://evil.com", "https://192.168.1.50",
                               "http://192.168.1.50.evil.com", "http://192.168.4.1"})
        TEST_ASSERT_FALSE_MESSAGE(WebGuard::originAllowed(origin, "192.168.1.50", us), origin);
    // A name that is not ours: DNS rebinding sends a matching pair.
    TEST_ASSERT_FALSE(WebGuard::originAllowed("http://evil.com", "evil.com", us));
}

TEST(a_phones_test_for_the_internet_is_sent_to_the_setup_page)
{
    const WebGuard::Us us{{0, 0x0104A8C0, 0}, "sporacus", false};
    for (const char* host : {"connectivitycheck.gstatic.com", "captive.apple.com",
                             "www.msftconnecttest.com", "evil.com"})
    {
        TEST_ASSERT_TRUE(WebGuard::route(host, us, true, true) == WebGuard::Route::Portal);
        TEST_ASSERT_TRUE(WebGuard::route(host, us, true, false) == WebGuard::Route::Refuse);
        TEST_ASSERT_TRUE(WebGuard::route(host, us, false, true) == WebGuard::Route::Refuse);
    }
    TEST_ASSERT_TRUE(WebGuard::route("192.168.4.1", us, true, true) == WebGuard::Route::Serve);
    TEST_ASSERT_TRUE(WebGuard::route("sporacus.local", us, false, true) == WebGuard::Route::Serve);
}

TEST(messages_wait_in_slots_until_the_loop_takes_them)
{
    auto inbox = std::make_unique<WebInbox>();
    const auto add = [&](uint32_t client, uint32_t index, uint32_t total, const char* piece)
    {
        return inbox->add(client, index, total, reinterpret_cast<const uint8_t*>(piece),
                          static_cast<uint32_t>(std::strlen(piece)));
    };
    const auto taken = WebInbox::Result::Taken;
    const auto busy = WebInbox::Result::Busy;
    uint32_t client = 0;
    TEST_ASSERT_TRUE(add(1, 0, 6, "abc") == taken);
    TEST_ASSERT_TRUE(add(2, 0, 2, "xy") == taken);
    TEST_ASSERT_TRUE(add(1, 3, 6, "def") == taken);
    char* message = inbox->next(client);
    TEST_ASSERT_EQUAL_STRING("xy", message);  // completed first
    TEST_ASSERT_EQUAL_UINT32(2, client);
    inbox->done();
    TEST_ASSERT_EQUAL_STRING("", message);  // wiped
    TEST_ASSERT_EQUAL_STRING("abcdef", inbox->next(client));
    inbox->done();
    TEST_ASSERT_NULL(inbox->next(client));

    TEST_ASSERT_TRUE(add(1, 0, 1, "a") == taken);
    TEST_ASSERT_TRUE(add(1, 0, 1, "b") == taken);
    TEST_ASSERT_TRUE(add(1, 0, 1, "c") == busy);  // two at once are enough
    for (uint32_t id = 2; id <= 5; ++id) TEST_ASSERT_TRUE(add(id, 0, 1, "d") == taken);
    TEST_ASSERT_TRUE(add(6, 0, 1, "e") == busy);  // full
    inbox->drop(1);
    TEST_ASSERT_TRUE(add(6, 0, 4, "ef") == taken);
    TEST_ASSERT_TRUE(add(6, 9, 4, "gh") == busy);  // past the end
    TEST_ASSERT_TRUE(add(6, 0, WebApi::kMessageSize, "a") == busy);
    TEST_ASSERT_TRUE(add(7, 2, 4, "gh") == taken);  // the rest of a refused one
}

TEST(four_clients_each_with_a_rate_and_a_size_limit)
{
    const WebGuard::Us us{{0, 0, 0}, nullptr, true};
    WebClients clients;
    TEST_ASSERT_FALSE(clients.connect(9, "evil.com", "", us, 0));
    for (uint32_t id = 1; id <= 4; ++id)
        TEST_ASSERT_TRUE(clients.connect(id, "127.0.0.1:80", "", us, 0));
    TEST_ASSERT_FALSE(clients.connect(5, "127.0.0.1:80", "", us, 0));
    clients.disconnect(2);
    TEST_ASSERT_TRUE(clients.connect(5, "127.0.0.1:80", "", us, 0));
    TEST_ASSERT_EQUAL_UINT32(4, clients.count());
    TEST_ASSERT_NOT_NULL(clients.accept(2, 1, 0));
    TEST_ASSERT_NOT_NULL(clients.accept(1, WebApi::kMessageSize, 0));
    uint32_t taken = 0;
    for (uint32_t i = 0; i < 100; ++i) taken += clients.accept(3, 10, 0) == nullptr;
    TEST_ASSERT_EQUAL_UINT32(WebGuard::Rate::kBurst, taken);
    TEST_ASSERT_NOT_NULL(clients.accept(3, 10, 40));
    TEST_ASSERT_NULL(clients.accept(3, 10, 50));
    TEST_ASSERT_NULL(clients.accept(4, 10, 50));
    char answer[kRefusalSize];
    const std::string message = "{\"cmd\":\"x\",\"id\":12,\"password\":\"p\"}";
    refusal(message.data(), message.size(), "why", answer);
    TEST_ASSERT_EQUAL_STRING("{\"type\":\"reply\",\"id\":12,\"ok\":false,\"error\":\"why\"}",
                             answer);
}

TEST(the_state_goes_out_once_a_second_and_soon_after_a_change)
{
    StatePush push;
    TEST_ASSERT_TRUE(push.due(5000));
    TEST_ASSERT_FALSE(push.due(5999));
    TEST_ASSERT_TRUE(push.due(6000));
    push.changed();
    TEST_ASSERT_FALSE(push.due(6100));
    TEST_ASSERT_TRUE(push.due(6200));
    TEST_ASSERT_FALSE(push.due(6400));
}

TEST(settings_change_through_control_and_are_logged_as_from_the_web)
{
    auto web = std::make_unique<Web>();
    TEST_ASSERT_TRUE(web->ok("{\"cmd\":\"set\",\"name\":\"target\",\"value\":88.5}"));
    TEST_ASSERT_EQUAL_INT32(885, web->board.control.settings.target);
    TEST_ASSERT_TRUE(web->refused("{\"cmd\":\"set\",\"name\":\"target\",\"value\":95}", "sensor"));
    TEST_ASSERT_TRUE(web->refused("{\"cmd\":\"set\",\"name\":\"rest\",\"value\":30.5}", "whole"));
    TEST_ASSERT_TRUE(web->refused("{\"cmd\":\"set\",\"name\":\"rest\",\"value\":\"30\"}"));
    TEST_ASSERT_TRUE(web->refused("{\"cmd\":\"set\",\"name\":\"nope\",\"value\":1}", "unknown"));
    TEST_ASSERT_TRUE(web->ok("{\"cmd\":\"set\",\"name\":\"rest\",\"value\":45}"));

    TEST_ASSERT_TRUE(web->refused("{\"cmd\":\"factory_reset\",\"confirm\":true}", "RESET"));
    TEST_ASSERT_TRUE(web->ok("{\"cmd\":\"factory_reset\",\"confirm\":\"RESET\"}"));
    TEST_ASSERT_EQUAL_INT32(900, web->board.control.settings.target);

    const std::string events = web->send("{\"cmd\":\"events\",\"filter\":\"yours\"}");
    TEST_ASSERT_EQUAL_UINT32(4, count(events, "\"by\":\"web\""));
    TEST_ASSERT_TRUE(has(events, "\"name\":\"target\",\"before\":88.5,\"after\":90.0"));
    TEST_ASSERT_EQUAL_UINT32(4, count(web->csv("events"), "\"web\""));
}

TEST(the_settings_table_comes_from_ksettings)
{
    auto web = std::make_unique<Web>();
    std::string all;
    for (uint32_t from = 0, i = 0; i < 10; ++i)
    {
        const std::string reply =
            web->send("{\"cmd\":\"settings\",\"from\":" + std::to_string(from) + "}");
        all += reply;
        const size_t at = reply.find("\"next\":");
        if (reply.compare(at + 7, 4, "null") == 0) break;
        from = static_cast<uint32_t>(std::stoul(reply.substr(at + 7)));
    }
    for (const SettingDef& def : kSettings)
        TEST_ASSERT_EQUAL_UINT32_MESSAGE(
            1, count(all, std::string("{\"name\":\"") + def.name + "\""), def.name);
}

TEST(destructive_commands_need_a_confirmation)
{
    auto web = std::make_unique<Web>();
    TEST_ASSERT_TRUE(web->ok("{\"cmd\":\"grow_start\",\"name\":\"Lion\"}"));
    for (const char* command : {"grow_abandon", "grow_finish", "diary_delete", "report_delete",
                                "wifi_remove", "telegram_off", "restart"})
    {
        const std::string message =
            std::string("{\"cmd\":\"") + command + "\",\"n\":1,\"entry\":1}";
        TEST_ASSERT_TRUE_MESSAGE(web->refused(message, "confirm"), command);
    }
    TEST_ASSERT_TRUE(web->board.control.grow);
    TEST_ASSERT_FALSE(web->restart);
    TEST_ASSERT_TRUE(web->ok("{\"cmd\":\"restart\",\"confirm\":true}"));
    TEST_ASSERT_TRUE(web->restart);
}

TEST(a_grow_is_kept_finished_and_read_back_as_a_report)
{
    auto web = std::make_unique<Web>();
    TEST_ASSERT_TRUE(web->ok("{\"cmd\":\"grow_start\",\"id\":7,\"name\":\"=Lion \\\"A\\\"\"}"));
    web->board.idle();
    TEST_ASSERT_TRUE(web->ok("{\"cmd\":\"note_add\",\"text\":\"=1+1, \\\"pins\\\"\"}"));
    web->board.idle(3);
    TEST_ASSERT_TRUE(web->ok("{\"cmd\":\"picking_add\",\"grams\":410}"));
    web->board.idle(3);
    TEST_ASSERT_TRUE(web->ok("{\"cmd\":\"picking_set\",\"entry\":2,\"grams\":420,\"flush\":2}"));
    web->board.idle(3);
    TEST_ASSERT_TRUE(web->refused("{\"cmd\":\"picking_add\",\"grams\":0}", "grams"));
    const std::string diary = web->send("{\"cmd\":\"diary\"}");
    TEST_ASSERT_TRUE(has(diary, "\"total_g\":420"));
    TEST_ASSERT_TRUE(has(diary, "\"text\":\"=1+1, \\\"pins\\\"\""));
    const std::string state = web->state();
    TEST_ASSERT_TRUE(has(state, "\"name\":\"=Lion \\\"A\\\"\""));
    TEST_ASSERT_TRUE(has(state, "\"grams\":420"));

    TEST_ASSERT_TRUE(web->ok("{\"cmd\":\"grow_finish\",\"confirm\":true,\"note\":\"good\"}"));
    TEST_ASSERT_TRUE(has(web->state(), "\"finishing\":true"));
    TEST_ASSERT_TRUE(web->board.run());
    const std::string reports = web->send("{\"cmd\":\"reports\"}");
    TEST_ASSERT_TRUE(has(reports, "\"n\":1,"));
    TEST_ASSERT_TRUE(has(reports, "\"grams\":420"));
    for (const char* part :
         {"summary", "flushes", "pickings", "notes", "days", "settings", "changes", "faults"})
        TEST_ASSERT_TRUE_MESSAGE(
            web->ok(std::string("{\"cmd\":\"report\",\"n\":1,\"part\":\"") + part + "\"}"), part);
    TEST_ASSERT_TRUE(web->refused("{\"cmd\":\"report\",\"n\":1,\"part\":\"x\"}", "no such part"));
    TEST_ASSERT_TRUE(web->refused("{\"cmd\":\"report\",\"n\":9}", "no such report"));
    const std::string csv = web->csv("report", 1, 64);
    TEST_ASSERT_TRUE(has(csv, "\"'=Lion \"\"A\"\"\""));
    TEST_ASSERT_TRUE(has(csv, "\"'=1+1, \"\"pins\"\"\""));
    TEST_ASSERT_TRUE(web->ok("{\"cmd\":\"report_delete\",\"n\":1,\"confirm\":true}"));
    web->board.idle(3);
    TEST_ASSERT_FALSE(has(web->send("{\"cmd\":\"reports\"}"), "\"n\":1,"));
}

TEST(the_app_is_not_sent_again_to_whoever_has_it)
{
    const char* tag = "\"0123456789abcdef\"";
    for (const char* had : {"\"0123456789abcdef\"", "W/\"0123456789abcdef\"", "*",
                            "\"old\", \"0123456789abcdef\"", " \"old\" ,W/\"0123456789abcdef\" "})
        TEST_ASSERT_TRUE_MESSAGE(HttpConditional::ifNoneMatch(had, tag), had);
    for (const char* had :
         {"", "\"old\"", "0123456789abcdef", "\"0123456789abcdef\"x", "\"0123456789abcde\"", " , "})
        TEST_ASSERT_FALSE_MESSAGE(HttpConditional::ifNoneMatch(had, tag), had);
    TEST_ASSERT_FALSE(HttpConditional::ifNoneMatch(nullptr, tag));
}

TEST(history_comes_in_pages_that_neither_lose_nor_repeat)
{
    auto web = std::make_unique<Web>();
    SensorReading reading;
    reading.state = SensorState::Ok;
    reading.temperatureTenths = 215;
    reading.humidityTenths = 870;
    for (uint32_t i = 0; i < 4000; ++i)
    {
        reading.timeMs = (web->board.uptimeS + 5) * 1000;
        web->step(5, i % 7 == 0, false, &reading);
    }
    std::string next;
    uint32_t points = 0;
    uint32_t pages = 0;
    uint32_t last = 0;
    std::string fixed;
    do {
        const std::string reply =
            web->send("{\"cmd\":\"history\",\"span\":3000,\"points\":600" + fixed + next + "}");
        TEST_ASSERT_TRUE(has(reply, "\"tier\":\"fine\""));
        TEST_ASSERT_TRUE(has(reply, "\"bucket\":5"));
        for (size_t at = reply.find("[18"); at != std::string::npos; at = reply.find("[18", at + 1))
        {
            const uint32_t t = static_cast<uint32_t>(std::stoul(reply.substr(at + 1)));
            TEST_ASSERT_TRUE(t > last);
            last = t;
            ++points;
        }
        // The same range for every page, whatever time has passed.
        const size_t from = reply.find("\"from\":");
        const size_t end = reply.find(",\"points\"");
        fixed = "," + reply.substr(from, end - from);
        const size_t at = reply.find("\"next\":\"");
        next = at == std::string::npos
                   ? ""
                   : ",\"next\":\"" + reply.substr(at + 8, reply.find('"', at + 8) - at - 8) + "\"";
        TEST_ASSERT_TRUE(++pages < 50);
    } while (!next.empty());
    TEST_ASSERT_TRUE(pages > 1);
    TEST_ASSERT_UINT32_WITHIN(5, 600, points);

    TEST_ASSERT_TRUE(
        has(web->send("{\"cmd\":\"history\",\"span\":864000}"), "\"tier\":\"medium\""));
    TEST_ASSERT_TRUE(
        has(web->send("{\"cmd\":\"history\",\"tier\":\"coarse\"}"), "\"tier\":\"coarse\""));
    TEST_ASSERT_TRUE(web->refused("{\"cmd\":\"history\",\"tier\":\"x\"}"));
    TEST_ASSERT_TRUE(web->refused("{\"cmd\":\"history\",\"next\":\"1:2\"}"));
    TEST_ASSERT_TRUE(web->ok(
        "{\"cmd\":\"history\",\"from\":1,\"to\":4294967295,\"points\":1,\"next\":\"9999:9:9:9\"}"));

    const std::string csv = web->csv("fine", 0, 100);
    TEST_ASSERT_EQUAL_STRING(csv.c_str(), web->csv("fine", 0, 1024).c_str());
    TEST_ASSERT_TRUE(count(csv, "\r\n") > 4000);
    TEST_ASSERT_TRUE(has(csv, "\"time_utc\",\"boot\""));
}

TEST(events_come_newest_first_in_pages)
{
    auto web = std::make_unique<Web>();
    for (uint32_t i = 0; i < 700; ++i)
    {
        Event event;
        event.uptimeS = web->board.uptimeS;
        event.kind = EventKind::Harvest;
        event.value = static_cast<uint16_t>(i);
        web->board.history.append(event);
        web->board.step();
    }
    std::string before;
    uint32_t expected = 700;
    for (uint32_t pages = 0; pages < 100; ++pages)
    {
        const std::string reply =
            web->send("{\"cmd\":\"events\",\"filter\":\"yours\"" + before + "}");
        for (size_t at = reply.find("\"grams\":"); at != std::string::npos;
             at = reply.find("\"grams\":", at + 1))
            TEST_ASSERT_EQUAL_UINT32(--expected, std::stoul(reply.substr(at + 8)));
        const size_t at = reply.find("\"before\":\"");
        if (at == std::string::npos) break;
        before =
            ",\"before\":\"" + reply.substr(at + 10, reply.find('"', at + 10) - at - 10) + "\"";
    }
    TEST_ASSERT_EQUAL_UINT32(0, expected);
}

TEST(passwords_and_tokens_go_in_and_never_come_out)
{
    auto web = std::make_unique<Web>();
    const char* const password = "sup3r-s3cret-pass";
    const char* const token = "123456789:AAHsecretSECRETsecretSECRETsecret_-9";
    TEST_ASSERT_TRUE(web->ok(
        std::string("{\"cmd\":\"wifi_add\",\"ssid\":\"Home\",\"password\":\"") + password + "\"}"));
    TEST_ASSERT_TRUE(
        web->ok(std::string("{\"cmd\":\"telegram_token\",\"token\":\"") + token + "\"}"));
    // Refused ones are not repeated either.
    TEST_ASSERT_TRUE(web->refused("{\"cmd\":\"wifi_add\",\"ssid\":\"x\",\"password\":\"sup3r\"}"));
    TEST_ASSERT_TRUE(web->refused("{\"cmd\":\"telegram_token\",\"token\":\"123456789:sup3r\"}"));
    TEST_ASSERT_TRUE(web->ok("{\"cmd\":\"grow_start\",\"name\":\"g\"}"));
    web->board.idle();
    TEST_ASSERT_TRUE(web->ok("{\"cmd\":\"telegram_code\"}"));
    TEST_ASSERT_TRUE(web->ok("{\"cmd\":\"telegram_commands\",\"on\":false}"));
    for (const char* command :
         {"settings", "rules", "wifi", "diary", "reports", "history", "events"})
        TEST_ASSERT_TRUE_MESSAGE(web->ok(std::string("{\"cmd\":\"") + command + "\"}"), command);
    web->state();
    for (const char* what : {"fine", "medium", "coarse", "events"}) web->csv(what);
    TEST_ASSERT_TRUE(web->ok("{\"cmd\":\"grow_finish\",\"confirm\":true}"));
    TEST_ASSERT_TRUE(web->board.run());
    web->csv("report", 1);
    TEST_ASSERT_TRUE(has(web->seen, "\"Home\""));
    for (const char* secret : {"sup3r", "secretSECRET", "AAHsecret"})
        TEST_ASSERT_FALSE_MESSAGE(has(web->seen, secret), secret);
}

TEST(network_clock_override_and_test_fault_commands)
{
    auto web = std::make_unique<Web>();
    TEST_ASSERT_TRUE(
        web->ok("{\"cmd\":\"override\",\"output\":\"fans\",\"mode\":\"on\",\"seconds\":60}"));
    TEST_ASSERT_TRUE(has(web->state(), "\"override\":{\"on\":true,\"left_s\":"));
    TEST_ASSERT_TRUE(web->ok("{\"cmd\":\"override\",\"output\":\"fans\",\"mode\":\"auto\"}"));
    TEST_ASSERT_TRUE(web->refused("{\"cmd\":\"override\",\"output\":\"x\",\"mode\":\"on\"}"));
    TEST_ASSERT_TRUE(web->refused(
        "{\"cmd\":\"override\",\"output\":\"fans\",\"mode\":\"on\",\"seconds\":99999}"));
    TEST_ASSERT_TRUE(web->ok("{\"cmd\":\"refilled\"}"));
    TEST_ASSERT_TRUE(web->ok("{\"cmd\":\"alert_test\",\"fault\":\"tank\"}"));
    TEST_ASSERT_TRUE(has(web->state(), "\"fault\":\"tank\",\"fake\":true"));
    TEST_ASSERT_TRUE(web->ok("{\"cmd\":\"alert_test\",\"off\":true}"));
    TEST_ASSERT_TRUE(web->ok("{\"cmd\":\"name\",\"name\":\"Spore Box\"}"));
    TEST_ASSERT_TRUE(has(web->state(), "\"host\":\"spore-box.local\""));
    TEST_ASSERT_TRUE(web->ok("{\"cmd\":\"timezone\",\"zone\":\"Europe/Berlin\"}"));
    TEST_ASSERT_TRUE(web->refused("{\"cmd\":\"timezone\",\"zone\":\"Moon\"}", "zone"));
    TEST_ASSERT_TRUE(web->ok("{\"cmd\":\"time\",\"unix\":1800000000}"));
    TEST_ASSERT_TRUE(web->refused("{\"cmd\":\"time\",\"unix\":5}"));
    TEST_ASSERT_TRUE(web->ok("{\"cmd\":\"wifi_scan\"}"));
    TEST_ASSERT_TRUE(has(web->send("{\"cmd\":\"wifi\"}"), "\"scanning\":true"));
    TEST_ASSERT_TRUE(web->refused("{\"cmd\":\"wifi_remove\",\"ssid\":\"no\",\"confirm\":true}"));
    TEST_ASSERT_TRUE(web->refused("{\"cmd\":\"nope\"}", "unknown command"));
    TEST_ASSERT_TRUE(web->refused("{\"cmd\":\"telegram_nope\"}", "unknown command"));
    TEST_ASSERT_TRUE(web->refused("rubbish", "not a command"));
    TEST_ASSERT_TRUE(has(web->send("{\"cmd\":\"nope\",\"id\":42}"), "\"id\":42"));
}

TEST(the_state_fits_with_every_fault_and_the_longest_names)
{
    auto web = std::make_unique<Web>();
    const std::string name(32, '"');
    std::string escaped;
    for (char c : name) escaped += std::string("\\") + c;
    web->net.setName(name.c_str());
    TEST_ASSERT_TRUE(web->ok("{\"cmd\":\"grow_start\",\"name\":\"" + escaped + "\"}"));
    Control& control = web->board.control;
    control.faults = Condition::kCrashLoop | Condition::kSettingsDamaged;
    control.sensor.injectReading(web->board.uptimeS * 1000, 100000000, 400, 100);
    web->board.step(2000);
    web->board.step(2000);
    const std::string state = web->state();
    TEST_ASSERT_EQUAL_CHAR('}', state.back());
    TEST_ASSERT_TRUE(has(state, "\"telegram\":{"));
    TEST_ASSERT_TRUE(count(state, "\"fault\":") >= 3);
}

TEST(a_busy_history_is_given_up_on_and_the_next_command_is_taken)
{
    auto web = std::make_unique<Web>();
    std::string message = "{\"cmd\":\"history\",\"id\":5}";
    web->api.handle(1, &message[0], web->now());
    TEST_ASSERT_TRUE(web->api.busy());
    uint32_t client = 0;
    WebApi::Now late = web->now();
    late.nowMs += WebApi::kJobMs;
    TEST_ASSERT_TRUE(web->api.work(late, client));
    TEST_ASSERT_FALSE(web->api.busy());
    TEST_ASSERT_TRUE(has(web->api.reply(), "\"id\":5,\"ok\":false"));
    TEST_ASSERT_TRUE(web->ok("{\"cmd\":\"rules\"}"));
}

TEST(without_a_clock_a_span_is_of_this_boot_alone)
{
    auto media = std::make_unique<GrowRig::Media>();
    GrowRig::Power power;
    {
        GrowRig::Board before{*media, power};
        before.step(5);
        for (uint32_t i = 0; i < 100; ++i) before.step(5);
    }
    GrowRig::Board board{*media, power};
    for (uint32_t i = 0; i < 20; ++i) board.step(5);
    NetCore net;
    WebApi api{{board.control, net, nullptr, board.lifecycle, board, board.wiring}};
    std::string message = "{\"cmd\":\"history\",\"span\":3600}";
    const WebApi::Now now{0, 0, board.now()};
    api.handle(1, &message[0], now);
    uint32_t client = 0;
    while (api.busy()) api.work(now, client);
    const std::string reply = api.reply();
    uint32_t points = 0;
    for (size_t at = reply.find("[0,"); at != std::string::npos; at = reply.find("[0,", at + 1))
        ++points;
    TEST_ASSERT_TRUE_MESSAGE(points > 0 && points <= 21, reply.c_str());
}

TEST(a_window_long_ago_comes_from_a_tier_that_still_holds_it)
{
    auto web = std::make_unique<Web>();
    const std::string from = std::to_string(web->board.now().unixS - 2 * 86400);
    const std::string to = std::to_string(web->board.now().unixS - 2 * 86400 + 3600);
    TEST_ASSERT_TRUE(has(web->send("{\"cmd\":\"history\",\"from\":" + from + ",\"to\":" + to + "}"),
                         "\"tier\":\"medium\""));
}

TEST(a_field_that_is_wrong_is_refused_and_not_guessed_at)
{
    auto web = std::make_unique<Web>();
    for (const char* bad :
         {"{\"cmd\":\"history\",\"span\":-1}", "{\"cmd\":\"history\",\"span\":3600.5}",
          "{\"cmd\":\"history\",\"from\":4294967296}", "{\"cmd\":\"settings\",\"from\":\"1\"}",
          "{\"cmd\":\"diary\",\"after\":-1}", "{\"cmd\":\"history\",\"next\":5}",
          "{\"cmd\":\"events\",\"filter\":5}", "{\"cmd\":\"alert_test\",\"off\":\"true\"}"})
        TEST_ASSERT_TRUE_MESSAGE(web->refused(bad), bad);
    TEST_ASSERT_TRUE(web->ok("{\"cmd\":\"grow_start\",\"name\":\"g\"}"));
    web->board.idle();
    TEST_ASSERT_TRUE(web->refused("{\"cmd\":\"grow_finish\",\"confirm\":true,\"note\":5}", "text"));
    TEST_ASSERT_TRUE(web->refused("{\"cmd\":\"picking_add\",\"grams\":5,\"flush\":0}", "flush"));
    TEST_ASSERT_TRUE(web->refused("{\"cmd\":\"picking_set\",\"entry\":1,\"grams\":0}", "grams"));
    TEST_ASSERT_TRUE(web->ok("{\"cmd\":\"time\",\"unix\":1800000000}"));
    TEST_ASSERT_TRUE(web->refused("{\"cmd\":\"time\",\"unix\":4294967295}", "time"));
}

TEST(a_network_name_that_is_not_text_stays_valid_json)
{
    auto web = std::make_unique<Web>();
    TEST_ASSERT_TRUE(
        web->ok("{\"cmd\":\"wifi_add\",\"ssid\":\"Caf\xE9 \xE2\x82\",\"password\":\"password1\"}"));
    TEST_ASSERT_TRUE(has(web->send("{\"cmd\":\"wifi\"}"), "\"Caf\\u00e9 \\u00e2\\u0082\""));
    TEST_ASSERT_TRUE(web->ok("{\"cmd\":\"name\",\"name\":\"Caf\xC3\xA9\"}"));
    TEST_ASSERT_TRUE(has(web->state(), "\"Caf\xC3\xA9\""));
    for (const char* bad :
         {"\x80", "\xC0\xAF", "\xE0\x80\x80", "\xED\xA0\x80", "\xF4\x90\x80\x80", "\xC3"})
        TEST_ASSERT_EQUAL_UINT32(0, TextCodec::utf8Length(bad));
    for (const char* good : {"a", "\xC3\xA9", "\xE2\x82\xAC", "\xF0\x9F\x8D\x84"})
        TEST_ASSERT_EQUAL_UINT32(std::string(good).size(), TextCodec::utf8Length(good));
}

TEST(a_report_deleted_while_it_downloads_says_the_file_is_not_whole)
{
    auto web = std::make_unique<Web>();
    TEST_ASSERT_TRUE(web->ok("{\"cmd\":\"grow_start\",\"name\":\"g\"}"));
    web->board.idle();
    TEST_ASSERT_TRUE(web->ok("{\"cmd\":\"grow_finish\",\"confirm\":true}"));
    TEST_ASSERT_TRUE(web->board.run());
    CsvDownload download;
    TEST_ASSERT_TRUE(download.open(web->board, "report", 1));
    char out[64];
    TEST_ASSERT_TRUE(download.read(out, sizeof(out)) > 0);
    TEST_ASSERT_TRUE(web->ok("{\"cmd\":\"report_delete\",\"n\":1,\"confirm\":true}"));
    web->board.idle(3);
    const int32_t n = download.read(out, sizeof(out));
    TEST_ASSERT_TRUE(has(std::string(out, static_cast<uint32_t>(n)), "incomplete"));
    TEST_ASSERT_EQUAL_INT32(0, download.read(out, sizeof(out)));
}

TEST(downloads_that_do_not_exist_are_refused)
{
    auto web = std::make_unique<Web>();
    TEST_ASSERT_EQUAL_STRING("?", web->csv("diary").c_str());
    TEST_ASSERT_EQUAL_STRING("?", web->csv("report", 0).c_str());
    TEST_ASSERT_EQUAL_STRING("?", web->csv("report", 3).c_str());
}

TEST(test_web_on_the_fast_clock_reads_but_changes_nothing)
{
    Web web;
    web.board.control.startFast(web.board.uptimeS * 1000, 60);
    for (const char* cmd :
         {R"({"cmd":"set","name":"rest","value":40})", R"({"cmd":"grow_start","name":"x"})",
          R"({"cmd":"refilled"})", R"({"cmd":"factory_reset","confirm":"RESET"})",
          R"({"cmd":"wifi_add","ssid":"a","password":"not-a-secret"})",
          R"({"cmd":"telegram_off","confirm":true})"})
        TEST_ASSERT_TRUE_MESSAGE(web.refused(cmd, "fast clock"), cmd);
    TEST_ASSERT_TRUE(web.ok(R"({"cmd":"settings"})"));
    const std::string state = web.state();
    TEST_ASSERT_TRUE(has(state, "Test on a fast clock"));
    TEST_ASSERT_TRUE(has(state, "\"mister\":{\"on\":false"));
    TEST_ASSERT_TRUE(web.ok(R"({"cmd":"restart","confirm":true})"));
    TEST_ASSERT_TRUE(web.restart);
}

TEST(a_banner_that_is_only_clearing_is_marked)
{
    auto web = std::make_unique<Web>();
    web->board.control.alerts.restore(1U << static_cast<uint8_t>(Fault::SensorFailed));
    web->step(2);
    const std::string state = web->state();
    TEST_ASSERT_TRUE(has(state, "\"title\":\"Sensor had failed\""));
    TEST_ASSERT_TRUE(has(state, "\"clearing\":true"));
}
