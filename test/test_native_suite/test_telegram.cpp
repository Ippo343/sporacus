#include <unity.h>

#include <algorithm>
#include <cstring>
#include <new>
#include <string>
#include <vector>

#define TEST_SUITE_NAME "test_telegram"
#include "../support/history-fixture.h"
#include "../support/registry.h"
#include "console.h"
#include "event-recorder.h"
#include "history.h"
#include "mem-store.h"
#include "telegram-commands.h"

namespace
{
const std::string kToken = "123456789:" + std::string(35, 'A');  // made up
const std::string kSecretPart = std::string(35, 'A');
constexpr uint32_t kNoon = 1798977600;  // 2027-01-03 12:00:00 UTC
constexpr int64_t kGroup = -1001234567890123;
constexpr int64_t kStranger = 4242;

using Net = TelegramWire::Result::Net;
using State = Telegram::State;

std::string http(uint32_t status, const std::string& body)
{
    return "HTTP/1.1 " + std::to_string(status) + " X\r\nContent-Type: application/json\r\n" +
           "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
}
std::string failure(uint32_t status, const std::string& parameters = "")
{
    return http(status, "{\"ok\":false,\"error_code\":" + std::to_string(status) +
                            ",\"description\":\"no\"" +
                            (parameters.empty() ? "" : ",\"parameters\":{" + parameters + "}") +
                            "}");
}

// Stands for api.telegram.org, at the level of bytes.
struct Server : TelegramWire::Transport
{
    struct Message
    {
        int64_t id;
        int64_t chat;
        uint32_t date;
        std::string json;
    };

    Open opens = Open::Ok;
    bool writes = true;
    bool replies = true;
    std::string scripted;  // the next reply, instead of the usual one
    std::vector<Message> updates;
    std::vector<std::string> requests;
    std::vector<std::string> sent;   // the bodies of the sendMessage calls that were confirmed
    std::vector<std::string> edits;  // every editMessageText body
    int64_t messageId = 5000000000;  // of the next message: past 32 bits
    std::string pending;
    std::string menu;
    size_t at = 0;
    int64_t nextId = 100;

    Open open(uint32_t) override { return opens; }
    void close() override {}
    bool write(const char* data, uint32_t size) override
    {
        const std::string request(data, size);
        requests.push_back(request);
        pending.clear();
        at = 0;
        if (!writes) return false;
        if (!replies) return true;
        if (!scripted.empty())
        {
            pending = scripted;
            scripted.clear();
        }
        else if (request.find("/getMe ") != std::string::npos)
            pending = http(200, "{\"ok\":true,\"result\":{\"id\":1,\"username\":\"spore_bot\"}}");
        else if (request.find("/setMyCommands ") != std::string::npos)
        {
            menu = request.substr(request.find("\r\n\r\n") + 4);
            pending = http(200, "{\"ok\":true,\"result\":true}");
        }
        else if (request.find("/sendMessage ") != std::string::npos)
        {
            sent.push_back(request.substr(request.find("\r\n\r\n") + 4));
            pending =
                http(200, "{\"ok\":true,\"result\":{\"message_id\":" + std::to_string(messageId++) +
                              "}}");
        }
        else if (request.find("/editMessageText ") != std::string::npos)
        {
            edits.push_back(request.substr(request.find("\r\n\r\n") + 4));
            pending = http(200, "{\"ok\":true,\"result\":{}}");
        }
        else
        {
            const int64_t offset = std::stoll(request.substr(request.find("\"offset\":") + 9));
            // Asking from an offset confirms what came before: Telegram forgets it.
            while (!updates.empty() && updates.front().id < offset) updates.erase(updates.begin());
            std::string result;
            for (const Message& m : updates)
                if (m.id >= offset)
                {
                    result = m.json;
                    break;
                }
            pending = http(200, "{\"ok\":true,\"result\":[" + result + "]}");
        }
        return true;
    }
    uint32_t read(char* to, uint32_t size) override
    {
        const uint32_t n =
            static_cast<uint32_t>(std::min<size_t>(std::min(size, 7U), pending.size() - at));
        std::memcpy(to, pending.data() + at, n);
        at += n;
        return n;
    }

    // An update with these members beside update_id.
    void post(int64_t chat, const std::string& members)
    {
        const int64_t id = nextId++;
        updates.push_back(
            {id, chat, 0, "{\"update_id\":" + std::to_string(id) + "," + members + "}"});
    }
    void say(int64_t chat, const std::string& text, uint32_t date, const std::string& extra = "")
    {
        const int64_t id = nextId++;
        updates.push_back(
            {id, chat, date,
             "{\"update_id\":" + std::to_string(id) +
                 ",\"message\":{\"message_id\":1,\"from\":{\"id\":7,\"first_name\":\"A\"},"
                 "\"chat\":{\"id\":" +
                 std::to_string(chat) + ",\"type\":\"group\"},\"date\":" + std::to_string(date) +
                 ",\"text\":\"" + text + "\"" + extra + "}}"});
    }
};

struct Rig
{
    Server server;
    Telegram tg;
    Alerts alerts;
    ClimateSettings settings;
    AlertInput in;
    MemStore store;
    bool online = true;
    bool clock = true;
    int32_t clockS = 43200;  // local time of day
    uint32_t nowMs = 1000;
    uint32_t random = 123456;
    char out[TelegramWire::kRequestSize];
    char body[TelegramWire::kBodySize];

    FakeSensor sensor{{200, 900}};
    Control control{sensor, {200, 900}};

    Rig()
    {
        tg.setCommands(false);  // the alert tests count requests
        in.sensor = SensorPhase::Ok;
        in.temperatureTenths = 270;
        in.humidityTenths = 900;
        in.grow = true;
    }
    uint32_t unix() const { return clock ? kNoon + nowMs / 1000 : 0; }
    AlertText::Facts facts() const { return {alerts, settings, -1}; }

    // What the loop asks for next.
    bool take(TelegramWire::Job& job)
    {
        const auto answer = [&](Telegram::Command& c, uint32_t part, Explain::Text& text)
        { return TelegramCommands::answer(c, control, clockS, part, text); };
        const auto status = [&](Explain::Text& text)
        { TelegramCommands::live(control, clockS, text); };
        return tg.next(nowMs, online, unix(), facts(), job, answer, status);
    }
    // One loop: at most one job, answered at once. Returns it.
    bool step(TelegramWire::Job* seen = nullptr)
    {
        TelegramWire::Job job;
        if (!take(job)) return false;
        if (seen != nullptr) *seen = job;
        tg.done(TelegramWire::exchange(server, job, out, body), nowMs, alerts);
        return true;
    }
    void run(uint32_t seconds)
    {
        for (uint32_t i = 0; i < seconds; ++i)
        {
            nowMs += 1000;
            in.nowMs = nowMs;
            alerts.update(in, settings);
            step();
        }
    }
    std::string code()
    {
        TEST_ASSERT_NULL(tg.startCode(random++, nowMs));
        return tg.code(nowMs);
    }
    bool commanding = false;
    void connect()
    {
        tg.setCommands(commanding);
        TEST_ASSERT_NULL(tg.setToken(kToken.c_str()));
        server.say(kGroup, "/connect " + code(), unix());
        run(10);
        TEST_ASSERT_EQUAL_INT64(kGroup, tg.chat());
    }
    uint32_t count(const std::string& part) const
    {
        uint32_t n = 0;
        for (const std::string& s : server.sent)
            if (s.find(part) != std::string::npos) ++n;
        return n;
    }
    void heat(bool on) { in.temperatureTenths = on ? 320 : 270; }
    void reboot()
    {
        TEST_ASSERT_TRUE(tg.save(store));
        tg.~Telegram();
        new (&tg) Telegram();
        alerts = Alerts();
        tg.load(store);
    }
    std::string console(const std::string& line)
    {
        static FakeSensor real{{200, 900}};
        static Control control{real, {200, 900}};
        Console::DeviceInfo info{"v1", "power-on", 1, "none"};
        info.telegram = &tg;
        info.random = 123456;
        char reply[Console::kReplySize];
        Console::handle(line.c_str(), nowMs, control, info, reply, sizeof(reply));
        TEST_ASSERT_NULL_MESSAGE(std::strstr(reply, kSecretPart.c_str()), reply);
        return reply;
    }
};

void assertState(State expected, const Rig& rig)
{
    TEST_ASSERT_EQUAL_STRING(TelegramConsole::stateName(expected),
                             TelegramConsole::stateName(rig.tg.state()));
}
bool has(const std::string& text, const std::string& part)
{
    return text.find(part) != std::string::npos;
}
}  // namespace

TEST(test_telegram_console_connects_a_chat_without_showing_the_token)
{
    Rig rig;
    TEST_ASSERT_TRUE(has(rig.console("telegram"), "\"state\":\"off\""));
    TEST_ASSERT_TRUE(has(rig.console("telegram code"), "no token"));
    TEST_ASSERT_TRUE(has(rig.console("telegram test"), "no chat"));
    TEST_ASSERT_TRUE(has(rig.console("telegram token nonsense"), "not a bot token"));
    TEST_ASSERT_TRUE(has(rig.console("telegram tokn " + kToken), "expected"));
    TEST_ASSERT_TRUE(has(rig.console("telegram token " + kToken + "!"), "not a bot token"));
    TEST_ASSERT_TRUE(has(rig.console("telegram token " + kToken + " x"), "expected"));
    TEST_ASSERT_TRUE(has(rig.console("telegram token " + kToken), "\"token\":true"));
    TEST_ASSERT_TRUE(has(rig.console("telegram code"), "\"code\":\"123456\",\"code_s\":600"));
    rig.server.say(kGroup, "/connect@Spore_Bot 123456", rig.unix());
    rig.run(10);
    const std::string status = rig.console("telegram");
    TEST_ASSERT_TRUE_MESSAGE(has(status, "\"state\":\"connected\""), status.c_str());
    TEST_ASSERT_TRUE(has(status, "\"bot\":\"spore_bot\""));
    TEST_ASSERT_FALSE(has(status, "\"code\""));
    TEST_ASSERT_EQUAL_UINT32(1, rig.count("connected. Alerts"));
    TEST_ASSERT_TRUE(has(rig.server.sent[0], std::to_string(kGroup)));
    rig.console("telegram test");
    rig.run(10);
    TEST_ASSERT_EQUAL_UINT32(1, rig.count("TEST, nothing is wrong"));
    TEST_ASSERT_TRUE(
        has(rig.console("telegram off"), "\"token\":false,\"bot\":\"\",\"chat\":false"));
    for (const std::string& s : rig.server.sent) TEST_ASSERT_FALSE(has(s, kSecretPart));
}

TEST(test_telegram_polls_only_while_connecting)
{
    Rig rig;
    rig.connect();
    const size_t before = rig.server.requests.size();
    rig.run(3600);
    TEST_ASSERT_EQUAL_UINT32(before, rig.server.requests.size());
    rig.code();
    rig.run(700);  // until the code has expired
    const size_t polled = rig.server.requests.size();
    TEST_ASSERT_TRUE(polled > before);
    rig.run(100);
    TEST_ASSERT_EQUAL_UINT32(polled, rig.server.requests.size());
}

TEST(test_telegram_ignores_wrong_expired_old_and_foreign_codes)
{
    Rig rig;
    rig.tg.setToken(kToken.c_str());
    rig.server.say(kStranger, "/connect 123456", rig.unix() - 3600);  // from an earlier attempt
    const std::string code = rig.code();
    rig.server.say(kStranger, "hello", rig.unix());
    rig.server.say(kStranger, "/connect@other_bot " + code, rig.unix());
    rig.server.say(kStranger, "/connected " + code, rig.unix());
    for (uint32_t i = 0; i < Telegram::kAttempts - 1; ++i)
        rig.server.say(kStranger, "/connect 000000", rig.unix());
    rig.run(30);
    TEST_ASSERT_NOT_NULL(rig.tg.code(rig.nowMs));
    TEST_ASSERT_EQUAL_INT64(0, rig.tg.chat());
    rig.server.say(kStranger, "/connect 000000", rig.unix());
    rig.server.say(kStranger, "/connect " + code, rig.unix());  // too late: five wrong ones
    rig.run(30);
    TEST_ASSERT_NULL(rig.tg.code(rig.nowMs));
    TEST_ASSERT_EQUAL_INT64(0, rig.tg.chat());
    TEST_ASSERT_EQUAL_UINT32(0, rig.server.sent.size());  // silently

    rig.code();
    rig.run(601);
    rig.server.say(kStranger, "/connect " + code, rig.unix());
    rig.run(30);
    TEST_ASSERT_EQUAL_INT64(0, rig.tg.chat());
}

TEST(test_telegram_reconnects_to_another_chat_and_disconnects)
{
    Rig rig;
    rig.connect();
    rig.run(120);
    rig.server.say(555, "/connect " + rig.code(), rig.unix());
    rig.run(30);
    TEST_ASSERT_EQUAL_INT64(555, rig.tg.chat());
    const size_t before = rig.server.sent.size();
    rig.tg.off();
    rig.heat(true);
    rig.run(3600);
    TEST_ASSERT_EQUAL_UINT32(before, rig.server.sent.size());
    rig.connect();  // what is still wrong is told to the new chat
    TEST_ASSERT_EQUAL_UINT32(1, rig.count("Too hot!"));
}

TEST(test_telegram_sends_start_hourly_reminders_and_clear_over_a_day)
{
    Rig rig;
    rig.connect();
    rig.heat(true);
    rig.run(86400);
    TEST_ASSERT_EQUAL_UINT32(1, rig.count("Too hot!"));
    TEST_ASSERT_EQUAL_UINT32(23, rig.count("Reminder, Too hot"));
    rig.heat(false);
    rig.run(3600);
    TEST_ASSERT_EQUAL_UINT32(1, rig.count("Fixed: Too hot"));
    TEST_ASSERT_EQUAL_UINT32(0, rig.alerts.told());
}

TEST(test_telegram_long_outage_collapses_into_one_message)
{
    Rig rig;
    rig.connect();
    const size_t before = rig.server.sent.size();
    rig.online = false;
    rig.heat(true);
    rig.run(5 * 3600);
    assertState(State::NoWifi, rig);
    rig.heat(false);
    rig.run(3600);
    rig.online = true;
    rig.run(600);
    TEST_ASSERT_EQUAL_UINT32(before + 1, rig.server.sent.size());
    TEST_ASSERT_EQUAL_UINT32(1, rig.count("Earlier: Too hot"));
}

TEST(test_telegram_keeps_a_message_until_it_is_confirmed)
{
    Rig rig;
    rig.connect();
    rig.heat(true);
    rig.server.opens = TelegramWire::Transport::Open::Failed;
    rig.run(900);
    assertState(State::Unreachable, rig);
    const size_t tries = rig.server.requests.size();
    rig.server.opens = TelegramWire::Transport::Open::Ok;
    rig.server.replies = false;  // WiFi lost mid-send
    rig.run(900);
    TEST_ASSERT_TRUE(rig.server.requests.size() > tries);
    TEST_ASSERT_TRUE(rig.server.requests.size() < tries + 12);  // backing off
    TEST_ASSERT_EQUAL_UINT32(0, rig.alerts.told());
    rig.server.replies = true;
    rig.server.writes = false;
    rig.run(600);
    rig.server.writes = true;
    rig.server.scripted = "HTTP/1.1 200 OK\r\nContent-Length: 90\r\n\r\n{\"ok\":tr";
    rig.run(600);
    TEST_ASSERT_EQUAL_UINT32(1, rig.count("Too hot!"));
    TEST_ASSERT_TRUE(rig.alerts.told() != 0);
    assertState(State::Connected, rig);
}

TEST(test_telegram_waits_for_a_clock_and_for_a_certificate_date)
{
    Rig rig;
    rig.clock = false;
    rig.tg.setToken(kToken.c_str());
    rig.code();
    rig.run(60);
    assertState(State::NoClock, rig);
    TEST_ASSERT_EQUAL_UINT32(0, rig.server.requests.size());
    rig.clock = true;
    rig.server.opens = TelegramWire::Transport::Open::BadDate;
    rig.run(60);
    assertState(State::CertificateDate, rig);
    TEST_ASSERT_EQUAL_UINT32(0, rig.server.requests.size());
}

TEST(test_telegram_honours_retry_after)
{
    Rig rig;
    rig.connect();
    rig.heat(true);
    rig.run(299);
    rig.server.scripted = failure(429, "\"retry_after\":120");
    rig.run(30);
    assertState(State::RateLimited, rig);
    const size_t before = rig.server.requests.size();
    rig.tg.test();  // does not cut it short
    rig.run(80);
    TEST_ASSERT_EQUAL_UINT32(before, rig.server.requests.size());
    rig.run(60);
    TEST_ASSERT_EQUAL_UINT32(1, rig.count("Too hot!"));
}

TEST(test_telegram_stops_on_a_wrong_token_until_a_new_one)
{
    Rig rig;
    rig.connect();
    rig.server.scripted = failure(401);
    rig.tg.test();
    rig.run(3600);
    assertState(State::TokenRejected, rig);
    const size_t before = rig.server.requests.size();
    rig.heat(true);
    rig.run(3600);
    TEST_ASSERT_EQUAL_UINT32(before, rig.server.requests.size());
    rig.tg.setToken((kToken.substr(0, kToken.size() - 1) + "B").c_str());  // the same bot
    rig.run(60);
    TEST_ASSERT_EQUAL_INT64(kGroup, rig.tg.chat());
    TEST_ASSERT_EQUAL_UINT32(1, rig.count("Too hot!"));
    rig.tg.setToken(("987:" + kSecretPart).c_str());  // another bot
    TEST_ASSERT_EQUAL_INT64(0, rig.tg.chat());
}

TEST(test_telegram_tries_rarely_once_removed_from_the_chat)
{
    Rig rig;
    rig.connect();
    rig.run(10);
    rig.server.scripted = failure(403);
    rig.tg.test();
    rig.run(10);
    assertState(State::ChatRefused, rig);
    const size_t before = rig.server.requests.size();
    rig.run(580);
    TEST_ASSERT_EQUAL_UINT32(before, rig.server.requests.size());
    rig.run(60);  // added again
    assertState(State::Connected, rig);
    TEST_ASSERT_EQUAL_UINT32(1, rig.count("TEST"));
}

TEST(test_telegram_follows_a_group_that_became_a_supergroup)
{
    Rig rig;
    rig.connect();
    rig.run(10);
    rig.server.scripted = failure(400, "\"migrate_to_chat_id\":-1009999999999999");
    rig.tg.test();
    rig.run(10);
    TEST_ASSERT_EQUAL_INT64(-1009999999999999, rig.tg.chat());
    TEST_ASSERT_TRUE(rig.tg.dirty());
    TEST_ASSERT_TRUE(has(rig.server.sent.back(), "-1009999999999999"));
    // Also from the service message, while polling.
    rig.code();
    rig.server.say(-1009999999999999, "", rig.unix(), ",\"migrate_to_chat_id\":-100777");
    rig.run(10);
    TEST_ASSERT_EQUAL_INT64(-100777, rig.tg.chat());
}

TEST(test_telegram_survives_a_reboot_at_each_step)
{
    Rig rig;
    rig.reboot();
    assertState(State::Off, rig);
    rig.tg.setToken(kToken.c_str());
    rig.reboot();
    TEST_ASSERT_TRUE(rig.tg.configured());
    rig.code();
    rig.reboot();  // the code is gone
    TEST_ASSERT_NULL(rig.tg.code(rig.nowMs));
    rig.server.say(kGroup, "/connect " + rig.code(), rig.unix());
    rig.run(10);
    rig.reboot();
    TEST_ASSERT_EQUAL_INT64(kGroup, rig.tg.chat());
    rig.heat(true);
    rig.run(600);
    TEST_ASSERT_EQUAL_UINT32(1, rig.count("Too hot!"));
    const uint8_t told = rig.alerts.told();
    rig.reboot();
    rig.alerts.restore(told);
    rig.run(600);
    TEST_ASSERT_EQUAL_UINT32(1, rig.count("Too hot!"));
    rig.tg.off();
    rig.reboot();
    TEST_ASSERT_FALSE(rig.tg.configured());
}

TEST(test_telegram_saves_survive_a_power_cut_at_every_write)
{
    for (uint32_t cut = 0; cut < 2; ++cut)
        for (uint32_t torn = 0; torn < MemStore::kTorn; ++torn)
        {
            Rig rig;
            rig.connect();
            TEST_ASSERT_TRUE(rig.tg.save(rig.store));
            rig.tg.off();
            rig.store.writesLeft = cut;
            rig.store.torn = static_cast<MemStore::Torn>(torn);
            TEST_ASSERT_FALSE(rig.tg.save(rig.store));
            TEST_ASSERT_TRUE(rig.tg.dirty());
            rig.store.powerOn();
            Telegram after;
            after.load(rig.store);
            TEST_ASSERT_TRUE(after.chat() == 0 || after.chat() == kGroup);
            TEST_ASSERT_TRUE(after.configured() == (after.chat() != 0));
        }
}

TEST(test_telegram_drops_an_answer_for_a_token_that_has_gone)
{
    Rig rig;
    rig.connect();
    rig.run(10);
    rig.tg.test();
    TelegramWire::Job job;
    TEST_ASSERT_TRUE(rig.take(job));
    TEST_ASSERT_FALSE(rig.take(job));  // one at a time
    rig.tg.off();
    const TelegramWire::Result r = TelegramWire::exchange(rig.server, job, rig.out, rig.body);
    rig.tg.done(r, rig.nowMs, rig.alerts);
    assertState(State::Off, rig);
}

TEST(test_telegram_gets_past_an_oversized_update)
{
    Rig rig;
    rig.tg.setToken(kToken.c_str());
    const std::string code = rig.code();
    rig.server.say(kStranger, std::string(9000, 'x'), rig.unix());
    rig.server.say(kStranger, std::string(70000, 'y'), rig.unix());
    rig.server.say(kGroup, "/connect " + code, rig.unix());
    rig.run(30);
    TEST_ASSERT_EQUAL_INT64(kGroup, rig.tg.chat());
}

TEST(test_telegram_replies_of_any_shape_are_harmless)
{
    const std::string good =
        "{\"ok\":true,\"result\":[{\"update_id\":5,\"message\":{\"chat\":"
        "{\"id\":-7},\"date\":9,\"text\":\"a\\u00e9\\\"}\"}}]}";
    std::vector<std::string> replies = {
        "",
        "junk\r\n\r\n",
        "HTTP/1.1 200 OK\r\n\r\n",
        "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\nzz\r\n",
        "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\nffffffffff\r\n",
        "HTTP/1.1 200 OK\r\nContent-Length: 99999999999999999999\r\n\r\n{",
        "HTTP/1.1 502 Bad Gateway\r\n\r\n<html>",
        http(200, std::string(4000, '[')),
        http(200, "{\"ok\":true,\"result\":[{\"update_id\":99999999999999999999999}]}"),
        http(200, "{\"ok\":true,\"result\":{\"username\":\"<script>\"}}"),
        std::string(1000, 'h'),
    };
    for (size_t i = 0; i < good.size(); ++i) replies.push_back(http(200, good.substr(0, i)));
    for (size_t i = 0; i < http(200, good).size(); ++i)
        replies.push_back(http(200, good).substr(0, i));
    Rig rig;
    for (const std::string& reply : replies)
        for (const auto kind : {TelegramWire::Job::Kind::GetMe, TelegramWire::Job::Kind::Poll,
                                TelegramWire::Job::Kind::Send})
        {
            TelegramWire::Job job;
            job.kind = kind;
            rig.server.scripted = reply.empty() ? "x" : reply;
            const TelegramWire::Result r =
                TelegramWire::exchange(rig.server, job, rig.out, rig.body);
            TEST_ASSERT_TRUE(r.bot[0] == '\0');
            TEST_ASSERT_TRUE(r.update.chat == 0 || r.update.chat == -7);
        }
}

TEST(test_telegram_reads_a_chunked_reply_and_escapes_what_it_sends)
{
    Rig rig;
    TelegramWire::Job job;
    job.kind = TelegramWire::Job::Kind::Send;
    job.chat = kGroup;
    std::strcpy(job.text, "a \"b\" \\ \n");
    rig.server.scripted =
        "HTTP/1.1 200 OK\r\nTransfer-Encoding: "
        "chunked\r\n\r\n5\r\n{\"ok\"\r\n6\r\n:true}\r\n0\r\n\r\n";
    const TelegramWire::Result r = TelegramWire::exchange(rig.server, job, rig.out, rig.body);
    TEST_ASSERT_TRUE(r.net == Net::Replied && r.ok);
    TEST_ASSERT_TRUE(has(rig.server.requests[0], "\"text\":\"a \\\"b\\\" \\\\ \\n\""));
    TEST_ASSERT_TRUE(has(rig.server.requests[0], "Content-Length: "));
    TEST_ASSERT_TRUE(has(rig.server.requests[0], std::string("/bot") + job.token + "/sendMessage"));
}

TEST(test_telegram_judges_a_certificates_days_and_reports_a_damaged_record)
{
    using TelegramWire::validOn;
    TEST_ASSERT_TRUE(validOn(20270103, 20270104, 20270104, 20280101));
    TEST_ASSERT_FALSE(validOn(20270103, 20270104, 20270105, 20280101));
    TEST_ASSERT_TRUE(validOn(20270103, 20270104, 20260101, 20270103));
    TEST_ASSERT_FALSE(validOn(20270103, 20270104, 20260101, 20270102));
    MemStore store;
    Telegram tg;
    TEST_ASSERT_TRUE(tg.load(store));
    store.blobs["tga"] = store.blobs["tgb"] = {1, 2, 3};
    TEST_ASSERT_FALSE(tg.load(store));
    TEST_ASSERT_FALSE(tg.configured());
}

TEST(test_telegram_tells_a_new_chat_what_is_still_on)
{
    Rig rig;
    rig.connect();
    rig.heat(true);
    rig.run(600);
    TEST_ASSERT_EQUAL_UINT32(1, rig.count("Too hot!"));
    rig.server.say(555, "/connect " + rig.code(), rig.unix());
    rig.run(30);
    TEST_ASSERT_EQUAL_UINT32(2, rig.count("Too hot!"));
    TEST_ASSERT_TRUE(has(rig.server.sent.back(), "555"));
}

TEST(test_telegram_retries_at_once_when_wifi_returns_and_forgets_old_trouble)
{
    Rig rig;
    rig.connect();
    rig.run(10);
    rig.tg.test();
    rig.server.opens = TelegramWire::Transport::Open::Failed;
    rig.run(1000);  // backed off to 5 min
    rig.server.opens = TelegramWire::Transport::Open::Ok;
    rig.online = false;
    rig.run(1);
    rig.online = true;
    rig.run(1);
    TEST_ASSERT_EQUAL_UINT32(1, rig.count("TEST"));
    rig.server.opens = TelegramWire::Transport::Open::Failed;
    rig.code();
    rig.run(1000);  // the code has expired: nothing left to try
    assertState(State::Connected, rig);
}

TEST(test_telegram_gives_no_code_for_a_rejected_token)
{
    Rig rig;
    rig.tg.setToken(kToken.c_str());
    rig.server.scripted = failure(401);
    rig.run(5);
    TEST_ASSERT_EQUAL_STRING("token rejected", rig.tg.startCode(1, rig.nowMs));
}

namespace
{
std::string chatJson(int64_t chat)
{
    return "\"chat\":{\"id\":" + std::to_string(chat) + ",\"type\":\"supergroup\"}";
}
// A message of the given chat, from a member called `name`.
std::string message(const Rig& rig, const std::string& text, const std::string& extra = "",
                    const std::string& name = "Ann", int64_t chat = kGroup, bool bot = false)
{
    return "\"message\":{\"message_id\":1,\"from\":{\"id\":7,\"is_bot\":" +
           std::string(bot ? "true" : "false") + ",\"first_name\":\"" + name + "\"}," +
           chatJson(chat) + ",\"date\":" + std::to_string(rig.unix()) + extra + ",\"text\":\"" +
           text + "\"}";
}

// A connected rig that takes commands, with a box that is being read.
struct Chat : Rig
{
    Chat()
    {
        commanding = true;
        connect();
        control.grow = true;
        std::strcpy(control.growInfo.name, "test grow");
        control.growInfo.day = 5;
        control.growInfo.dayExact = true;
        box(10);
        server.sent.clear();
    }
    void box(uint32_t seconds)
    {
        for (uint32_t i = 0; i < seconds; ++i)
        {
            sensor.set(270, 890);
            control.update(nowMs);
            run(1);
        }
    }
    // What the box answers to one message.
    std::string ask(const std::string& text, uint32_t seconds = 20)
    {
        server.sent.clear();
        server.post(kGroup, message(*this, text));
        box(seconds);
        std::string all;
        for (const std::string& s : server.sent) all += s + "\n";
        return all;
    }
    uint32_t asked(const std::string& method) const
    {
        uint32_t n = 0;
        for (const std::string& r : server.requests)
            if (r.find("/" + method + " ") != std::string::npos) ++n;
        return n;
    }
};

int32_t target(const Chat& c) { return c.control.settings.target; }
}  // namespace

TEST(test_telegram_commands_only_from_members_own_messages)
{
    Chat c;
    const int64_t before = target(c);
    const std::string set = "/set target 60";
    c.server.post(kStranger, message(c, set, "", "Eve", kStranger));  // private, a stranger
    c.server.post(7, message(c, set, "", "Ann", 7));                  // private, even from a member
    c.server.post(kGroup, message(c, set, "", "B", kGroup, true));    // a bot
    c.server.post(kGroup, message(c, set, ",\"forward_origin\":{\"type\":\"user\"}"));
    c.server.post(kGroup, message(c, set, ",\"forward_date\":5"));
    c.server.post(kGroup, message(c, set, ",\"via_bot\":{\"id\":1}"));
    c.server.post(kGroup, message(c, set, ",\"sender_chat\":{\"id\":-100999}"));
    c.server.post(kGroup, "\"edited_" + message(c, set).substr(1));
    c.server.post(kGroup, "\"channel_post\":{" + chatJson(kGroup) + ",\"text\":\"" + set + "\"}");
    c.server.post(kGroup, "\"message\":{" + chatJson(kGroup) + ",\"date\":" +
                              std::to_string(c.unix()) + ",\"caption\":\"" + set + "\"}");
    c.server.post(kGroup, message(c, "/set@other_bot target 60"));
    for (const char* chatter :
         {"hello", "set target 60", " /set target 60", "/", "//x", "/connect 123456", "/play",
          "/get", "/hello", "/yes", "/top", "target /set 60"})
        c.server.post(kGroup, message(c, chatter));
    c.box(60);
    TEST_ASSERT_EQUAL_INT32(before, target(c));
    TEST_ASSERT_EQUAL_UINT32(0, c.server.sent.size());

    // Any member, an anonymous admin among them; addressed by name in any case.
    TEST_ASSERT_TRUE(has(c.ask("/SET@Spore_Bot Target 88"), "target: 90% -> 88%"));
    c.server.post(kGroup, message(c, "/set target 87",
                                  ",\"sender_chat\":{\"id\":" + std::to_string(kGroup) + "}",
                                  "Group", kGroup, true));
    c.box(10);
    TEST_ASSERT_EQUAL_INT32(870, target(c));
    TEST_ASSERT_EQUAL_STRING("an admin", c.control.author.who);
}

TEST(test_telegram_commands_answer_status_help_and_unknown)
{
    Chat c;
    const std::string status = c.ask("/status");
    for (const char* part : {"Humidity 89%", "temperature 27", "Grow test grow, day 5",
                             "Last full fresh air: ", "No problems."})
        TEST_ASSERT_TRUE_MESSAGE(has(status, part), status.c_str());
    const std::string help = c.ask("/help");
    TEST_ASSERT_TRUE(has(help, "/set target 88"));
    TEST_ASSERT_EQUAL_STRING(help.c_str(), c.ask("/start").c_str());
    TEST_ASSERT_TRUE(has(c.ask("/mist@spore_bot 10"), "/help"));
    TEST_ASSERT_TRUE(has(c.ask("/stauts"), "/help"));
    for (const char* forbidden : {"/wifi@spore_bot", "/grow@spore_bot stop",
                                  "/telegram@spore_bot off", "/refilled@spore_bot"})
        TEST_ASSERT_TRUE(has(c.ask(forbidden), "I don't know that command"));
    TEST_ASSERT_TRUE(c.control.grow);
    TEST_ASSERT_TRUE(c.tg.configured());

    c.control.grow = false;
    TEST_ASSERT_TRUE(has(c.ask("/status"), "No grow."));
    c.control.grow = true;
    c.server.sent.clear();
    c.server.post(kGroup, message(c, "/status"));
    c.sensor.fail();
    for (uint32_t i = 0; i < 900; ++i)
    {
        c.control.update(c.nowMs);
        c.run(1);
    }
    c.server.sent.clear();
    c.server.post(kGroup, message(c, "/status"));
    c.run(20);
    TEST_ASSERT_TRUE(has(c.server.sent.back(), "No reading from the sensor."));
    TEST_ASSERT_TRUE(has(c.server.sent.back(), "Problems: Sensor failed"));
}

TEST(test_telegram_commands_list_every_setting_in_order)
{
    Chat c;
    const std::string all = c.ask("/settings", 60);
    TEST_ASSERT_TRUE(c.server.sent.size() > 1);
    size_t at = 0;
    for (const SettingDef& def : kSettings)
    {
        const size_t found = all.find(std::string(def.name) + ": ", at);
        TEST_ASSERT_TRUE_MESSAGE(found != std::string::npos, def.name);
        at = found;
    }
    TEST_ASSERT_TRUE(has(all, "Change one"));
    // The longest the values get still fits.
    ClimateSettings longest;
    for (const SettingDef& def : kSettings) longest.*def.field = def.max - (def.max > 60);
    uint32_t parts = 0;
    char text[TelegramWire::kTextSize];
    char request[TelegramWire::kRequestSize];
    for (;; ++parts)
    {
        Explain::Text out(text);
        if (!TelegramCommands::detail::settings(longest, parts, out, sizeof(text))) break;
        TEST_ASSERT_FALSE(out.truncated());
        TelegramWire::Job job;
        job.kind = TelegramWire::Job::Kind::Send;
        std::strcpy(job.text, text);
        TEST_ASSERT_TRUE(TelegramWire::request(job, request, sizeof(request)) > 0);
    }
    TEST_ASSERT_TRUE(parts > 1 && parts <= 4);
}

TEST(test_telegram_commands_read_values_as_people_write_them)
{
    using TelegramCommands::detail::parseValue;
    struct Case
    {
        const char* text;
        SettingUnit unit;
        int32_t value;
    };
    const Case good[] = {
        {"90", SettingUnit::Humidity, 900},
        {"90%", SettingUnit::Humidity, 900},
        {"90 %RH", SettingUnit::Humidity, 900},
        {"25.5", SettingUnit::Temperature, 255},
        {"25,5", SettingUnit::Temperature, 255},
        {"25 C", SettingUnit::Temperature, 250},
        {"25\xC2\xB0"
         "C",
         SettingUnit::Temperature, 250},
        {"10 min", SettingUnit::Seconds, 600},
        {"30s", SettingUnit::Seconds, 30},
        {"1.5 h", SettingUnit::Seconds, 5400},
        {"2 Hours", SettingUnit::Seconds, 7200},
        {"  40  ", SettingUnit::Percent, 40},
        {"ON", SettingUnit::Switch, 1},
        {"0", SettingUnit::Switch, 0},
        {"5", SettingUnit::Count, 5},
    };
    for (const Case& k : good)
    {
        const char* text = k.text;
        while (*text == ' ') ++text;
        int32_t value = -1;
        TEST_ASSERT_TRUE_MESSAGE(parseValue(text, k.unit, value), k.text);
        TEST_ASSERT_EQUAL_INT32_MESSAGE(k.value, value, k.text);
    }
    const Case bad[] = {
        {"", SettingUnit::Count, 0},
        {"ten", SettingUnit::Seconds, 0},
        {"10 m", SettingUnit::Seconds, 0},
        {"1,000", SettingUnit::Seconds, 0},
        {"1.2.3", SettingUnit::Humidity, 0},
        {"90 91", SettingUnit::Humidity, 0},
        {"1 min 30 s", SettingUnit::Seconds, 0},
        {"90 min", SettingUnit::Humidity, 0},
        {"25 F", SettingUnit::Temperature, 0},
        {"0.5 s", SettingUnit::Seconds, 0},
        {"2.5", SettingUnit::Count, 0},
        {".5", SettingUnit::Humidity, 0},
        {"5.", SettingUnit::Humidity, 0},
        {"9999999999", SettingUnit::Count, 0},
    };
    for (const Case& k : bad)
    {
        int32_t value = 0;
        TEST_ASSERT_FALSE_MESSAGE(parseValue(k.text, k.unit, value), k.text);
    }
}

TEST(test_telegram_commands_set_with_the_consoles_limits_and_plain_refusals)
{
    Chat c;
    TEST_ASSERT_TRUE(has(c.ask("/set target 88,5 %"), "target: 90% -> 88.5%"));
    TEST_ASSERT_TRUE(has(c.ask("/set target 88.5"), "target is already 88.5%."));
    TEST_ASSERT_TRUE(has(c.ask("/set settle 4 min"), "settle: 3 min -> 4 min"));
    TEST_ASSERT_TRUE(has(c.ask("/set target 40"), "from 50% to 100%"));
    TEST_ASSERT_TRUE(has(c.ask("/set target -5"), "from 50% to 100%"));
    TEST_ASSERT_TRUE(has(c.ask("/set target 95"), "what the sensor can confirm"));
    TEST_ASSERT_TRUE(has(c.ask("/set fresh_run 65"), "steps of 10 sec"));
    TEST_ASSERT_TRUE(has(c.ask("/set cold_limit 31"), "cold_limit must be below hot_limit"));
    TEST_ASSERT_TRUE(has(c.ask("/set target soon"), "I can't read that"));
    TEST_ASSERT_TRUE(has(c.ask("/set target"), "target is 88.5%"));
    TEST_ASSERT_TRUE(has(c.ask("/set targt 90"), "Did you mean target?"));
    TEST_ASSERT_TRUE(has(c.ask("/set pulse 90"), "Did you mean "));
    TEST_ASSERT_TRUE(has(c.ask("/set xyzzy 90"), "/settings lists them all"));
    TEST_ASSERT_TRUE(has(c.ask("/set"), "/set target 88"));
    TEST_ASSERT_TRUE(has(c.ask("/set target 80" + std::string(200, ' ') + "1"), "too long"));
    TEST_ASSERT_EQUAL_INT32(885, target(c));
    TEST_ASSERT_EQUAL_INT32(240, c.control.settings.settle);
    TEST_ASSERT_EQUAL_INT32(250, c.control.settings.coldLimit);
}

TEST(test_telegram_commands_say_in_the_log_who_changed_a_setting)
{
    Chat c;
    EventRecorder recorder;
    std::vector<Event> events;
    const auto record = [&]()
    {
        recorder.update(c.nowMs, c.control,
                        [&](const Event& e)
                        {
                            if (e.kind == EventKind::Setting) events.push_back(e);
                        });
    };
    record();
    // A formula, quotes, a line break, direction marks, and more than fits.
    c.server.post(kGroup, message(c, "/set target 88", "",
                                  "=+@-HY\\\"a\\\\n,n\\u202eJos\\u00e9 \\ud83c\\udf44\\u00e9\\u00e9"
                                  "\\u00e9\\u00e9\\u00e9\\u00e9"));
    c.box(10);
    record();
    c.control.change(kSettings[0], 870);  // the console
    record();
    TEST_ASSERT_EQUAL_UINT32(2, events.size());
    TEST_ASSERT_TRUE(events[0].source == SettingSource::Telegram);
    const std::string who = events[0].who;
    TEST_ASSERT_EQUAL_STRING("HYannJos\xC3\xA9 \xF0\x9F\x8D\x84\xC3\xA9\xC3\xA9", who.c_str());
    TEST_ASSERT_TRUE(events[1].source == SettingSource::Console);
    TEST_ASSERT_EQUAL_STRING("", events[1].who);

    // To flash and back, for names of every length.
    FakeFlash flash{HistoryFixture::kBytes};
    History history(flash);
    history.mount(0);
    std::vector<std::string> names = {""};
    for (uint32_t n = 1; n < kWhoSize; ++n) names.push_back(std::string(n, 'a' + n % 26));
    for (uint32_t i = 0; i < 300; ++i)
    {
        Event e = events[0];
        e.uptimeS = i;
        std::memset(e.who, 0, sizeof(e.who));
        std::strcpy(e.who, names[i % names.size()].c_str());
        e.source = i % 7 == 0 ? SettingSource::Console : SettingSource::Telegram;
        TEST_ASSERT_TRUE(history.append(e));
    }
    EventReader reader(history);
    EventEntry entry;
    uint32_t read = 0;
    for (;;)
    {
        const LogWalker::Step step = reader.next(entry);
        if (step == LogWalker::Step::End) break;
        if (step != LogWalker::Step::Entry) continue;
        TEST_ASSERT_EQUAL_UINT32(read, entry.event.uptimeS);
        TEST_ASSERT_EQUAL_STRING(names[read % names.size()].c_str(), entry.event.who);
        TEST_ASSERT_EQUAL_INT16(880, entry.event.after);
        ++read;
    }
    TEST_ASSERT_EQUAL_UINT32(300, read);
}

TEST(test_telegram_commands_run_once_whatever_is_lost)
{
    Chat c;
    // Restart before Telegram knows the command has arrived: not yet carried out, so once after.
    c.server.post(kGroup, message(c, "/set target 88"));
    TelegramWire::Job job;
    c.nowMs += 2000;
    TEST_ASSERT_TRUE(c.step(&job));
    TEST_ASSERT_TRUE(job.kind == TelegramWire::Job::Kind::Poll);
    TEST_ASSERT_EQUAL_INT32(900, target(c));
    c.reboot();
    c.box(10);
    TEST_ASSERT_EQUAL_INT32(880, target(c));
    TEST_ASSERT_EQUAL_UINT32(1, c.count("target: 90% -> 88%"));

    // Restart after: never offered again, also when its reply was never sent.
    c.server.sent.clear();
    c.server.post(kGroup, message(c, "/set target 87"));
    c.nowMs += 2000;
    TEST_ASSERT_TRUE(c.step());  // the poll that brings it
    TEST_ASSERT_TRUE(c.step());  // the acknowledgement
    c.control.settings.target = 900;
    c.reboot();
    c.control.settings.target = 900;
    c.box(30);
    TEST_ASSERT_EQUAL_INT32(900, target(c));
    TEST_ASSERT_EQUAL_UINT32(0, c.server.sent.size());

    // A lost reply is sent again, without carrying the command out again.
    c.server.post(kGroup, message(c, "/set target 86"));
    c.nowMs += 2000;
    TEST_ASSERT_TRUE(c.step());
    TEST_ASSERT_TRUE(c.step());
    c.server.replies = false;
    TEST_ASSERT_TRUE(c.step(&job));
    TEST_ASSERT_TRUE(job.kind == TelegramWire::Job::Kind::Send);
    c.server.replies = true;
    c.control.settings.target = 900;
    c.box(30);
    TEST_ASSERT_EQUAL_INT32(900, target(c));
    TEST_ASSERT_EQUAL_UINT32(1, c.count("target: 90% -> 86%"));
}

TEST(test_telegram_commands_older_than_two_minutes_do_nothing)
{
    Chat c;
    c.online = false;
    for (uint32_t i = 0; i < 5; ++i) c.server.post(kGroup, message(c, "/set target 60"));
    c.server.post(kGroup, message(c, "/play"));
    c.box(600);
    c.online = true;
    c.box(30);
    TEST_ASSERT_EQUAL_INT32(900, target(c));
    TEST_ASSERT_EQUAL_UINT32(1, c.server.sent.size());
    TEST_ASSERT_TRUE(has(c.server.sent[0], "too late"));
    TEST_ASSERT_TRUE(has(c.ask("/set target 89"), "90% -> 89%"));
}

TEST(test_telegram_commands_flood_is_slowed_and_alerts_go_first)
{
    Chat c;
    c.run(60);
    for (uint32_t i = 0; i < 100; ++i) c.server.post(kGroup, message(c, "/help"));
    c.box(30);
    TEST_ASSERT_TRUE(c.server.sent.size() <= 11);
    c.heat(true);
    c.in.nowMs = c.nowMs;
    const size_t before = c.server.sent.size();
    uint32_t waited = 0;
    while (c.count("Too hot!") == 0 && waited < 1200)
    {
        c.run(1);
        ++waited;
    }
    const uint32_t due = waited;
    Chat quiet;
    quiet.heat(true);
    uint32_t alone = 0;
    while (quiet.count("Too hot!") == 0 && alone < 1200)
    {
        quiet.run(1);
        ++alone;
    }
    TEST_ASSERT_TRUE(due <= alone + 5);
    TEST_ASSERT_TRUE(c.server.sent.size() > before);
    const size_t sent = c.server.sent.size();
    c.run(60);
    TEST_ASSERT_TRUE(c.server.sent.size() - sent <= Telegram::kRepliesPerMinute + 1);
}

TEST(test_telegram_commands_can_be_off_and_register_their_menu_once)
{
    Chat c;
    TEST_ASSERT_EQUAL_UINT32(1, c.asked("setMyCommands"));
    TEST_ASSERT_TRUE(has(c.server.menu, "\"command\":\"status\""));
    c.box(120);
    TEST_ASSERT_EQUAL_UINT32(1, c.asked("setMyCommands"));
    TEST_ASSERT_TRUE(has(c.console("telegram commands off"), "\"commands\":false"));
    TEST_ASSERT_TRUE(has(c.console("telegram commands maybe"), "expected"));
    const size_t before = c.server.requests.size();
    c.box(600);
    TEST_ASSERT_EQUAL_UINT32(before, c.server.requests.size());
    c.reboot();
    TEST_ASSERT_FALSE(c.tg.commands());
    TEST_ASSERT_TRUE(has(c.console("telegram commands on"), "\"commands\":true"));
    c.box(5);
    TEST_ASSERT_TRUE(c.server.requests.size() > before);
}

TEST(test_telegram_commands_survive_removal_and_a_new_group_id)
{
    Chat c;
    c.server.scripted = failure(403);
    c.tg.test();
    c.box(2);
    TEST_ASSERT_TRUE(has(c.ask("/status"), "Grow test grow"));  // added again: answered at once
    assertState(State::Connected, c);
    c.server.post(kGroup, "\"message\":{" + chatJson(kGroup) + ",\"date\":" +
                              std::to_string(c.unix()) + ",\"migrate_to_chat_id\":-100777}");
    c.box(30);
    TEST_ASSERT_EQUAL_INT64(-100777, c.tg.chat());
    c.server.sent.clear();
    c.server.post(-100777, message(c, "/set target 80", "", "Ann", -100777));
    c.box(20);
    TEST_ASSERT_EQUAL_INT32(800, target(c));
    TEST_ASSERT_TRUE(has(c.server.sent.back(), "-100777"));
    // A conflicting poller holds back the polls, not the alerts.
    c.server.scripted = failure(409);
    c.box(1);
    c.heat(true);
    c.run(900);
    TEST_ASSERT_EQUAL_UINT32(1, c.count("Too hot!"));
}

TEST(test_telegram_commands_survive_garbage)
{
    Chat c;
    uint32_t seed = 1;
    const auto random = [&](uint32_t below)
    {
        seed = seed * 1103515245 + 12345;
        return (seed >> 8) % below;
    };
    const char* pieces[] = {"/",          "set",  "settings", "status",  " ",        "target",
                            "@spore_bot", "90",   "%",        ",",       ".",        "-",
                            "\\n",        "\\\"", "\\u0000",  "\\ud800", "\xF0\x9F", "\xC3\xA9",
                            "\xFF",       "min",  "{",        "}",       "\\",       "99999999999"};
    for (uint32_t i = 0; i < 1500; ++i)
    {
        std::string text = random(2) != 0 ? "/set " : "/";
        for (uint32_t n = random(12); n > 0; --n) text += pieces[random(24)];
        std::string json = message(c, text, "", text);
        if (random(8) == 0) json = json.substr(0, random(static_cast<uint32_t>(json.size())));
        if (random(16) == 0) json += std::string(random(8000), 'x');
        c.server.post(kGroup, json);
        c.box(random(4) + 1);
    }
    c.box(400);
    TEST_ASSERT_TRUE(Climate::conflict(c.control.settings, 900) == nullptr);
    for (const std::string& s : c.server.sent) TEST_ASSERT_FALSE(has(s, kSecretPart));
    TEST_ASSERT_TRUE(has(c.ask("/status", 60), "Grow test grow"));
}

TEST(test_telegram_commands_an_evening_of_friends_and_an_alert)
{
    Chat c;
    const char* lines[] = {"/status",           "so how are the mushrooms",
                           "/set target 88",    "lol",
                           "/settings",         "/set target 89",
                           "/set taget 70",     "/help",
                           "/status@spore_bot", "/set light 10"};
    const char* names[] = {"Ann", "Ben", "Cleo"};
    for (uint32_t minute = 0; minute < 180; ++minute)
    {
        if (minute % 3 == 0)
            c.server.post(kGroup, message(c, lines[minute / 3 % 10], "", names[minute % 7 % 3]));
        if (minute == 45) c.heat(true);
        if (minute == 90) c.heat(false);
        c.box(60);
    }
    TEST_ASSERT_EQUAL_UINT32(1, c.count("Too hot!"));
    TEST_ASSERT_EQUAL_UINT32(1, c.count("Fixed: Too hot"));
    TEST_ASSERT_EQUAL_UINT32(12, c.count("Humidity 89%"));
    TEST_ASSERT_EQUAL_UINT32(6, c.count("Change one"));
    TEST_ASSERT_EQUAL_INT32(890, target(c));
    TEST_ASSERT_EQUAL_INT32(10, c.control.settings.light);
    TEST_ASSERT_EQUAL_UINT32(0, c.count("too late"));
}

TEST(test_telegram_commands_a_failing_long_poll_does_not_hold_back_alerts)
{
    Chat c;
    c.run(30);
    c.server.replies = false;
    c.run(900);  // the polls have backed off to the longest
    c.server.replies = true;
    c.heat(true);
    Chat quiet;
    quiet.heat(true);
    uint32_t held = 0;
    uint32_t alone = 0;
    for (; c.count("Too hot!") == 0 && held < 1200; ++held) c.run(1);
    for (; quiet.count("Too hot!") == 0 && alone < 1200; ++alone) quiet.run(1);
    TEST_ASSERT_TRUE(held <= alone + 5);
}

TEST(test_telegram_loads_a_record_from_before_commands_and_keeps_them_off_through_off)
{
    Chat c;
    TEST_ASSERT_TRUE(c.tg.save(c.store));
    SavedRecord record{"tga", "tgb"};
    uint8_t data[SavedRecord::kMaxPayload];
    uint32_t size = 0;
    bool redundant = false;
    TEST_ASSERT_TRUE(record.load(c.store, data, size, redundant) == SavedRecord::Load::Ok);
    TEST_ASSERT_TRUE(record.save(c.store, data, size - 1));
    Telegram old;
    old.setCommands(false);
    TEST_ASSERT_TRUE(old.load(c.store));
    TEST_ASSERT_TRUE(old.commands());
    TEST_ASSERT_EQUAL_INT64(kGroup, old.chat());
    old.setCommands(false);
    old.off();
    TEST_ASSERT_FALSE(old.commands());
}

namespace
{
const std::string kFirst = "\"message_id\":5000000001,";  // after the greeting

bool live(Chat& c) { return has(c.console("telegram"), "\"live\":true"); }
// A connected box with a running live status.
void start(Chat& c)
{
    c.ask("/live", 10);
    TEST_ASSERT_TRUE(live(c));
    c.server.sent.clear();
}
std::string refusal(const std::string& why)
{
    return http(400,
                "{\"ok\":false,\"error_code\":400,\"description\":\"Bad Request: " + why + "\"}");
}
// The next edit is answered with `reply`.
void onEdit(Chat& c, const std::string& reply)
{
    const size_t before = c.server.edits.size();
    TelegramWire::Job job;
    for (uint32_t i = 0; i < 120; ++i)
    {
        c.nowMs += 1000;
        if (!c.take(job)) continue;
        const bool edit = job.kind == TelegramWire::Job::Kind::Edit;
        if (edit) c.server.scripted = reply;
        c.tg.done(TelegramWire::exchange(c.server, job, c.out, c.body), c.nowMs, c.alerts);
        if (edit) return;
    }
    TEST_ASSERT_TRUE_MESSAGE(c.server.edits.size() > before, "no edit");
}
}  // namespace

TEST(test_telegram_live_posts_silently_and_edits_once_a_minute)
{
    Chat c;
    TEST_ASSERT_FALSE(live(c));
    const std::string first = c.ask("/live", 10);
    for (const char* part : {"Humidity 89%", "Grow test grow, day 5", "No problems.",
                             "Updated 12:00", "\"disable_notification\":true"})
        TEST_ASSERT_TRUE_MESSAGE(has(first, part), first.c_str());
    TEST_ASSERT_EQUAL_UINT32(1, c.server.sent.size());
    TEST_ASSERT_TRUE(live(c));
    c.box(600);
    TEST_ASSERT_TRUE(c.server.edits.size() >= 9 && c.server.edits.size() <= 10);
    TEST_ASSERT_TRUE(has(c.server.edits.back(), kFirst));
    TEST_ASSERT_TRUE(has(c.server.edits.back(), std::to_string(kGroup)));
    TEST_ASSERT_TRUE(has(c.server.edits.back(), "Updated 12:00"));
    TEST_ASSERT_EQUAL_UINT32(1, c.server.sent.size());
    TEST_ASSERT_TRUE(has(c.ask("/help"), "/live off"));
    TEST_ASSERT_TRUE(has(c.server.menu, "\"command\":\"live\""));
}

TEST(test_telegram_live_without_a_grow_or_a_time_of_day)
{
    Chat c;
    c.control.grow = false;
    c.clockS = Explain::kNoClock;
    const std::string first = c.ask("/live", 10);
    TEST_ASSERT_TRUE_MESSAGE(has(first, "No grow."), first.c_str());
    TEST_ASSERT_FALSE(has(first, "Updated"));
}

TEST(test_telegram_live_stops_and_starts_afresh)
{
    Chat c;
    TEST_ASSERT_TRUE(has(c.ask("/live off"), "No live status"));
    TEST_ASSERT_TRUE(has(c.ask("/live soon"), "/live off"));
    start(c);
    c.box(90);
    c.ask("/live", 10);
    c.server.edits.clear();
    c.box(200);
    TEST_ASSERT_TRUE(!c.server.edits.empty());
    for (const std::string& e : c.server.edits) TEST_ASSERT_FALSE(has(e, kFirst));
    TEST_ASSERT_TRUE(has(c.ask("/live off"), "stopped"));
    TEST_ASSERT_FALSE(live(c));
    c.server.edits.clear();
    c.box(200);
    TEST_ASSERT_EQUAL_UINT32(0, c.server.edits.size());
}

TEST(test_telegram_live_never_goes_before_an_alert_or_an_answer)
{
    Chat c;
    start(c);
    c.box(120);
    c.tg.test();  // waits its turn like an alert
    c.heat(true);
    TelegramWire::Job job;
    uint32_t alerts = 0;
    for (uint32_t i = 0; i < 1200 && alerts == 0; ++i)
    {
        c.nowMs += 1000;
        c.in.nowMs = c.nowMs;
        c.alerts.update(c.in, c.settings);
        AlertMessage waiting;
        const bool pending = c.alerts.next(waiting);
        if (!c.step(&job)) continue;
        if (pending) TEST_ASSERT_TRUE(job.kind != TelegramWire::Job::Kind::Edit);
        alerts = c.count("Too hot!");
    }
    TEST_ASSERT_EQUAL_UINT32(1, alerts);
    c.run(5);
    c.server.sent.clear();
    c.server.post(kGroup, message(c, "/settings"));
    const size_t edits = c.server.edits.size();
    for (uint32_t i = 0; i < 40 && c.count("Change one") == 0; ++i) c.run(1);
    TEST_ASSERT_TRUE(c.count("Change one") == 1);
    TEST_ASSERT_TRUE(c.server.edits.size() <= edits + 1);  // none between the parts
}

TEST(test_telegram_live_an_unanswered_edit_holds_nothing_back)
{
    Chat c;
    start(c);
    c.box(90);
    for (const std::string& reply : {std::string("junk\r\n\r\n"), failure(502)})
    {
        onEdit(c, reply);
        const size_t before = c.server.requests.size();
        c.run(1);
        TEST_ASSERT_EQUAL_UINT32(before + 1, c.server.requests.size());  // no back-off
    }
    TEST_ASSERT_TRUE(live(c));
}

TEST(test_telegram_live_carries_on_after_a_restart_and_saves_only_changes)
{
    Chat c;
    start(c);
    c.reboot();
    const uint32_t writes = c.store.writes;
    c.server.edits.clear();
    c.box(300);
    TEST_ASSERT_TRUE(c.server.edits.size() >= 5);
    TEST_ASSERT_TRUE(has(c.server.edits.back(), kFirst));
    TEST_ASSERT_EQUAL_UINT32(0, c.server.sent.size());
    TEST_ASSERT_FALSE(c.tg.dirty());
    TEST_ASSERT_EQUAL_UINT32(writes, c.store.writes);
}

TEST(test_telegram_live_makes_one_edit_when_wifi_returns)
{
    Chat c;
    start(c);
    c.online = false;
    c.box(3600);
    c.server.edits.clear();
    c.online = true;
    c.box(30);
    TEST_ASSERT_EQUAL_UINT32(1, c.server.edits.size());
}

TEST(test_telegram_live_ends_quietly_once_the_message_is_gone)
{
    for (const std::string& reply :
         {refusal("message to edit not found"), refusal("message can't be edited"), failure(403)})
    {
        Chat c;
        start(c);
        onEdit(c, reply);
        TEST_ASSERT_FALSE(live(c));
        TEST_ASSERT_TRUE(c.tg.dirty());
        c.server.edits.clear();
        c.box(300);
        TEST_ASSERT_EQUAL_UINT32(0, c.server.edits.size());
        TEST_ASSERT_EQUAL_UINT32(0, c.server.sent.size());
    }
}

TEST(test_telegram_live_takes_not_modified_as_done)
{
    Chat c;
    start(c);
    onEdit(c, refusal("message is not modified: specified new message content is the same"));
    TEST_ASSERT_TRUE(live(c));
    c.server.edits.clear();
    c.box(70);
    TEST_ASSERT_EQUAL_UINT32(1, c.server.edits.size());
}

TEST(test_telegram_live_waits_as_telegram_asks)
{
    Chat c;
    start(c);
    onEdit(c, failure(429, "\"retry_after\":200"));
    const size_t before = c.server.requests.size();
    c.tg.test();
    c.box(190);
    TEST_ASSERT_EQUAL_UINT32(before, c.server.requests.size());
    c.server.edits.clear();
    c.box(20);
    TEST_ASSERT_EQUAL_UINT32(1, c.count("TEST"));
    TEST_ASSERT_EQUAL_UINT32(1, c.server.edits.size());  // one, not one per minute missed
}

TEST(test_telegram_live_ends_when_its_chat_goes)
{
    {
        Chat c;  // the group gets a new id, learnt from an edit
        start(c);
        onEdit(c, failure(400, "\"migrate_to_chat_id\":-100777"));
        TEST_ASSERT_EQUAL_INT64(-100777, c.tg.chat());
        TEST_ASSERT_FALSE(live(c));
        c.server.edits.clear();
        c.box(200);
        TEST_ASSERT_EQUAL_UINT32(0, c.server.edits.size() + c.server.sent.size());
    }
    {
        Chat c;  // and from the service message
        start(c);
        c.server.post(kGroup, "\"message\":{" + chatJson(kGroup) + ",\"date\":" +
                                  std::to_string(c.unix()) + ",\"migrate_to_chat_id\":-100777}");
        c.box(30);
        TEST_ASSERT_FALSE(live(c));
    }
    {
        Chat c;  // another chat
        start(c);
        c.server.say(555, "/connect " + c.code(), c.unix());
        c.box(30);
        TEST_ASSERT_EQUAL_INT64(555, c.tg.chat());
        TEST_ASSERT_FALSE(live(c));
    }
    {
        Chat c;  // another bot
        start(c);
        c.tg.setToken(("987:" + kSecretPart).c_str());
        TEST_ASSERT_FALSE(live(c));
    }
    {
        Chat c;  // disconnected
        start(c);
        c.tg.off();
        TEST_ASSERT_FALSE(live(c));
    }
    {
        Chat c;  // nobody could stop it
        start(c);
        c.tg.setCommands(false);
        TEST_ASSERT_FALSE(live(c));
        c.server.edits.clear();
        c.box(200);
        TEST_ASSERT_EQUAL_UINT32(0, c.server.edits.size());
    }
}

TEST(test_telegram_live_stays_off_if_commands_go_off_while_it_is_being_posted)
{
    Chat c;
    c.server.post(kGroup, message(c, "/live"));
    TelegramWire::Job job;
    for (uint32_t i = 0; i < 20 && job.kind != TelegramWire::Job::Kind::Send; ++i)
    {
        c.nowMs += 1000;
        if (!c.take(job)) continue;
        if (job.kind == TelegramWire::Job::Kind::Send) c.tg.setCommands(false);
        c.tg.done(TelegramWire::exchange(c.server, job, c.out, c.body), c.nowMs, c.alerts);
    }
    TEST_ASSERT_EQUAL_UINT32(1, c.server.sent.size());
    TEST_ASSERT_FALSE(live(c));
}

TEST(test_telegram_live_survives_a_power_cut_at_every_write)
{
    for (uint32_t cut = 0; cut < 2; ++cut)
        for (uint32_t torn = 0; torn < MemStore::kTorn; ++torn)
        {
            Chat c;
            start(c);
            TEST_ASSERT_TRUE(c.tg.save(c.store));
            c.ask("/live off");
            c.store.writesLeft = cut;
            c.store.torn = static_cast<MemStore::Torn>(torn);
            TEST_ASSERT_FALSE(c.tg.save(c.store));
            c.store.powerOn();
            c.tg.~Telegram();
            new (&c.tg) Telegram();
            TEST_ASSERT_TRUE(c.tg.load(c.store));
            TEST_ASSERT_EQUAL_INT64(kGroup, c.tg.chat());
            // The old value or the new one: still editing that message, or stopped.
            const bool running = live(c);
            c.server.edits.clear();
            c.box(90);
            TEST_ASSERT_TRUE(running != c.server.edits.empty());
            for (const std::string& e : c.server.edits) TEST_ASSERT_TRUE(has(e, kFirst));
        }
}

TEST(test_telegram_live_is_off_in_a_record_from_before_it)
{
    Chat c;
    start(c);
    TEST_ASSERT_TRUE(c.tg.save(c.store));
    SavedRecord record{"tga", "tgb"};
    uint8_t data[SavedRecord::kMaxPayload];
    uint32_t size = 0;
    bool redundant = false;
    TEST_ASSERT_TRUE(record.load(c.store, data, size, redundant) == SavedRecord::Load::Ok);
    TEST_ASSERT_TRUE(record.save(c.store, data, size - 8));
    c.tg.~Telegram();
    new (&c.tg) Telegram();
    TEST_ASSERT_TRUE(c.tg.load(c.store));
    TEST_ASSERT_TRUE(c.tg.commands());
    TEST_ASSERT_EQUAL_INT64(kGroup, c.tg.chat());
    TEST_ASSERT_FALSE(live(c));
}
