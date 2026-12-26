#include <unity.h>

#include <cstring>

#define TEST_SUITE_NAME "test_persistence"
#include "../support/history-fixture.h"
#include "../support/registry.h"
#include "event-recorder.h"
#include "keeper.h"
#include "mem-store.h"
#include "outage.h"
#include "persistence.h"

using namespace HistoryFixture;

namespace
{
constexpr TrustedRange kRange = {200, 900};
constexpr uint32_t kUnix = History::kMinUnix + 100000;

// A board on `store`: what it restored is in `control`.
struct Board
{
    FakeSensor real{kRange};
    Control control{real, kRange};
    Persistence persistence;

    explicit Board(MemStore& store) : persistence(store)
    {
        real.set(215, 800);
        persistence.restore(control);
    }
    void step(uint32_t uptimeS, uint32_t unixS = 0, uint32_t past = 0)
    {
        control.update(uptimeS * 1000);
        persistence.update(control, {uptimeS, unixS, 2, past});
    }
    bool save() { return persistence.save(control); }
};

void startGrow(Board& board, const char* name)
{
    board.control.growInfo = GrowInfo();
    std::strcpy(board.control.growInfo.name, name);
    board.control.grow = true;
    board.step(10, kUnix);
}
}  // namespace

TEST(test_persistence_a_new_board_writes_nothing_until_something_changes)
{
    MemStore store;
    Board board(store);
    board.step(1);
    TEST_ASSERT_TRUE(board.save());
    TEST_ASSERT_EQUAL_UINT32(0, store.writes);
    TEST_ASSERT_FALSE(board.control.grow);
    TEST_ASSERT_EQUAL_UINT8(0, board.control.faults);
}

TEST(test_persistence_settings_and_the_grow_come_back)
{
    MemStore store;
    {
        Board board(store);
        board.control.settings.target = 870;
        board.control.settings.misterRest = 45;
        startGrow(board, "test grow");
        TEST_ASSERT_TRUE(board.save());
    }
    Board board(store);
    TEST_ASSERT_EQUAL_INT32(870, board.control.settings.target);
    TEST_ASSERT_EQUAL_INT32(45, board.control.settings.misterRest);
    TEST_ASSERT_TRUE(board.control.grow);
    TEST_ASSERT_EQUAL_STRING("test grow", board.control.growInfo.name);
    TEST_ASSERT_EQUAL_UINT32(1, board.control.growInfo.id);
    TEST_ASSERT_EQUAL_UINT32(kUnix, board.control.growInfo.startUnix);
    TEST_ASSERT_EQUAL_UINT32(2, board.control.growInfo.startBoot);
    const uint32_t writes = store.writes;
    board.step(1);
    TEST_ASSERT_TRUE(board.save());
    TEST_ASSERT_EQUAL_UINT32(writes, store.writes);
}

// Every write of a change, cut in every way: the old value or the new, never anything else.
TEST(test_persistence_a_cut_during_any_write_gives_the_old_value_or_the_new)
{
    MemStore before;
    {
        Board board(before);
        board.control.settings.target = 860;
        startGrow(board, "first");
        TEST_ASSERT_TRUE(board.save());
    }
    for (uint32_t cut = 0; cut < 4; ++cut)
    {
        for (uint32_t torn = 0; torn < MemStore::kTorn; ++torn)
        {
            MemStore store = before;
            {
                Board board(store);
                board.step(1);
                board.control.settings.target = 880;
                board.control.grow = false;
                board.step(2);
                board.control.grow = true;
                board.control.growInfo = GrowInfo();
                std::strcpy(board.control.growInfo.name, "second");
                board.step(3);
                store.torn = static_cast<MemStore::Torn>(torn);
                store.writesLeft = cut;
                TEST_ASSERT_FALSE(board.save() && board.save());
            }
            store.powerOn();
            // And a second cut, during the repair.
            for (uint32_t again = 0; again < 3; ++again)
            {
                Board board(store);
                TEST_ASSERT_EQUAL_UINT8(0, board.control.faults);
                const int32_t target = board.control.settings.target;
                TEST_ASSERT_TRUE(target == 860 || target == 880);
                TEST_ASSERT_TRUE(board.control.grow);
                const bool second = std::strcmp(board.control.growInfo.name, "second") == 0;
                TEST_ASSERT_TRUE(second || std::strcmp(board.control.growInfo.name, "first") == 0);
                TEST_ASSERT_EQUAL_UINT32(second ? 2 : 1, board.control.growInfo.id);
                board.step(1);
                store.writesLeft = again;
                board.save();
                store.powerOn();
            }
        }
    }
}

// Only the first copy of a new value was written, and then the old one is wanted again.
TEST(test_persistence_a_value_taken_back_after_a_failed_save_is_saved)
{
    MemStore store;
    Board board(store);
    board.control.settings.target = 900;
    board.control.settings.misterRest = 45;
    TEST_ASSERT_TRUE(board.save());
    board.control.settings.target = 850;
    store.writesLeft = 1;
    store.torn = MemStore::Torn::Old;
    TEST_ASSERT_FALSE(board.save());
    store.powerOn();
    board.control.settings.target = 900;
    TEST_ASSERT_TRUE(board.save());
    TEST_ASSERT_EQUAL_INT32(900, Board(store).control.settings.target);
}

TEST(test_persistence_one_damaged_copy_loses_nothing)
{
    MemStore before;
    {
        Board board(before);
        board.control.settings.dryPulse = 30;
        startGrow(board, "g");
        TEST_ASSERT_TRUE(board.save());
    }
    for (const char* key : {"seta", "setb", "stata", "statb"})
    {
        for (uint32_t byte = 0; byte < before.blobs[key].size(); ++byte)
        {
            MemStore store = before;
            store.blobs[key][byte] ^= 0x10;
            Board board(store);
            TEST_ASSERT_TRUE(board.control.grow);
            TEST_ASSERT_EQUAL_INT32(30, board.control.settings.dryPulse);
            TEST_ASSERT_EQUAL_UINT8(0, board.control.faults);
        }
    }
}

TEST(test_persistence_both_copies_lost_is_a_fault_and_never_no_grow)
{
    MemStore store;
    {
        Board board(store);
        board.control.settings.target = 870;
        startGrow(board, "g");
        TEST_ASSERT_TRUE(board.save());
    }
    for (const char* key : {"seta", "setb", "stata", "statb"}) store.blobs[key][9] ^= 1;
    {
        Board board(store);
        TEST_ASSERT_EQUAL_UINT8(Condition::kDamaged, board.control.faults);
        TEST_ASSERT_TRUE(board.control.grow);
        TEST_ASSERT_EQUAL_INT32(900, board.control.settings.target);
        board.step(1, kUnix);
        TEST_ASSERT_FALSE(board.control.growInfo.dayExact);
        TEST_ASSERT_TRUE(board.save());
    }
    // Still said after the next restart.
    Board board(store);
    TEST_ASSERT_EQUAL_UINT8(Condition::kDamaged, board.control.faults);
    TEST_ASSERT_TRUE(board.control.grow);
}

TEST(test_persistence_lost_settings_are_still_said_after_a_cut_while_rewriting)
{
    MemStore before;
    {
        Board board(before);
        board.control.settings.target = 870;
        startGrow(board, "g");
        TEST_ASSERT_TRUE(board.save());
    }
    before.blobs["seta"][9] ^= 1;
    before.blobs["setb"][9] ^= 1;
    for (uint32_t cut = 0; cut < 4; ++cut)
    {
        MemStore store = before;
        {
            Board board(store);
            board.step(1);
            store.writesLeft = cut;
            TEST_ASSERT_FALSE(board.save());
        }
        store.powerOn();
        Board board(store);
        TEST_ASSERT_EQUAL_UINT8(Condition::kSettingsDamaged, board.control.faults);
        TEST_ASSERT_TRUE(board.control.grow);
    }
}

TEST(test_persistence_unknown_and_missing_settings_keep_the_others)
{
    MemStore store;
    SavedRecord record("seta", "setb");
    // Only the target, a setting this firmware has never heard of, and nonsense for the rest.
    const uint8_t data[] = {0, 0x66, 3, 0, 0, 200, 1, 0, 0, 0, 6, 0xFF, 0xFF, 0, 0};
    TEST_ASSERT_TRUE(record.save(store, data, sizeof(data)));
    Board board(store);
    TEST_ASSERT_EQUAL_INT32(870, board.control.settings.target);
    TEST_ASSERT_EQUAL_INT32(900, board.control.settings.settle);
    TEST_ASSERT_EQUAL_INT32(20, board.control.settings.dryPulse);
    TEST_ASSERT_EQUAL_UINT8(0, board.control.faults);
}

TEST(test_persistence_a_longer_record_from_newer_firmware_is_read_and_left_alone)
{
    MemStore store;
    SavedRecord record("stata", "statb");
    uint8_t data[SavedRecord::kMaxPayload] = {1};  // a grow, and bytes unknown here
    data[200] = 7;
    TEST_ASSERT_TRUE(record.save(store, data, sizeof(data)));
    const uint32_t writes = store.writes;
    Board board(store);
    TEST_ASSERT_TRUE(board.control.grow);
    TEST_ASSERT_EQUAL_UINT8(0, board.control.faults);
    TEST_ASSERT_TRUE(board.save());
    TEST_ASSERT_EQUAL_UINT32(writes, store.writes);
}

// A boot ends every fault in the history, so one that still holds is raised again.
TEST(test_persistence_a_restored_suspicion_is_raised_in_the_history_again)
{
    MemStore store;
    SavedRecord record("stata", "statb");
    const uint8_t data[] = {3};  // a grow, and the tank suspected
    TEST_ASSERT_TRUE(record.save(store, data, sizeof(data)));
    Board board(store);
    EventRecorder events;
    board.step(1);
    uint32_t raised = 0;
    events.update(1000, board.control,
                  [&](const Event& e)
                  {
                      raised += e.kind == EventKind::FaultRaised &&
                                e.code == static_cast<uint8_t>(Fault::TankEmpty);
                  });
    TEST_ASSERT_EQUAL_UINT32(1, raised);
}

TEST(test_persistence_a_suspected_tank_survives_and_a_fake_one_does_not)
{
    for (const bool fake : {false, true})
    {
        MemStore store;
        {
            Board board(store);
            board.control.settings.tankPulses = 2;
            startGrow(board, "g");
            if (fake) board.control.sensor.injectReading(10000, 100000000, 215, 700);
            board.real.set(215, 700);
            for (uint32_t s = 11; s < 2000; ++s)
            {
                if (!fake) board.real.set(215, 700);
                board.real.update(s * 1000);
                board.step(s);
            }
            TEST_ASSERT_TRUE(board.control.decision().tankSuspected);
            TEST_ASSERT_TRUE(board.save());
        }
        Board board(store);
        TEST_ASSERT_TRUE(board.control.tankSuspected() == !fake);
    }
}

TEST(test_persistence_the_reserved_values_come_back)
{
    MemStore store;
    {
        Board board(store);
        startGrow(board, "g");
        board.persistence.reserved = {1234, 2};
        board.persistence.reserved.learnedUsableS = 30000;
        TEST_ASSERT_TRUE(board.save());
    }
    Board board(store);
    TEST_ASSERT_EQUAL_UINT32(1234, board.persistence.reserved.learnedMistS);
    TEST_ASSERT_EQUAL_UINT32(30000, board.persistence.reserved.learnedUsableS);
    TEST_ASSERT_EQUAL_UINT8(2, board.persistence.reserved.finishStage);
}

TEST(test_persistence_the_day_of_a_grow_with_and_without_a_clock)
{
    MemStore store;
    {
        Board board(store);
        startGrow(board, "g");
        board.step(20, kUnix + 10);
        TEST_ASSERT_EQUAL_UINT32(1, board.control.growInfo.day);
        TEST_ASSERT_TRUE(board.control.growInfo.dayExact);
        TEST_ASSERT_TRUE(board.save());
    }
    Board board(store);
    board.step(3600, 0, kUnix + 22 * 86400);
    TEST_ASSERT_EQUAL_UINT32(23, board.control.growInfo.day);
    TEST_ASSERT_FALSE(board.control.growInfo.dayExact);
}

TEST(test_persistence_a_start_without_a_clock_is_dated_when_it_comes)
{
    MemStore store;
    {
        Board board(store);
        board.control.grow = true;
        board.step(100);
        board.step(200, kUnix);
        TEST_ASSERT_EQUAL_UINT32(kUnix - 100, board.control.growInfo.startUnix);
        TEST_ASSERT_TRUE(board.control.growInfo.dayExact);
    }
    MemStore later;
    {
        Board board(later);
        board.control.grow = true;
        board.step(100);
        TEST_ASSERT_TRUE(board.save());
    }
    Board board(later);
    board.step(3 * 86400);
    TEST_ASSERT_EQUAL_UINT32(4, board.control.growInfo.day);
    board.step(3 * 86400 + 5, kUnix);
    TEST_ASSERT_EQUAL_UINT32(4, board.control.growInfo.day);
    TEST_ASSERT_FALSE(board.control.growInfo.dayExact);
}

TEST(test_persistence_restoring_logs_no_change_and_outage_and_faults_once)
{
    MemStore store;
    {
        Board board(store);
        board.control.settings.target = 870;
        startGrow(board, "g");
        TEST_ASSERT_TRUE(board.save());
    }
    Board board(store);
    EventRecorder events;
    uint32_t count = 0;
    board.step(1);
    events.update(1000, board.control, [&](const Event&) { ++count; });
    TEST_ASSERT_EQUAL_UINT32(0, count);
    board.control.faults |= Condition::kCrashLoop;
    board.control.outage = {OutageState::Known, 100000};
    Event last[2];
    events.update(2000, board.control, [&](const Event& e) { last[count++ % 2] = e; });
    events.update(3000, board.control, [&](const Event& e) { last[count++ % 2] = e; });
    TEST_ASSERT_EQUAL_UINT32(2, count);
    TEST_ASSERT_TRUE(last[0].kind == EventKind::Outage && last[0].code == kOutageMinutes);
    TEST_ASSERT_EQUAL_UINT16(1667, last[0].value);
    TEST_ASSERT_TRUE(last[1].kind == EventKind::FaultRaised);
}

TEST(test_crash_log_three_in_an_hour_is_a_loop_until_one_ages_out)
{
    CrashLog::Note note{};
    CrashLog log;
    log.boot(note, false, false);
    for (uint32_t i = 0; i < 3; ++i)
    {
        note = log.note();
        log = CrashLog();
        log.boot(note, true, true);
        TEST_ASSERT_TRUE(log.looping() == (i == 2));
        log.update(100);
    }
    // A commanded restart keeps them.
    note = log.note();
    log.boot(note, true, false);
    TEST_ASSERT_TRUE(log.looping());
    log.update(CrashLog::kWindowS - 301);
    TEST_ASSERT_TRUE(log.looping());
    log.update(CrashLog::kWindowS - 300);
    TEST_ASSERT_FALSE(log.looping());
    TEST_ASSERT_EQUAL_UINT32(2, log.recent());
    // Power lost, or a torn note: nothing is remembered.
    note = log.note();
    log.boot(note, false, true);
    TEST_ASSERT_EQUAL_UINT32(1, log.recent());
    note.ageS[1] ^= 1;
    log.boot(note, true, false);
    TEST_ASSERT_EQUAL_UINT32(0, log.recent());
}

namespace
{
// One boot writing fine records for `seconds`, with the clock from `clockAt` (0: never).
void runBoot(FakeFlash& flash, uint32_t& stored, uint32_t seconds, uint32_t startUnix,
             uint32_t clockAt)
{
    History history(flash);
    stored = history.mount(stored);
    for (uint32_t s = 0; s + 5 <= seconds; s += 5)
    {
        if (clockAt != 0 && s == clockAt) history.clockKnown(startUnix + s, s);
        TEST_ASSERT_TRUE(history.append(Tier::Fine, s, sample(200, 900)));
        history.prepare();
    }
}

Outage outageAt(FakeFlash& flash, uint32_t stored, uint32_t unixS, uint32_t uptimeS,
                bool powerLost = true)
{
    History history(flash);
    history.mount(stored);
    const PastTime past = pastTime(history);
    FakeSensor sensor{kRange};
    Control control{sensor, kRange};
    OutageWatch watch;
    watch.begin(powerLost, control);
    watch.update(control, &past, unixS, uptimeS);
    return control.outage;
}
}  // namespace

TEST(test_outage_is_the_gap_after_the_last_dated_record)
{
    FakeFlash flash{kBytes};
    uint32_t boot = 0;
    TEST_ASSERT_TRUE(outageAt(flash, boot, kUnix, 5).state == OutageState::None);
    runBoot(flash, boot, 600, kUnix, 100);
    TEST_ASSERT_TRUE(outageAt(flash, boot, 0, 5).state == OutageState::Unknown);
    const Outage outage = outageAt(flash, boot, kUnix + 600 + 900 + 20, 20);
    TEST_ASSERT_TRUE(outage.state == OutageState::Known);
    TEST_ASSERT_EQUAL_UINT32(900, outage.seconds);
    // A restart that kept power is not one.
    TEST_ASSERT_TRUE(outageAt(flash, boot, kUnix + 608, 5, false).state == OutageState::None);
}

TEST(test_outage_counts_two_cuts_before_the_clock_is_back_once)
{
    FakeFlash flash{kBytes};
    uint32_t boot = 0;
    runBoot(flash, boot, 600, kUnix, 100);
    runBoot(flash, boot, 300, 0, 0);  // 1000 s after the first ended
    // And 2000 s after that one: 3000 s off in all.
    const Outage outage = outageAt(flash, boot, kUnix + 600 + 1000 + 300 + 2000 + 50, 50);
    TEST_ASSERT_EQUAL_UINT32(3000, outage.seconds);
    // Once a boot has had the clock, the next one counts from there.
    runBoot(flash, boot, 100, kUnix + 3900, 50);
    TEST_ASSERT_EQUAL_UINT32(500, outageAt(flash, boot, kUnix + 4500 + 7, 7).seconds);
}

// Without a clock the hole stays undated, so a further restart must still know of it.
TEST(test_outage_the_fast_clocks_mark_stays_until_the_clock_is_known)
{
    MemStore store;
    TEST_ASSERT_TRUE(FastMark(store).set());
    FastMark mark(store);
    TEST_ASSERT_TRUE(mark.load());
    mark.update(0, 3600);
    TEST_ASSERT_TRUE(FastMark(store).load());
    mark.update(kUnix, 5);  // no record yet
    TEST_ASSERT_TRUE(FastMark(store).load());
    mark.update(kUnix, 10);
    TEST_ASSERT_FALSE(FastMark(store).load());
}

TEST(test_outage_of_a_box_that_never_had_a_clock_stays_unknown)
{
    FakeFlash flash{kBytes};
    uint32_t boot = 0;
    runBoot(flash, boot, 100, 0, 0);
    TEST_ASSERT_TRUE(outageAt(flash, boot, kUnix, 5).state == OutageState::Unknown);
}

TEST(test_persistence_a_told_alert_is_not_announced_again_after_a_restart)
{
    MemStore store;
    AlertMessage m;
    {
        Board board(store);
        startGrow(board, "test grow");
        board.real.fail();
        for (uint32_t s = 11; s < 400; ++s) board.step(s);
        TEST_ASSERT_TRUE(board.control.alerts.next(m));
        board.control.alerts.sent(m);
        TEST_ASSERT_TRUE(board.save());
    }
    Board board(store);
    board.real.fail();
    for (uint32_t s = 0; s < 400; ++s) board.step(s);
    TEST_ASSERT_TRUE(board.control.alerts.active(Fault::SensorFailed));
    TEST_ASSERT_FALSE(board.control.alerts.next(m));
}

namespace
{
// Fine humidity, so that the learner counts and nothing mists.
void live(Board& board, uint32_t fromS, uint32_t seconds)
{
    board.real.set(215, 950);
    for (uint32_t s = fromS; s < fromS + seconds; ++s)
    {
        board.real.update(s * 1000);
        board.step(s);
        TEST_ASSERT_TRUE(board.save());
    }
}
}  // namespace

TEST(test_persistence_the_learned_misting_is_saved_once_an_hour)
{
    MemStore store;
    {
        Board board(store);
        startGrow(board, "g");
        live(board, 11, 60);
        const uint32_t writes = store.writes;
        live(board, 71, 3500);
        TEST_ASSERT_EQUAL_UINT32(writes, store.writes);
        live(board, 3571, 3 * 3600);
        TEST_ASSERT_EQUAL_UINT32(writes + 6, store.writes);  // two copies, three hours
    }
    Board board(store);
    TEST_ASSERT_UINT32_WITHIN(60, 3 * 3600, board.control.learner.usableS());
}

TEST(test_persistence_power_cuts_every_90_minutes_still_learn_enough)
{
    MemStore store;
    {
        Board board(store);
        startGrow(board, "g");
        TEST_ASSERT_TRUE(board.save());
    }
    for (uint32_t cut = 0; cut < 6; ++cut)
    {
        Board board(store);
        live(board, 1, 5400);
    }
    Board board(store);
    TEST_ASSERT_TRUE(board.control.learner.intervalMs(10000) != 0);
}

TEST(test_persistence_the_learned_misting_goes_with_the_grow)
{
    for (const bool another : {false, true})
    {
        MemStore store;
        {
            Board board(store);
            startGrow(board, "g");
            board.control.learner.restore(900, 30000);
            board.persistence.reserved.learnedMistS = 900;
            board.persistence.reserved.learnedUsableS = 30000;
            TEST_ASSERT_TRUE(board.save());
            if (another)
            {
                board.control.growInfo = GrowInfo();  // abandoned and started between two saves
            }
            else
                board.control.grow = false;
            board.step(20);
            TEST_ASSERT_EQUAL_UINT32(0, board.control.learner.mistS());
            TEST_ASSERT_TRUE(board.save());
        }
        Board board(store);
        TEST_ASSERT_EQUAL_UINT32(0, board.control.learner.usableS());
        TEST_ASSERT_EQUAL_UINT32(0, board.persistence.reserved.learnedMistS);
    }
}

TEST(test_persistence_an_absurd_learned_amount_is_none)
{
    MemStore store;
    {
        Board board(store);
        startGrow(board, "g");
        board.persistence.reserved.learnedMistS = 5000;
        board.persistence.reserved.learnedUsableS = 4000;
        TEST_ASSERT_TRUE(board.save());
    }
    Board board(store);
    TEST_ASSERT_EQUAL_UINT32(0, board.control.learner.usableS());
    TEST_ASSERT_EQUAL_UINT32(0, board.persistence.reserved.learnedMistS);
}

TEST(test_keeper_keeps_the_crash_note_up_to_date)
{
    MemStore store;
    CrashLog::Note note{};
    FakeSensor real({200, 900});
    Control control(real, {200, 900});
    // Three crashes, each right after the last one's start: the note is written at once.
    for (uint32_t i = 0; i < CrashLog::kCrashes; ++i)
        Keeper(store).begin(control, note, true, true, false);
    Keeper keeper(store);
    keeper.begin(control, note, true, false, false);
    keeper.update(control, 1, 0, 0, nullptr);
    TEST_ASSERT_EQUAL_UINT32(CrashLog::kCrashes, control.recentCrashes);
    // An hour of running ages them out of it too.
    keeper.update(control, CrashLog::kWindowS, 0, 0, nullptr);
    Keeper later(store);
    later.begin(control, note, true, false, false);
    later.update(control, 1, 0, 0, nullptr);
    TEST_ASSERT_EQUAL_UINT32(0, control.recentCrashes);
}

TEST(test_persistence_distances_saved_by_an_older_firmware_become_thresholds)
{
    MemStore store;
    {
        Board board(store);
        board.control.settings.target = 870;
        TEST_ASSERT_TRUE(board.save());
    }
    // As the older firmware stored them: target 70 %, dry_offset 5 %, emergency_offset 15 %,
    // cooling_temp 33.0, cooling_hysteresis 2.0.
    const uint8_t old[] = {0, 188, 2,  0,  0, 1, 50, 0,  0,  0, 2, 150, 0,
                           0, 0,   13, 74, 1, 0, 0,  14, 20, 0, 0, 0};
    SavedRecord record("seta", "setb");
    uint8_t newest[SavedRecord::kMaxPayload];
    uint32_t size = 0;
    bool redundant = false;
    record.load(store, newest, size, redundant);
    TEST_ASSERT_TRUE(record.save(store, old, sizeof(old)));
    Board board(store);
    TEST_ASSERT_EQUAL_INT32(700, board.control.settings.target);
    TEST_ASSERT_EQUAL_INT32(650, board.control.settings.dryBelow);
    TEST_ASSERT_EQUAL_INT32(550, board.control.settings.veryDryBelow);
    TEST_ASSERT_EQUAL_INT32(310, board.control.settings.coolingStop);
}
