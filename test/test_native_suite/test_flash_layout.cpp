#include <unity.h>

#define TEST_SUITE_NAME "test_flash_layout"
#include "../support/partition-table.h"
#include "../support/registry.h"
#include "flash-layout.h"

using PartitionTable::Partition;

namespace
{
constexpr uint32_t kFlashSize = 0x400000;
// The ROM bootloader and the partition table own everything below this.
constexpr uint32_t kFirstPartitionOffset = 0x9000;

std::vector<Partition> table() { return PartitionTable::read("partitions/sporacus_4mb.csv"); }

Partition find(const char* name)
{
    for (const Partition& p : table())
        if (p.name == name) return p;
    TEST_FAIL_MESSAGE(name);
    return {};
}
}  // namespace

TEST(test_layout_has_exactly_the_expected_partitions)
{
    const std::vector<Partition> t = table();
    TEST_ASSERT_EQUAL_UINT32(3, t.size());
    TEST_ASSERT_EQUAL_STRING("nvs", t[0].name.c_str());
    TEST_ASSERT_EQUAL_STRING("app", t[1].name.c_str());
    TEST_ASSERT_EQUAL_STRING("history", t[2].name.c_str());
    TEST_ASSERT_EQUAL_STRING("data", t[0].type.c_str());
    TEST_ASSERT_EQUAL_STRING("nvs", t[0].subtype.c_str());
    TEST_ASSERT_EQUAL_STRING("app", t[1].type.c_str());
    TEST_ASSERT_EQUAL_STRING("factory", t[1].subtype.c_str());
    TEST_ASSERT_EQUAL_STRING("data", t[2].type.c_str());
}

// No gaps and no overlaps, from the end of the table to the end of the chip.
TEST(test_partitions_fill_the_flash_exactly)
{
    uint32_t next = kFirstPartitionOffset;
    for (const Partition& p : table())
    {
        TEST_ASSERT_EQUAL_HEX32_MESSAGE(next, p.offset, p.name.c_str());
        TEST_ASSERT_EQUAL_HEX32_MESSAGE(0, p.size % 0x1000, p.name.c_str());
        TEST_ASSERT_TRUE_MESSAGE(p.size > 0, p.name.c_str());
        next = p.end();
    }
    TEST_ASSERT_EQUAL_HEX32(kFlashSize, next);
}

// The sizes agreed in PLAN.md; with the test above they fix every offset.
TEST(test_partitions_have_the_planned_sizes)
{
    TEST_ASSERT_EQUAL_HEX32(0x27000, find("nvs").size);
    TEST_ASSERT_EQUAL_HEX32(0x1F0000, find("app").size);
    TEST_ASSERT_EQUAL_HEX32(0x1E0000, find("history").size);
}

TEST(test_app_starts_on_a_64k_boundary)
{
    TEST_ASSERT_EQUAL_HEX32(0, find("app").offset % 0x10000);
}

TEST(test_history_matches_what_the_firmware_looks_for)
{
    const Partition history = find(FlashLayout::kHistoryName);
    TEST_ASSERT_EQUAL_UINT32(FlashLayout::kHistorySubtype, std::stoul(history.subtype, nullptr, 0));
    TEST_ASSERT_EQUAL_HEX32(FlashLayout::kHistorySize, history.size);
}

TEST(test_app_is_uploaded_to_the_app_partition)
{
    const std::string ini = PartitionTable::readFile("platformio.ini");
    const std::string key = "board_upload.offset_address = ";
    const size_t at = ini.find(key);
    TEST_ASSERT_TRUE(at != std::string::npos);
    TEST_ASSERT_EQUAL_HEX32(find("app").offset,
                            std::stoul(ini.substr(at + key.size()), nullptr, 0));
}

// The upload images are only known to the firmware build, where this script checks them.
TEST(test_firmware_build_runs_the_flash_layout_guard)
{
    const std::string ini = PartitionTable::readFile("platformio.ini");
    TEST_ASSERT_TRUE(ini.find("\n    post:build-scripts/flash_layout_guard.py") !=
                     std::string::npos);
}
