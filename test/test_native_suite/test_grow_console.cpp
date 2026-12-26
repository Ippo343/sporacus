#include <unity.h>

#include <string>

#define TEST_SUITE_NAME "test_grow_console"
#include "../support/grow-rig.h"
#include "../support/registry.h"
#include "console.h"

using namespace GrowRig;

namespace
{
bool has(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }
}  // namespace

TEST(test_grow_console_keeps_the_diary_and_reads_reports)
{
    Rig rig;
    Board& b = *rig.board;
    b.clockKnown(kUnix);
    char reply[Console::kReplySize];
    const auto run = [&](const char* line)
    {
        Console::DeviceInfo info{"test", "none", 1, "none"};
        info.grows = &b.lifecycle;
        info.now = b.now();
        Console::handle(line, b.uptimeS * 1000, b.control, info, reply, sizeof(reply));
        b.idle(4);
        return std::string(reply);
    };
    TEST_ASSERT_TRUE(has(run("grow start \"test grow\""), "\"ok\":true"));
    TEST_ASSERT_TRUE(has(run("note add \"first \\\"pins\\\"\""), "\"ok\":true"));
    TEST_ASSERT_TRUE(has(run("picking add 120"), "\"ok\":true"));
    TEST_ASSERT_TRUE(has(run("#7 picking set 2 130 - 2"), "\"ok\":true"));
    TEST_ASSERT_TRUE(has(run("picking add 0"), "grams must be"));
    TEST_ASSERT_TRUE(has(run("note set 1 -"), "\"ok\":true"));
    TEST_ASSERT_TRUE(has(run("diary"), "[1,\"note\","));
    TEST_ASSERT_TRUE(has(run("diary 1"), "[2,\"picking\","));
    TEST_ASSERT_TRUE(has(run("flushes"), "\"flushes\":[[2,130,0]],\"total_g\":130"));
    TEST_ASSERT_TRUE(has(run("grow stop"), "has a diary"));
    TEST_ASSERT_TRUE(has(run("diary delete 1"), "\"ok\":true"));
    TEST_ASSERT_TRUE(has(run("grow finish \"the end\""), "\"ok\":true"));
    TEST_ASSERT_TRUE(b.run());
    TEST_ASSERT_TRUE(has(run("report"), "[1,\"test grow\","));
    TEST_ASSERT_TRUE(has(run("report read 1"), "\\\"grow\\\",\\\"test grow\\\"\\r\\n"));
    TEST_ASSERT_TRUE(has(run("report read 1 0 3"), "\"ok\":true"));
    TEST_ASSERT_TRUE(has(run("report delete 1"), "report delete <n> yes"));
    TEST_ASSERT_TRUE(has(run("report delete 1 yes"), "\"ok\":true"));
    TEST_ASSERT_TRUE(has(run("report"), "\"count\":0"));
}
