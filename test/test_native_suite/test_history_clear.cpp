#include <unity.h>

#define TEST_SUITE_NAME "test_history_clear"
#include "../support/history-fixture.h"
#include "../support/registry.h"

using namespace HistoryFixture;

namespace
{
constexpr Tier kAll[] = {Tier::Fine, Tier::Medium, Tier::Coarse};

void fill(History& history, uint32_t from, uint32_t count)
{
    for (uint32_t n = from; n < from + count; ++n)
    {
        for (const Tier tier : kAll) add(history, tier, n);
        history.append(event(n));
    }
}

void clearAll(History& history)
{
    history.startClear();
    for (uint32_t i = 0; i < 100 && !history.clearStep(); ++i) history.prepare();
}

std::vector<size_t> sizes(const History& history)
{
    std::vector<size_t> out;
    for (const Tier tier : kAll) out.push_back(readAll(history, tier).size());
    out.push_back(readEvents(history).size());
    return out;
}

void expectEach(const History& history, size_t count)
{
    for (const size_t size : sizes(history)) TEST_ASSERT_EQUAL_UINT32(count, size);
}
}  // namespace

TEST(test_clearing_forgets_everything_and_recording_goes_on)
{
    FakeFlash flash(kBytes);
    History history(flash);
    history.mount(0);
    fill(history, 0, 20);
    HistoryReader reader(history, Tier::Fine);
    HistoryEntry entry;
    TEST_ASSERT_TRUE(reader.next(entry) == HistoryReader::Step::Entry);

    const uint32_t erases = flash.erases;
    clearAll(history);
    TEST_ASSERT_FALSE(history.clearing());
    TEST_ASSERT_TRUE(flash.erases - erases <= kLogs);
    expectEach(history, 0);
    TEST_ASSERT_TRUE(reader.next(entry) != HistoryReader::Step::Entry);

    // Again is nothing: not one byte written.
    const uint32_t programmed = flash.programmed;
    clearAll(history);
    TEST_ASSERT_EQUAL_UINT32(programmed, flash.programmed);

    fill(history, 100, 3);
    expectEach(history, 3);
    History again(flash);
    again.mount(1);
    expectEach(again, 3);
}

TEST(test_cleared_records_do_not_come_back_after_wrap_around)
{
    FakeFlash flash(kBytes);
    History history(flash);
    history.mount(0);
    // All the way round the fine tier and into it again.
    const uint32_t round = 48 * RingLog::slotsPerSector(8);
    for (uint32_t n = 0; n < round; ++n) add(history, Tier::Fine, n);
    clearAll(history);
    for (const uint32_t after : {600U, round / 2, round + 600})
    {
        History again(flash);
        again.mount(1);
        for (uint32_t n = 0; n < after; ++n) add(again, Tier::Fine, round + n);
        const std::vector<HistoryEntry> all = readAll(again, Tier::Fine);
        TEST_ASSERT_TRUE(all.size() <= after + 3 * round);
        TEST_ASSERT_TRUE(all.front().uptimeS >= round * spec(Tier::Fine).periodS);
    }
}

TEST(test_clearing_survives_a_power_cut_at_any_byte)
{
    FakeFlash base(kBytes);
    {
        History history(base);
        history.mount(0);
        fill(history, 0, 700);  // more than a sector each
    }
    History whole(base);
    whole.mount(1);
    const std::vector<size_t> before = sizes(whole);

    FakeFlash::everyCut(
        [&](uint32_t cut, FakeFlash::Torn torn, uint32_t tornBytes)
        {
            FakeFlash flash = base;
            flash.torn = torn;
            flash.tornBytes = tornBytes;
            History history(flash);
            history.mount(1);
            flash.cutAfter(cut);
            clearAll(history);
            const FakeFlash::Outcome outcome{flash.dead, flash.cutInErase};

            flash.powerOn();
            History again(flash);
            again.mount(2);
            const std::vector<size_t> after = sizes(again);
            for (size_t i = 0; i < kLogs; ++i)
                TEST_ASSERT_TRUE(after[i] == 0 || after[i] == before[i]);

            clearAll(again);
            expectEach(again, 0);
            fill(again, 5, 2);
            History last(flash);
            last.mount(3);
            expectEach(last, 2);
            return outcome;
        });
}

TEST(test_clearing_waits_for_a_sector_that_will_not_erase)
{
    FakeFlash flash(kBytes);
    History history(flash);
    history.mount(0);
    fill(history, 0, 5);
    flash.badSector = FlashLayout::kFine.offset + Flash::kSectorSize;
    flash.bytes[flash.badSector] = 0;  // not blank, so it needs the erase
    clearAll(history);
    TEST_ASSERT_TRUE(history.clearing());
    TEST_ASSERT_EQUAL_UINT32(5, readAll(history, Tier::Fine).size());
    TEST_ASSERT_EQUAL_UINT32(0, readAll(history, Tier::Medium).size());
    flash.badSector = UINT32_MAX;
    for (uint32_t i = 0; i < 10 && !history.clearStep(); ++i) history.prepare();
    expectEach(history, 0);
}
