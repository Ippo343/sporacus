#include <unity.h>

#include <algorithm>
#include <cstring>
#include <new>
#include <string>
#include <vector>

#define TEST_SUITE_NAME "test_telegram"
#include "../support/registry.h"
#include "console.h"
#include "mem-store.h"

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
    std::vector<std::string> sent;  // the bodies of the sendMessage calls that were confirmed
    std::string pending;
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
        else if (request.find("/sendMessage ") != std::string::npos)
        {
            sent.push_back(request.substr(request.find("\r\n\r\n") + 4));
            pending = http(200, "{\"ok\":true,\"result\":{\"message_id\":5}}");
        }
        else
        {
            const int64_t offset = std::stoll(request.substr(request.find("\"offset\":") + 9));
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
    uint32_t nowMs = 1000;
    uint32_t random = 123456;
    char out[TelegramWire::kRequestSize];
    char body[TelegramWire::kBodySize];

    Rig()
    {
        in.sensor = SensorPhase::Ok;
        in.temperatureTenths = 270;
        in.humidityTenths = 900;
        in.grow = true;
    }
    uint32_t unix() const { return clock ? kNoon + nowMs / 1000 : 0; }
    AlertText::Facts facts() const { return {alerts, settings, -1}; }

    // One loop: at most one job, answered at once. Returns it.
    bool step(TelegramWire::Job* seen = nullptr)
    {
        TelegramWire::Job job;
        if (!tg.next(nowMs, online, unix(), facts(), job)) return false;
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
    void connect()
    {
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
    TEST_ASSERT_TRUE(rig.tg.next(rig.nowMs, true, rig.unix(), rig.facts(), job));
    TEST_ASSERT_FALSE(rig.tg.next(rig.nowMs, true, rig.unix(), rig.facts(), job));  // one at a time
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
    TEST_ASSERT_TRUE(has(rig.server.requests[0], "\"text\":\"a \\\"b\\\" \\\\ \\u000a\""));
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
