#include <unity.h>

#include <string>

#define TEST_SUITE_NAME "test_history_console"
#include "../support/history-fixture.h"
#include "../support/registry.h"
#include "console.h"
#include "dht11-decoder.h"

namespace
{
struct Port : HistoryPort
{
    FakeFlash flash{HistoryFixture::kBytes};
    History history{flash};
    HistoryWorker worker{history};
    bool busy = false;
    int32_t held = 0;

    Port() { history.mount(0); }
    History* acquire() override
    {
        if (busy) return nullptr;
        ++held;
        return &history;
    }
    void release() override { --held; }
    bool clear() override
    {
        worker.startClear();
        return true;
    }
    bool fill(uint32_t log, uint32_t count, uint32_t uptimeS) override
    {
        worker.fill(log, count, uptimeS);
        return true;
    }
    bool working() override { return worker.working(); }
    uint32_t dropped() override { return 0; }
    uint32_t errors() override { return 0; }
};

struct Rig
{
    Port port;
    FakeSensor real{Dht11Decoder::kTrustedRange};
    Control control{real, Dht11Decoder::kTrustedRange};
    char reply[Console::kReplySize] = {};

    std::string run(const std::string& line)
    {
        const Console::DeviceInfo info{"test", "power-on", 0, "none", &port};
        Console::handle(line.c_str(), 1000, control, info, reply, sizeof(reply));
        return reply;
    }
    void work()
    {
        for (uint32_t i = 0; i < 500; ++i) port.worker.window();
    }
    // Entries in all the pages of a log.
    uint32_t count(const std::string& log)
    {
        std::string from;
        uint32_t entries = 0;
        for (uint32_t page = 0; page < 1000; ++page)
        {
            const std::string out = run("history read " + log + from);
            TEST_ASSERT_TRUE_MESSAGE(out.find("\"ok\":true") != std::string::npos, out.c_str());
            for (size_t at = out.find(",["); at != std::string::npos; at = out.find(",[", at + 1))
                ++entries;
            if (out.find("\"entries\":[[") != std::string::npos) ++entries;
            if (out.find("\"end\":true") != std::string::npos) return entries;
            const size_t next = out.find("\"next\":\"") + 8;
            from = " " + out.substr(next, out.find('"', next) - next);
        }
        TEST_FAIL_MESSAGE("no end");
        return 0;
    }
};

bool has(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }
}  // namespace

TEST(test_history_is_filled_read_page_by_page_and_cleared)
{
    Rig rig;
    for (const char* log : {"fine", "medium", "coarse", "events"})
    {
        TEST_ASSERT_TRUE(has(rig.run(std::string("history fill ") + log + " 700"), "\"ok\":true"));
        rig.work();
        TEST_ASSERT_EQUAL_UINT32(700, rig.count(log));
    }
    TEST_ASSERT_TRUE(has(rig.run("history"), "\"working\":false"));
    TEST_ASSERT_TRUE(has(rig.run("history clear"), "\"ok\":false"));
    TEST_ASSERT_EQUAL_UINT32(700, rig.count("fine"));
    TEST_ASSERT_TRUE(has(rig.run("history clear yes"), "\"ok\":true"));
    rig.work();
    for (const char* log : {"fine", "medium", "coarse", "events"})
        TEST_ASSERT_EQUAL_UINT32(0, rig.count(log));
    TEST_ASSERT_EQUAL_INT32(0, rig.port.held);
}

TEST(test_history_replies_hold_the_longest_entries)
{
    Rig rig;
    Sample s = HistoryFixture::sample(-400, 1000);
    s.fansS = s.misterS = 600;
    Event e;
    e.kind = EventKind::Setting;
    s.temperatureMin = s.temperatureMax = -400;
    e.code = 14;  // cooling_hysteresis, the longest name
    e.fake = true;
    e.before = e.after = -32000;
    TEST_ASSERT_EQUAL_STRING("cooling_hysteresis", kSettings[e.code].name);
    rig.port.history.clockKnown(4000000000U, 1);
    for (uint32_t i = 0; i < 40; ++i)
    {
        rig.port.history.append(Tier::Coarse, 2000000400U + i * 600, s);
        e.uptimeS = 2000000000U + i;
        rig.port.history.append(e);
    }
    // Every alignment of the entries against the end of the reply.
    for (std::string id = "#1 "; id.size() < 12; id.insert(1, "1"))
        for (const char* log : {"coarse", "events"})
        {
            const std::string out = rig.run(id + "history read " + log);
            TEST_ASSERT_TRUE_MESSAGE(has(out, "\"ok\":true"), out.c_str());
        }
    TEST_ASSERT_EQUAL_UINT32(40, rig.count("coarse"));
    TEST_ASSERT_EQUAL_UINT32(41, rig.count("events"));
}

TEST(test_history_commands_that_are_refused)
{
    Rig rig;
    for (const char* line : {"history read", "history read diary", "history read fine 1:2",
                             "history fill fine 0", "history fill fine 10001", "history wipe"})
        TEST_ASSERT_TRUE_MESSAGE(has(rig.run(line), "\"ok\":false"), line);
    rig.port.busy = true;
    TEST_ASSERT_TRUE(has(rig.run("history read fine"), "busy"));
}
