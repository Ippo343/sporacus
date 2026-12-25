#include <unity.h>

#include <string>
#include <vector>

#define TEST_SUITE_NAME "test_line_reader"
#include "../support/registry.h"
#include "line-reader.h"

namespace
{
using Result = LineReader::Result;

// Every result but None, a line as its text.
std::vector<std::string> feed(LineReader& reader, const std::string& bytes, uint32_t nowMs = 0)
{
    std::vector<std::string> seen;
    for (const char c : bytes)
    {
        const Result result = reader.feed(c, nowMs);
        if (result == Result::Line) seen.push_back(reader.line());
        if (result == Result::Overlong) seen.push_back("<overlong>");
        if (result == Result::Binary) seen.push_back("<binary>");
    }
    return seen;
}
}  // namespace

TEST(test_cr_lf_and_crlf_all_end_one_line)
{
    LineReader reader;
    const auto seen = feed(reader, "a\nb\rc\r\n\n\r\nd\n");
    TEST_ASSERT_EQUAL_UINT32(4, seen.size());
    TEST_ASSERT_EQUAL_STRING("a", seen[0].c_str());
    TEST_ASSERT_EQUAL_STRING("b", seen[1].c_str());
    TEST_ASSERT_EQUAL_STRING("c", seen[2].c_str());
    TEST_ASSERT_EQUAL_STRING("d", seen[3].c_str());
}

TEST(test_half_a_line_waits_for_the_rest)
{
    LineReader reader;
    TEST_ASSERT_TRUE(feed(reader, "stat").empty());
    const auto seen = feed(reader, "us\n", 29999);
    TEST_ASSERT_EQUAL_STRING("status", seen.at(0).c_str());
}

TEST(test_an_abandoned_half_line_is_forgotten)
{
    LineReader reader;
    feed(reader, "reb");
    const auto seen = feed(reader, "help\n", LineReader::kStaleMs);
    TEST_ASSERT_EQUAL_STRING("help", seen.at(0).c_str());
}

TEST(test_overlong_lines_are_dropped_whole_and_the_next_one_is_fine)
{
    LineReader reader;
    const std::string longest(LineReader::kCapacity - 1, 'x');
    TEST_ASSERT_EQUAL_STRING(longest.c_str(), feed(reader, longest + "\n").at(0).c_str());
    const auto seen = feed(reader, std::string(100000, 'x') + "\nhelp\n");
    TEST_ASSERT_EQUAL_UINT32(2, seen.size());
    TEST_ASSERT_EQUAL_STRING("<overlong>", seen[0].c_str());
    TEST_ASSERT_EQUAL_STRING("help", seen[1].c_str());
}

TEST(test_binary_junk_is_dropped_whole)
{
    LineReader reader;
    const auto seen = feed(reader, std::string("he\0lp\n\xff\x01\nhelp\n", 14));
    TEST_ASSERT_EQUAL_UINT32(3, seen.size());
    TEST_ASSERT_EQUAL_STRING("<binary>", seen[0].c_str());
    TEST_ASSERT_EQUAL_STRING("<binary>", seen[1].c_str());
    TEST_ASSERT_EQUAL_STRING("help", seen[2].c_str());
}
