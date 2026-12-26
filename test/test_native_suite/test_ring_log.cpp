#include <unity.h>

#define TEST_SUITE_NAME "test_ring_log"
#include <vector>

#include "../support/fake-flash.h"
#include "../support/registry.h"
#include "ring-log.h"

namespace
{
constexpr FlashLayout::Area kArea{4096, 4 * 4096};
constexpr uint32_t kSlot = 16;
constexpr uint32_t kPerSector = RingLog::slotsPerSector(kSlot);

// Slot `n` holds n, so order is visible.
bool put(RingLog& log, uint32_t n)
{
    uint8_t slot[kSlot];
    std::memset(slot, 0, sizeof(slot));
    put32(slot, n);
    slot[15] = static_cast<uint8_t>(crc16(slot, 4));
    return log.append(slot, 1);
}

std::vector<uint32_t> values(const RingLog& log)
{
    std::vector<uint32_t> out;
    for (uint32_t seq = 1; seq <= log.newestSeq(); ++seq)
    {
        if (!log.holds(seq)) continue;
        const uint32_t end = seq == log.newestSeq() ? log.head() : log.slots();
        for (uint32_t i = 0; i < end; ++i)
        {
            uint8_t slot[kSlot];
            log.readSlots(log.sectorOf(seq), i, slot, 1);
            if (slot[15] == static_cast<uint8_t>(crc16(slot, 4)) && slot[14] == 0)
                out.push_back(get32(slot));
        }
    }
    return out;
}

struct Rig
{
    FakeFlash flash{6 * 4096};
    RingLog log{flash, kArea, 7, kSlot};
    Rig() { log.mount(); }
    void fill(uint32_t from, uint32_t to)
    {
        for (uint32_t n = from; n < to; ++n)
        {
            log.prepare();
            TEST_ASSERT_TRUE(put(log, n));
        }
    }
};

void checkRun(const std::vector<uint32_t>& got, uint32_t last)
{
    TEST_ASSERT_FALSE(got.empty());
    for (size_t i = 1; i < got.size(); ++i) TEST_ASSERT_EQUAL_UINT32(got[i - 1] + 1, got[i]);
    TEST_ASSERT_EQUAL_UINT32(last, got.back());
}
}  // namespace

TEST(test_empty_partition_mounts_empty_and_stays_in_its_area)
{
    Rig rig;
    TEST_ASSERT_EQUAL_UINT32(0, rig.log.newestSeq());
    rig.fill(0, 10 * kPerSector);
    for (uint32_t i = 0; i < 4096; ++i)
    {
        TEST_ASSERT_EQUAL_UINT8(0xFF, rig.flash.bytes[i]);
        TEST_ASSERT_EQUAL_UINT8(0xFF, rig.flash.bytes[5 * 4096 + i]);
    }
    TEST_ASSERT_EQUAL_UINT32(0, rig.flash.overwrites);
}

TEST(test_wraps_around_and_keeps_the_order_across_restarts)
{
    Rig rig;
    uint32_t n = 0;
    for (uint32_t boot = 0; boot < 9; ++boot)
    {
        rig.log.mount();
        rig.fill(n, n + kPerSector * 3 / 2);
        n += kPerSector * 3 / 2;
        const std::vector<uint32_t> got = values(rig.log);
        checkRun(got, n - 1);
        if (boot > 1) TEST_ASSERT_TRUE(got.size() >= 2 * kPerSector);
    }
}

TEST(test_every_cut_of_a_write_keeps_everything_older)
{
    // Mid-sector, the last slot, the first slot of a new sector, and each again after wrapping.
    const uint32_t points[] = {
        5, kPerSector - 1, kPerSector, 4 * kPerSector - 1, 4 * kPerSector, 7 * kPerSector};
    for (const uint32_t point : points)
    {
        Rig base;
        base.fill(0, point);
        FakeFlash::everyCut(
            [&](uint32_t cut, FakeFlash::Torn torn, uint32_t tornBytes)
            {
                FakeFlash flash = base.flash;
                flash.torn = torn;
                flash.tornBytes = tornBytes;
                RingLog log(flash, kArea, 7, kSlot);
                log.mount();
                const std::vector<uint32_t> before = values(log);
                flash.cutAfter(cut);
                log.prepare();
                put(log, point);
                const FakeFlash::Outcome outcome{flash.dead, flash.cutInErase};
                flash.powerOn();

                RingLog after(flash, kArea, 7, kSlot);
                after.mount();
                std::vector<uint32_t> got = values(after);
                if (!got.empty() && got.back() == point) got.pop_back();
                checkRun(got, point - 1);
                // At most the oldest sector is gone.
                TEST_ASSERT_TRUE(got.size() + kPerSector >= before.size());
                after.prepare();
                TEST_ASSERT_TRUE(put(after, point + 1));
                TEST_ASSERT_EQUAL_UINT32(point + 1, values(after).back());
                return outcome;
            });
    }
}

TEST(test_repeated_cuts_during_recovery)
{
    Rig rig;
    rig.fill(0, 5 * kPerSector - 3);
    uint32_t n = 5 * kPerSector - 3;
    for (uint32_t round = 0; round < 400; ++round)
    {
        rig.flash.powerOn();
        rig.flash.torn = static_cast<FakeFlash::Torn>(round % 3);
        rig.flash.cutAfter(round % 41);
        rig.log.mount();
        for (uint32_t i = 0; i < 4 && !rig.flash.dead; ++i)
        {
            rig.log.prepare();
            if (put(rig.log, n)) ++n;
        }
    }
    rig.flash.powerOn();
    rig.log.mount();
    rig.fill(n, n + 3);
    const std::vector<uint32_t> got = values(rig.log);
    TEST_ASSERT_TRUE(got.size() > kPerSector);
    TEST_ASSERT_EQUAL_UINT32(n + 2, got.back());
    // A write cut in its last byte may have got through, and is then there twice.
    for (size_t i = 1; i < got.size(); ++i) TEST_ASSERT_TRUE(got[i - 1] <= got[i]);
}

TEST(test_bad_headers_and_foreign_or_newer_data_count_as_empty)
{
    FakeFlash flash(6 * 4096);
    uint32_t x = 7;
    for (uint8_t& b : flash.bytes) b = static_cast<uint8_t>((x = x * 69069 + 1) >> 24);
    RingLog log(flash, kArea, 7, kSlot);
    log.mount();
    TEST_ASSERT_EQUAL_UINT32(0, log.newestSeq());
    log.prepare();
    TEST_ASSERT_TRUE(put(log, 1));
    checkRun(values(log), 1);

    // A newer version with a sound checksum, and another tier's sector.
    uint8_t* header = flash.bytes.data() + kArea.offset;
    header[2] = RingLog::kVersion + 1;
    const uint16_t crc = crc16(header, 14);
    header[14] = static_cast<uint8_t>(crc);
    header[15] = static_cast<uint8_t>(crc >> 8);
    log.mount();
    TEST_ASSERT_EQUAL_UINT32(0, log.newestSeq());

    Rig rig;
    rig.fill(0, 3);
    RingLog other(rig.flash, kArea, 8, kSlot);
    other.mount();
    TEST_ASSERT_EQUAL_UINT32(0, other.newestSeq());
}

TEST(test_a_corrupt_newest_header_loses_only_that_sector)
{
    Rig rig;
    rig.fill(0, kPerSector + 10);
    rig.flash.bytes[kArea.offset + 4096 + 5] ^= 1;
    rig.log.mount();
    checkRun(values(rig.log), kPerSector - 1);
    rig.fill(kPerSector, kPerSector + 2);
    checkRun(values(rig.log), kPerSector + 1);
}

TEST(test_a_sector_that_will_not_erase_holds_the_log_and_loses_nothing)
{
    Rig rig;
    rig.fill(0, 4 * kPerSector);
    // The fifth sector goes into the first; the one after it then won't erase.
    rig.flash.badSector = kArea.offset + 4096;
    rig.fill(4 * kPerSector, 5 * kPerSector);
    const std::vector<uint32_t> before = values(rig.log);
    rig.flash.badErases = 0;
    for (uint32_t i = 0; i < 20; ++i)
    {
        TEST_ASSERT_TRUE(rig.log.prepare());
        TEST_ASSERT_FALSE(put(rig.log, 9999));
    }
    // Only prepare() tries to erase, not every write.
    TEST_ASSERT_EQUAL_UINT32(20, rig.flash.badErases);
    TEST_ASSERT_TRUE(values(rig.log) == before);

    rig.flash.badSector = UINT32_MAX;
    rig.fill(5 * kPerSector, 5 * kPerSector + 1);
    const std::vector<uint32_t> after = values(rig.log);
    checkRun(after, 5 * kPerSector);
    TEST_ASSERT_EQUAL_UINT32(before.size() - kPerSector + 1, after.size());
}
