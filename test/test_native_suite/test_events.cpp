#include <unity.h>

#define TEST_SUITE_NAME "test_events"
#include "../support/history-fixture.h"
#include "../support/registry.h"

using namespace HistoryFixture;

namespace
{
constexpr uint32_t kUnix = History::kMinUnix + 100000;
constexpr uint32_t kPerSector = RingLog::slotsPerSector(kEventSlot);

struct Rig
{
    FakeFlash flash{kBytes};
    History history{flash};
    Rig() { history.mount(0); }
};

void checkEvent(const Event& expected, const Event& got)
{
    TEST_ASSERT_TRUE(same({0, 0, expected}, {0, 0, got}));
}
}  // namespace

TEST(test_events_come_back_as_written)
{
    Rig rig;
    for (uint32_t n = 0; n < 6; ++n)
    {
        Event e = event(n);
        e.fake = n == 4;
        TEST_ASSERT_TRUE(rig.history.append(e));
    }
    const std::vector<EventEntry> all = readEvents(rig.history);
    TEST_ASSERT_EQUAL_UINT32(6, all.size());
    for (uint32_t n = 0; n < 6; ++n)
    {
        Event e = event(n);
        e.fake = n == 4;
        checkEvent(e, all[n].event);
        TEST_ASSERT_EQUAL_UINT32(1, all[n].boot);
        TEST_ASSERT_EQUAL_UINT32(0, all[n].unixS);
    }
}

TEST(test_events_far_apart_keep_their_times)
{
    Rig rig;
    for (const uint32_t uptimeS : {5U, 5U + kEventMaxDelta, 6U + kEventMaxDelta, 4000000U})
    {
        Event e = event(1);
        e.uptimeS = uptimeS;
        TEST_ASSERT_TRUE(rig.history.append(e));
    }
    const std::vector<EventEntry> all = readEvents(rig.history);
    TEST_ASSERT_EQUAL_UINT32(4, all.size());
    TEST_ASSERT_EQUAL_UINT32(6 + kEventMaxDelta, all[2].event.uptimeS);
    TEST_ASSERT_EQUAL_UINT32(4000000, all[3].event.uptimeS);
}

TEST(test_events_are_dated_later_and_undated_boots_stay_so)
{
    Rig rig;
    rig.history.append(event(1));
    History second(rig.flash);
    second.mount(1);
    second.append(event(2));
    TEST_ASSERT_TRUE(second.clockKnown(kUnix, 100));
    second.append(event(4));

    const std::vector<EventEntry> all = readEvents(second);
    TEST_ASSERT_EQUAL_UINT32(4, all.size());
    TEST_ASSERT_EQUAL_UINT32(0, all[0].unixS);
    TEST_ASSERT_EQUAL_UINT32(kUnix - 100 + 20, all[1].unixS);
    TEST_ASSERT_TRUE(all[2].event.kind == EventKind::ClockSet);
    TEST_ASSERT_EQUAL_UINT32(kUnix, all[2].unixS);

    History third(rig.flash);
    third.mount(2);
    TEST_ASSERT_EQUAL_UINT32(kUnix - 100 + 20, readEvents(third)[1].unixS);
}

TEST(test_events_survive_a_power_cut_at_any_byte)
{
    // Up to the middle of the second sector.
    constexpr uint32_t kEvents = kPerSector + 20;
    Rig base;
    for (uint32_t n = 0; n < kPerSector - 40; ++n) base.history.append(event(n));
    const std::vector<EventEntry> before = readEvents(base.history);

    FakeFlash::everyCut(
        [&](uint32_t cut, FakeFlash::Torn torn, uint32_t tornBytes)
        {
            FakeFlash flash = base.flash;
            flash.torn = torn;
            flash.tornBytes = tornBytes;
            History history(flash);
            history.mount(1);
            flash.cutAfter(cut);
            std::vector<uint32_t> written;
            for (uint32_t n = kPerSector - 40; n < kEvents && !flash.dead; ++n)
                if (history.append(event(n))) written.push_back(n);
            const FakeFlash::Outcome outcome{flash.dead, flash.cutInErase};

            flash.powerOn();
            History again(flash);
            again.mount(2);
            const std::vector<EventEntry> all = readEvents(again);
            // A cut in the last byte can leave the record whole.
            TEST_ASSERT_TRUE(all.size() >= before.size() + written.size());
            TEST_ASSERT_TRUE(all.size() <= before.size() + written.size() + 1);
            for (size_t i = 0; i < before.size(); ++i) TEST_ASSERT_TRUE(same(before[i], all[i]));
            for (size_t i = 0; i < written.size(); ++i)
                checkEvent(event(written[i]), all[before.size() + i].event);
            TEST_ASSERT_TRUE(again.append(event(3)));
            TEST_ASSERT_EQUAL_UINT32(all.size() + 1, readEvents(again).size());
            return outcome;
        });
}

TEST(test_events_wrap_around_and_a_reader_follows_the_writer)
{
    Rig rig;
    EventReader reader(rig.history);
    EventEntry entry;
    constexpr uint32_t kTotal = 2 * kEventCapacity;
    uint32_t expected = 0;
    uint32_t read = 0;
    for (uint32_t n = 0; n < kTotal; ++n)
    {
        TEST_ASSERT_TRUE(rig.history.append(event(n)));
        // Keeps up for a while, then falls behind by more than the whole log.
        if (n >= kTotal / 4) continue;
        EventReader::Step step;
        while ((step = reader.next(entry)) == EventReader::Step::More) {}
        if (step != EventReader::Step::Entry) continue;
        checkEvent(event(expected++), entry.event);
    }
    EventReader::Step step;
    uint32_t last = 0;
    while ((step = reader.next(entry)) != EventReader::Step::End)
    {
        if (step != EventReader::Step::Entry) continue;
        TEST_ASSERT_TRUE(entry.event.uptimeS > last);
        last = entry.event.uptimeS;
        ++read;
    }
    TEST_ASSERT_EQUAL_UINT32(10 * (kTotal - 1), last);
    TEST_ASSERT_TRUE(read > kEventCapacity / 2);
}

TEST(test_events_resume_from_a_position)
{
    Rig rig;
    for (uint32_t n = 0; n < 2 * kPerSector; ++n) rig.history.append(event(n));
    const std::vector<EventEntry> all = readEvents(rig.history);
    EventReader reader(rig.history);
    EventEntry entry;
    for (uint32_t read = 0; read < kPerSector;)
        if (reader.next(entry) == EventReader::Step::Entry) ++read;
    const std::vector<EventEntry> rest = readEvents(rig.history, reader.position());
    TEST_ASSERT_EQUAL_UINT32(all.size() - kPerSector, rest.size());
    TEST_ASSERT_TRUE(same(all[kPerSector], rest[0]));
}
