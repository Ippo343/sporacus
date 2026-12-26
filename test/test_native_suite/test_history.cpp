#include <unity.h>

#define TEST_SUITE_NAME "test_history"
#include "../support/history-fixture.h"
#include "../support/registry.h"

using namespace HistoryFixture;

namespace
{
constexpr uint32_t kUnix = 1800000000;
constexpr Tier kAll[] = {Tier::Fine, Tier::Medium, Tier::Coarse};

struct Rig
{
    FakeFlash flash{kBytes};
    History history{flash};
    uint32_t stored = 0;  // the boot number as NVS keeps it

    Rig() { boot(); }
    void boot()
    {
        flash.powerOn();
        stored = history.mount(stored);
    }
    void fill(Tier tier, uint32_t from, uint32_t to)
    {
        for (uint32_t n = from; n < to; ++n)
        {
            history.prepare();
            TEST_ASSERT_TRUE(add(history, tier, n));
        }
    }
};

// Data records a sector takes when nothing but its first mark is in it.
uint32_t perSector(Tier tier)
{
    return RingLog::slotsPerSector(spec(tier).slotSize) - spec(tier).markSlots();
}

uint32_t ringSectors(Tier tier) { return spec(tier).area.size / 4096; }

// Everything in `before` but its first `doomed` records is in `after`, at its end. Those are in the
// sector being erased: a half erase may leave any of them.
void checkKept(const std::vector<HistoryEntry>& before, const std::vector<HistoryEntry>& after,
               uint32_t doomed)
{
    const size_t lost = before.size() < doomed ? before.size() : doomed;
    const size_t kept = before.size() - lost;
    TEST_ASSERT_TRUE(after.size() >= kept);
    const size_t extra = after.size() - kept;
    for (size_t i = 0; i < kept; ++i) TEST_ASSERT_TRUE(same(before[lost + i], after[extra + i]));
    size_t from = 0;
    for (size_t i = 0; i < extra; ++i, ++from)
    {
        while (from < lost && !same(before[from], after[i])) ++from;
        TEST_ASSERT_TRUE(from < lost);
    }
}

// Cuts `op` at every byte and erase. After each, everything older must still be there, less at
// most `lost` records, and so must every record `op` saw written. `op` appends the period numbers
// it got written to its second argument.
template <typename Op>
void cutEverywhere(const Rig& base, Tier tier, uint32_t lost, Op op)
{
    FakeFlash::everyCut(
        [&](uint32_t cut, FakeFlash::Torn torn, uint32_t tornBytes)
        {
            FakeFlash flash = base.flash;
            History history(flash);
            const uint32_t boot = history.mount(base.stored);
            const std::vector<HistoryEntry> before = readAll(history, tier);
            flash.torn = torn;
            flash.tornBytes = tornBytes;
            flash.cutAfter(cut);
            std::vector<uint32_t> written;
            op(history, written);
            const FakeFlash::Outcome outcome{flash.dead, flash.cutInErase};
            flash.powerOn();

            History again(flash);
            TEST_ASSERT_TRUE(again.mount(boot) > boot);
            std::vector<HistoryEntry> after = readAll(again, tier);
            std::vector<HistoryEntry> mine;
            while (!after.empty() && after.back().boot == boot)
            {
                mine.insert(mine.begin(), after.back());
                after.pop_back();
            }
            TEST_ASSERT_TRUE(mine.size() >= written.size());
            for (size_t i = 0; i < written.size(); ++i)
                TEST_ASSERT_EQUAL_UINT32(written[i] * spec(tier).periodS, mine[i].uptimeS);
            // The clock may have dated this boot's records, never the older ones.
            checkKept(before, after, lost);
            again.prepare();
            TEST_ASSERT_TRUE(add(again, tier, 7));
            const std::vector<HistoryEntry> now = readAll(again, tier);
            TEST_ASSERT_EQUAL_UINT32(again.boot(), now.back().boot);
            TEST_ASSERT_EQUAL_UINT32(7 * spec(tier).periodS, now.back().uptimeS);
            return outcome;
        });
}

void addSeen(History& history, Tier tier, uint32_t n, std::vector<uint32_t>& written)
{
    if (add(history, tier, n)) written.push_back(n);
}
}  // namespace

TEST(test_records_come_back_as_written)
{
    Rig rig;
    for (const Tier tier : kAll)
    {
        Sample in = sample(-123, 1000);
        in.above = true;
        in.fansS = static_cast<uint16_t>(spec(tier).periodS);
        in.misterS = 1;
        if (spec(tier).extremes)
        {
            in.temperatureMin = -400;
            in.temperatureMax = 1250;
            in.humidityMin = 0;
        }
        TEST_ASSERT_TRUE(rig.history.append(tier, spec(tier).periodS, in));
        Sample none;
        none.misterS = 4;
        TEST_ASSERT_TRUE(rig.history.append(tier, 2 * spec(tier).periodS, none));
        const std::vector<HistoryEntry> out = readAll(rig.history, tier);
        TEST_ASSERT_EQUAL_UINT32(2, out.size());
        const Sample& s = out[0].sample;
        TEST_ASSERT_TRUE(s.valid && s.above && !s.below);
        TEST_ASSERT_EQUAL_INT16(in.temperature, s.temperature);
        TEST_ASSERT_EQUAL_INT16(in.temperatureMin, s.temperatureMin);
        TEST_ASSERT_EQUAL_INT16(in.temperatureMax, s.temperatureMax);
        TEST_ASSERT_EQUAL_UINT16(in.humidity, s.humidity);
        TEST_ASSERT_EQUAL_UINT16(in.humidityMin, s.humidityMin);
        TEST_ASSERT_EQUAL_UINT16(in.humidityMax, s.humidityMax);
        TEST_ASSERT_EQUAL_UINT16(in.fansS, s.fansS);
        TEST_ASSERT_EQUAL_UINT16(1, s.misterS);
        TEST_ASSERT_EQUAL_UINT32(spec(tier).periodS, out[0].uptimeS);
        TEST_ASSERT_EQUAL_UINT32(0, out[0].unixS);
        TEST_ASSERT_FALSE(out[1].sample.valid);
        TEST_ASSERT_EQUAL_UINT16(4, out[1].sample.misterS);
        TEST_ASSERT_FALSE(out[1].gap);
    }
}

TEST(test_each_tier_wraps_and_holds_at_least_its_time)
{
    for (const Tier tier : kAll)
    {
        Rig rig;
        const uint32_t total = 3 * ringSectors(tier) * perSector(tier) + 17;
        rig.fill(tier, 0, total);
        const std::vector<HistoryEntry> all = readAll(rig.history, tier);
        TEST_ASSERT_TRUE(all.size() * spec(tier).periodS >= spec(tier).capacityS());
        TEST_ASSERT_EQUAL_UINT32((total - 1) * spec(tier).periodS, all.back().uptimeS);
        for (size_t i = 1; i < all.size(); ++i)
        {
            TEST_ASSERT_EQUAL_UINT32(all[i - 1].uptimeS + spec(tier).periodS, all[i].uptimeS);
            TEST_ASSERT_FALSE(all[i].gap);
        }
        TEST_ASSERT_EQUAL_UINT32(0, rig.flash.overwrites);
    }
}

TEST(test_every_cut_of_every_transition_keeps_everything_older)
{
    for (const Tier tier : kAll)
    {
        const uint32_t n = perSector(tier);
        // Mid-sector; a new sector; once wrapped, a new sector and the erase of the oldest.
        for (const uint32_t count : {3U, n, ringSectors(tier) * n})
        {
            Rig base;
            base.fill(tier, 0, count);
            cutEverywhere(base, tier, count > n ? n : 0,
                          [&](History& history, std::vector<uint32_t>& written)
                          {
                              history.prepare();
                              history.prepare();
                              history.prepare();
                              // After a restart: a mark and a record.
                              addSeen(history, tier, 2, written);
                              history.prepare();
                              addSeen(history, tier, 3, written);
                          });
        }
    }
}

TEST(test_every_cut_of_setting_the_clock)
{
    for (const Tier tier : kAll)
    {
        Rig base;
        base.fill(tier, 0, 3);
        cutEverywhere(base, tier, 0,
                      [&](History& history, std::vector<uint32_t>& written)
                      {
                          addSeen(history, tier, 1, written);
                          history.clockKnown(kUnix, 100);
                          addSeen(history, tier, 2, written);
                      });
    }
}

TEST(test_repeated_cuts_keep_order_and_never_repeat_a_boot)
{
    Rig rig;
    rig.fill(Tier::Fine, 0, ringSectors(Tier::Fine) * perSector(Tier::Fine) - 20);
    uint32_t last = rig.stored;
    for (uint32_t round = 0; round < 300; ++round)
    {
        rig.boot();
        TEST_ASSERT_TRUE(rig.stored > last);
        last = rig.stored;
        rig.flash.torn = static_cast<FakeFlash::Torn>(round % 3);
        rig.flash.cutAfter(round % 53);
        for (uint32_t n = 0; n < 5 && !rig.flash.dead; ++n)
        {
            rig.history.prepare();
            add(rig.history, Tier::Fine, n);
        }
    }
    rig.boot();
    rig.fill(Tier::Fine, 0, 2);
    const std::vector<HistoryEntry> all = readAll(rig.history, Tier::Fine);
    TEST_ASSERT_TRUE(all.size() > 1000);
    for (size_t i = 1; i < all.size(); ++i)
        TEST_ASSERT_TRUE(all[i - 1].boot < all[i].boot || all[i - 1].uptimeS < all[i].uptimeS);
}

TEST(test_boot_number_without_nvs_or_without_history)
{
    Rig rig;
    rig.stored = 40;
    rig.boot();
    TEST_ASSERT_EQUAL_UINT32(41, rig.stored);  // empty partition

    rig.fill(Tier::Medium, 0, 3);
    rig.stored = 0;  // NVS lost
    rig.boot();
    TEST_ASSERT_EQUAL_UINT32(42, rig.stored);

    // NVS wins when the newest sector is gone.
    rig.fill(Tier::Medium, 0, perSector(Tier::Medium));
    rig.flash.bytes[spec(Tier::Medium).area.offset + 4096] ^= 1;
    rig.boot();
    TEST_ASSERT_EQUAL_UINT32(43, rig.stored);
}

TEST(test_boot_number_from_an_older_sector_when_the_newest_has_no_mark)
{
    Rig rig;
    rig.stored = 8;
    rig.boot();
    rig.fill(Tier::Fine, 0, perSector(Tier::Fine));
    rig.flash.cutAfter(16);  // a header and nothing else
    rig.history.prepare();
    add(rig.history, Tier::Fine, perSector(Tier::Fine));
    rig.stored = 0;
    rig.boot();
    TEST_ASSERT_EQUAL_UINT32(10, rig.stored);
}

TEST(test_boot_number_is_found_past_a_bad_header)
{
    Rig rig;
    rig.stored = 8;
    rig.boot();
    const uint32_t n = perSector(Tier::Fine);
    rig.fill(Tier::Fine, 0, 2 * n);
    rig.flash.cutAfter(16);  // the third sector gets its header and nothing else
    rig.history.prepare();
    add(rig.history, Tier::Fine, 2 * n);
    rig.flash.bytes[4096] ^= 1;
    rig.stored = 0;
    rig.boot();
    TEST_ASSERT_EQUAL_UINT32(10, rig.stored);
}

TEST(test_a_bad_sector_in_one_tier_does_not_stop_the_others)
{
    Rig rig;
    rig.flash.badSector = spec(Tier::Fine).area.offset;
    rig.flash.bytes[spec(Tier::Fine).area.offset] = 0;  // so that it needs the erase
    for (uint32_t n = 0; n < 3; ++n)
    {
        rig.history.prepare();
        TEST_ASSERT_FALSE(add(rig.history, Tier::Fine, n));
        TEST_ASSERT_TRUE(add(rig.history, Tier::Medium, n));
        TEST_ASSERT_TRUE(add(rig.history, Tier::Coarse, n));
    }
}

TEST(test_a_stuck_tier_does_not_keep_another_from_recovering)
{
    for (const Tier stuck : kAll)
        for (const Tier flaky : kAll)
        {
            if (stuck == flaky) continue;
            Rig rig;
            // Not blank, so both need an erase.
            for (const Tier tier : {stuck, flaky}) rig.flash.bytes[spec(tier).area.offset] = 0;
            rig.flash.badSector = spec(stuck).area.offset;
            rig.flash.flakySector = spec(flaky).area.offset;
            for (uint32_t n = 0; n < 2 * kTiers; ++n)
            {
                const uint32_t erases = rig.flash.erases;
                rig.history.prepare();
                TEST_ASSERT_TRUE(rig.flash.erases <= erases + 1);
                add(rig.history, flaky, n);
            }
            TEST_ASSERT_TRUE(add(rig.history, flaky, 2 * kTiers));
            TEST_ASSERT_FALSE(add(rig.history, stuck, 0));
        }
}

TEST(test_a_clock_set_late_dates_the_boot_and_only_that_boot)
{
    Rig rig;
    rig.fill(Tier::Fine, 0, 4);
    rig.boot();  // the first boot never learnt the time
    rig.fill(Tier::Fine, 0, 4);
    TEST_ASSERT_TRUE(rig.history.clockKnown(kUnix + 1000, 1000));
    rig.fill(Tier::Fine, 4, 6);
    for (uint32_t pass = 0; pass < 2; ++pass)
    {
        const std::vector<HistoryEntry> all = readAll(rig.history, Tier::Fine);
        TEST_ASSERT_EQUAL_UINT32(10, all.size());
        for (size_t i = 0; i < 4; ++i) TEST_ASSERT_EQUAL_UINT32(0, all[i].unixS);
        for (size_t i = 4; i < all.size(); ++i)
            TEST_ASSERT_EQUAL_UINT32(kUnix + all[i].uptimeS, all[i].unixS);
        TEST_ASSERT_TRUE(all[4].gap);
        rig.boot();  // the same again, from flash alone
    }
}

TEST(test_a_corrected_clock_wins_even_backwards_across_sectors)
{
    Rig rig;
    const uint32_t n = perSector(Tier::Fine);
    rig.history.clockKnown(kUnix, 1);
    rig.fill(Tier::Fine, 0, 2 * n);
    rig.history.clockKnown(kUnix - 5000, 1);
    rig.fill(Tier::Fine, 2 * n, 2 * n + 3);
    rig.boot();
    rig.fill(Tier::Fine, 0, n);
    const std::vector<HistoryEntry> all = readAll(rig.history, Tier::Fine);
    for (size_t i = 0; i < 2 * n + 3; ++i)
        TEST_ASSERT_EQUAL_UINT32(kUnix - 5001 + all[i].uptimeS, all[i].unixS);
    TEST_ASSERT_EQUAL_UINT32(0, all.back().unixS);
}

TEST(test_each_tier_is_dated_on_its_own_after_the_first_records_are_overwritten)
{
    Rig rig;
    rig.fill(Tier::Coarse, 0, 2);
    rig.history.clockKnown(kUnix, 1);
    rig.fill(Tier::Fine, 0, 2 * ringSectors(Tier::Fine) * perSector(Tier::Fine));
    rig.boot();
    for (const Tier tier : {Tier::Fine, Tier::Coarse})
        for (const HistoryEntry& e : readAll(rig.history, tier))
            TEST_ASSERT_EQUAL_UINT32(kUnix - 1 + e.uptimeS, e.unixS);
}

TEST(test_the_clock_is_saved_even_with_no_record_after_it)
{
    Rig rig;
    rig.fill(Tier::Coarse, 0, 2);
    rig.history.clockKnown(kUnix, 1);
    rig.boot();
    TEST_ASSERT_EQUAL_UINT32(kUnix - 1, readAll(rig.history, Tier::Coarse)[0].unixS);
}

TEST(test_an_impossible_time_is_never_stored)
{
    Rig rig;
    rig.fill(Tier::Fine, 0, 1);
    TEST_ASSERT_FALSE(rig.history.clockKnown(12345, 1));
    TEST_ASSERT_FALSE(rig.history.clockKnown(History::kMinUnix - 1, 1));
    TEST_ASSERT_EQUAL_UINT32(0, readAll(rig.history, Tier::Fine)[0].unixS);
}

TEST(test_clock_jitter_writes_nothing)
{
    Rig rig;
    rig.history.clockKnown(kUnix, 10);
    const uint32_t programmed = rig.flash.programmed;
    TEST_ASSERT_TRUE(rig.history.clockKnown(kUnix + History::kClockToleranceS, 10));
    TEST_ASSERT_EQUAL_UINT32(programmed, rig.flash.programmed);
}

TEST(test_uptime_past_49_days)
{
    Rig rig;
    const uint32_t n = 60 * 86400 / 5;
    rig.fill(Tier::Fine, n, n + 2);
    TEST_ASSERT_EQUAL_UINT32(60 * 86400 + 5, readAll(rig.history, Tier::Fine)[1].uptimeS);
}

TEST(test_a_missed_period_starts_a_new_run)
{
    Rig rig;
    rig.fill(Tier::Fine, 0, 2);
    rig.fill(Tier::Fine, 5, 7);
    const std::vector<HistoryEntry> all = readAll(rig.history, Tier::Fine);
    TEST_ASSERT_EQUAL_UINT32(25, all[2].uptimeS);
    TEST_ASSERT_TRUE(all[2].gap);
    TEST_ASSERT_FALSE(all[3].gap);
}

TEST(test_a_corrupt_record_is_skipped_alone)
{
    Rig rig;
    rig.fill(Tier::Fine, 0, 5);
    // Header 16, mark 16, then 8 bytes a record.
    rig.flash.bytes[16 + 16 + 2 * 8 + 3] ^= 4;
    const std::vector<HistoryEntry> all = readAll(rig.history, Tier::Fine);
    TEST_ASSERT_EQUAL_UINT32(4, all.size());
    TEST_ASSERT_EQUAL_UINT32(15, all[2].uptimeS);
    TEST_ASSERT_TRUE(all[2].gap);
}

TEST(test_records_of_a_corrupt_mark_are_never_given_to_another)
{
    Rig rig;
    rig.fill(Tier::Fine, 0, 3);
    rig.boot();
    rig.fill(Tier::Fine, 0, 3);
    rig.boot();
    rig.fill(Tier::Fine, 0, 3);
    rig.flash.bytes[16 + 16 + 3 * 8 + 4] ^= 1;  // the second boot's mark
    const std::vector<HistoryEntry> all = readAll(rig.history, Tier::Fine);
    TEST_ASSERT_EQUAL_UINT32(6, all.size());
    TEST_ASSERT_EQUAL_UINT32(1, all[2].boot);
    TEST_ASSERT_EQUAL_UINT32(3, all[3].boot);
}

TEST(test_corrupt_headers_and_whole_sectors_are_skipped)
{
    Rig rig;
    const uint32_t n = perSector(Tier::Fine);
    rig.fill(Tier::Fine, 0, 5 * n);
    rig.flash.bytes[1 * 4096 + 1] ^= 0x10;
    uint32_t x = 3;
    for (uint32_t i = 3 * 4096; i < 4 * 4096; ++i)
        rig.flash.bytes[i] = static_cast<uint8_t>((x = x * 69069 + 1) >> 24);
    rig.boot();
    const std::vector<HistoryEntry> all = readAll(rig.history, Tier::Fine);
    TEST_ASSERT_EQUAL_UINT32(3 * n, all.size());
    TEST_ASSERT_TRUE(all[n].gap);
    TEST_ASSERT_EQUAL_UINT32(2 * n * 5, all[n].uptimeS);
}

TEST(test_a_foreign_partition_reads_empty_and_is_taken_over)
{
    Rig rig;
    uint32_t x = 11;
    for (uint8_t& b : rig.flash.bytes) b = static_cast<uint8_t>((x = x * 69069 + 1) >> 24);
    rig.boot();
    for (const Tier tier : kAll) TEST_ASSERT_TRUE(readAll(rig.history, tier).empty());
    rig.fill(Tier::Coarse, 0, 3);
    TEST_ASSERT_EQUAL_UINT32(3, readAll(rig.history, Tier::Coarse).size());
}

TEST(test_reading_while_the_log_is_overwritten)
{
    Rig rig;
    const uint32_t ring = ringSectors(Tier::Fine) * perSector(Tier::Fine);
    rig.fill(Tier::Fine, 0, ring);
    HistoryReader reader(rig.history, Tier::Fine);
    HistoryEntry e;
    uint32_t written = ring;
    uint32_t last = 0;
    uint32_t got = 0;
    // The writer gains on the reader, then stops.
    for (uint32_t step = 0;; ++step)
    {
        if (written < 3 * ring)
        {
            rig.fill(Tier::Fine, written, written + 2);
            written += 2;
        }
        const HistoryReader::Step result = reader.next(e);
        if (result == HistoryReader::Step::End && written >= 3 * ring) break;
        if (result != HistoryReader::Step::Entry) continue;
        if (got != 0)
        {
            TEST_ASSERT_TRUE(e.uptimeS > last);
            TEST_ASSERT_EQUAL(e.uptimeS != last + 5, e.gap);
        }
        TEST_ASSERT_EQUAL_INT16(static_cast<int16_t>(e.uptimeS / 5 % 500), e.sample.temperature);
        last = e.uptimeS;
        ++got;
        TEST_ASSERT_TRUE(step < 10 * ring);
    }
    TEST_ASSERT_EQUAL_UINT32((written - 1) * 5, last);
    rig.fill(Tier::Fine, written, written + 1);  // a caught-up reader picks up what follows
    while (reader.next(e) == HistoryReader::Step::More) {}
    TEST_ASSERT_EQUAL_UINT32(written * 5, e.uptimeS);
}

TEST(test_reading_resumes_from_a_position)
{
    Rig rig;
    rig.fill(Tier::Fine, 0, 2 * perSector(Tier::Fine));
    HistoryReader reader(rig.history, Tier::Fine);
    HistoryEntry e;
    for (uint32_t got = 0; got < 700;)
        if (reader.next(e) == HistoryReader::Step::Entry) ++got;
    const std::vector<HistoryEntry> rest = readAll(rig.history, Tier::Fine, reader.position());
    TEST_ASSERT_EQUAL_UINT32(2 * perSector(Tier::Fine) - 700, rest.size());
    TEST_ASSERT_EQUAL_UINT32(700 * 5, rest[0].uptimeS);
    TEST_ASSERT_FALSE(rest[0].gap);
}

TEST(test_a_resumed_reader_still_marks_the_gap_of_a_restart)
{
    Rig rig;
    rig.fill(Tier::Fine, 0, 3);
    HistoryReader reader(rig.history, Tier::Fine);
    HistoryEntry e;
    while (reader.next(e) != HistoryReader::Step::End) {}
    const HistoryReader::Position position = reader.position();
    rig.boot();
    rig.fill(Tier::Fine, 0, 1);
    const std::vector<HistoryEntry> rest = readAll(rig.history, Tier::Fine, position);
    TEST_ASSERT_EQUAL_UINT32(1, rest.size());
    TEST_ASSERT_TRUE(rest[0].gap);
}

TEST(test_a_name_torn_by_a_power_cut_hides_nothing_written_after_it)
{
    FakeFlash flash{kBytes};
    History history{flash};
    history.mount(0);
    Event e;
    e.kind = EventKind::Setting;
    e.source = SettingSource::Telegram;
    std::strcpy(e.who, "abcdefghijklmnopqrst");
    TEST_ASSERT_TRUE(history.append(e));
    size_t end = flash.bytes.size();
    while (flash.bytes[end - 1] == 0xFF) --end;
    end = (end + kEventSlot - 1) / kEventSlot * kEventSlot;
    std::fill(flash.bytes.begin() + (end - 3 * kEventSlot), flash.bytes.begin() + end, 0xFF);

    History next{flash};
    next.mount(1);
    for (uint32_t i = 0; i < 5; ++i)
    {
        Event boot;
        boot.uptimeS = i;
        TEST_ASSERT_TRUE(next.append(boot));
    }
    EventReader reader(next);
    EventEntry entry;
    uint32_t read = 0;
    for (;;)
    {
        const LogWalker::Step step = reader.next(entry);
        if (step == LogWalker::Step::End) break;
        if (step != LogWalker::Step::Entry) continue;
        if (read++ == 0) TEST_ASSERT_EQUAL_STRING("", entry.event.who);
    }
    TEST_ASSERT_EQUAL_UINT32(6, read);
}
