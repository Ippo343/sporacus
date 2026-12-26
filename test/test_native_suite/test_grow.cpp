#include <unity.h>

#include <cstring>
#include <string>
#include <vector>

#define TEST_SUITE_NAME "test_grow"
#include "../support/grow-rig.h"
#include "../support/registry.h"
#include "web-csv.h"

using namespace GrowRig;

namespace
{
bool has(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }

// A grow with one of everything.
void fillGrow(Board& b)
{
    b.clockKnown(kUnix);
    TEST_ASSERT_NULL(b.lifecycle.start("=test, \"grow\""));
    b.idle();
    SensorReading reading;
    reading.state = SensorState::Ok;
    reading.temperatureTenths = 250;
    reading.humidityTenths = 920;
    for (uint32_t i = 0; i < 40; ++i)
    {
        reading.timeMs = (b.uptimeS + 60) * 1000;
        b.step(60, false, true, &reading);
    }
    TEST_ASSERT_NULL(b.add(DiaryType::Note, "pins \xC3\xA9 seen"));
    TEST_ASSERT_NULL(b.add(DiaryType::Picking, "", 120, kUnix + 1000));
    TEST_ASSERT_NULL(b.add(DiaryType::Picking, "", 80, kUnix + 9 * 86400));
}

uint32_t reportsOf(const Board& b, uint32_t id)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < kReportSlots; ++i)
        n += b.grows_.reports().info(i).valid && b.grows_.reports().info(i).growId == id ? 1 : 0;
    return n;
}

// Until the finishing is saved at `stage`; then a restart.
Board& restartAt(Rig& rig, uint8_t stage)
{
    for (uint32_t i = 0; i < 400 && rig.board->lifecycle.stage() != stage; ++i) rig.board->step();
    TEST_ASSERT_EQUAL_UINT8(stage, rig.board->lifecycle.stage());
    rig.reboot();
    return *rig.board;
}

// A grow whose mister runs without the humidity rising.
void suspectTheTank(Board& b)
{
    TEST_ASSERT_NULL(b.lifecycle.start("dry"));
    for (uint32_t i = 0; i < 7200 && !b.control.tankSuspected(); ++i) b.step();
    TEST_ASSERT_TRUE(b.control.tankSuspected());
}
}  // namespace

TEST(test_grow_finishing_is_given_up_without_a_history)
{
    Rig rig;
    fillGrow(*rig.board);
    TEST_ASSERT_NULL(rig.board->lifecycle.finish("", false, rig.board->now()));
    Board& b = restartAt(rig, 1);
    b.noHistory = true;
    b.idle(290);
    TEST_ASSERT_TRUE(b.lifecycle.finishing());
    TEST_ASSERT_TRUE(b.control.finishing);
    b.idle(20);
    TEST_ASSERT_FALSE(b.lifecycle.finishing());
    TEST_ASSERT_FALSE(b.control.finishing);
    TEST_ASSERT_TRUE(b.control.grow);
    TEST_ASSERT_NOT_NULL(b.lifecycle.error());
    // Saved: a restart does not begin the wait again.
    rig.reboot();
    TEST_ASSERT_FALSE(rig.board->control.finishing);
    TEST_ASSERT_TRUE(rig.board->control.grow);
    rig.board->idle();
    TEST_ASSERT_EQUAL_UINT32(3, rig.board->grows_.diary().count());
}

TEST(test_grow_finishing_waits_for_a_late_history)
{
    Rig rig;
    fillGrow(*rig.board);
    TEST_ASSERT_NULL(rig.board->lifecycle.finish("", false, rig.board->now()));
    Board& b = restartAt(rig, 1);
    // Time counts only while it cannot be opened.
    for (uint32_t i = 0; i < 3; ++i)
    {
        b.noHistory = true;
        b.idle(200);
        b.noHistory = false;
        b.step();
    }
    TEST_ASSERT_TRUE(b.run());
    TEST_ASSERT_NULL(b.lifecycle.error());
    TEST_ASSERT_FALSE(b.control.grow);
}

TEST(test_grow_with_its_report_written_ends_without_a_history)
{
    Rig rig;
    fillGrow(*rig.board);
    TEST_ASSERT_NULL(rig.board->lifecycle.finish("", false, rig.board->now()));
    Board& b = restartAt(rig, 2);
    b.noHistory = true;
    b.idle(310);
    TEST_ASSERT_FALSE(b.lifecycle.finishing());
    TEST_ASSERT_FALSE(b.control.grow);
    TEST_ASSERT_FALSE(b.control.finishing);
    rig.reboot();
    TEST_ASSERT_FALSE(rig.board->control.grow);
    rig.board->idle(20);
    TEST_ASSERT_EQUAL_UINT32(1, rig.board->grows_.reports().count());
    TEST_ASSERT_EQUAL_UINT32(0, rig.board->grows_.diary().count());
}

TEST(test_grow_ended_without_a_history_still_drops_the_eleventh_report)
{
    Rig rig;
    for (uint32_t i = 0; i < kMaxReports; ++i)
    {
        TEST_ASSERT_NULL(rig.board->lifecycle.start("g"));
        rig.board->idle();
        TEST_ASSERT_NULL(rig.board->lifecycle.finish("", false, rig.board->now()));
        TEST_ASSERT_TRUE(rig.board->run());
        rig.board->idle();
    }
    TEST_ASSERT_NULL(rig.board->lifecycle.start("g"));
    rig.board->idle();
    TEST_ASSERT_NULL(rig.board->lifecycle.finish("", true, rig.board->now()));
    Board& b = restartAt(rig, 2);
    b.noHistory = true;
    b.idle(310);
    TEST_ASSERT_FALSE(b.control.grow);
    rig.reboot();
    rig.board->idle();
    // As soon as there is a history again, and only the oldest.
    const ReportStore& reports = rig.board->grows_.reports();
    TEST_ASSERT_EQUAL_UINT32(kMaxReports, reports.count());
    TEST_ASSERT_EQUAL_UINT32(kUnknown, reports.find(1));
    TEST_ASSERT_TRUE(reports.find(2) != kUnknown);
}

TEST(test_grow_started_after_a_restart_in_finishing_suspects_no_tank)
{
    Rig rig;
    suspectTheTank(*rig.board);
    TEST_ASSERT_NULL(rig.board->lifecycle.finish("", false, rig.board->now()));
    Board& b = restartAt(rig, 1);
    TEST_ASSERT_TRUE(b.run());
    TEST_ASSERT_FALSE(b.control.grow);
    b.idle();
    TEST_ASSERT_NULL(b.lifecycle.start("new"));
    b.idle();
    TEST_ASSERT_FALSE(b.control.tankSuspected());
    // Nor is it taken for resumed, with fresh air due at once.
    TEST_ASSERT_TRUE(b.control.decision().freshDueInMs > 0);
}

TEST(test_grow_going_on_after_a_given_up_finishing_tests_the_tank_at_once)
{
    Rig rig;
    suspectTheTank(*rig.board);
    TEST_ASSERT_NULL(rig.board->lifecycle.finish("", false, rig.board->now()));
    Board& b = restartAt(rig, 1);
    b.noHistory = true;
    b.idle(302);
    TEST_ASSERT_FALSE(b.control.finishing);
    TEST_ASSERT_TRUE(b.control.tankSuspected());
    bool tested = false;
    for (uint32_t i = 0; i < 120; ++i)
    {
        b.step();
        tested = tested || b.control.decision().misterReason == MisterReason::TestPulse;
    }
    TEST_ASSERT_TRUE(tested);
}

TEST(test_grow_finishing_writes_the_report_then_clears)
{
    Rig rig;
    Board& b = *rig.board;
    fillGrow(b);
    b.control.settings.target = 910;
    b.idle();
    TEST_ASSERT_NULL(b.lifecycle.finish("done, \"well\"", false, b.now()));
    TEST_ASSERT_TRUE(b.control.finishing);
    TEST_ASSERT_TRUE(b.run());
    TEST_ASSERT_NULL(b.lifecycle.error());
    TEST_ASSERT_FALSE(b.control.grow);
    TEST_ASSERT_FALSE(b.control.finishing);
    b.idle();
    TEST_ASSERT_EQUAL_UINT32(0, b.grows_.diary().count());
    HistoryReader reader(b.history, Tier::Coarse);
    HistoryEntry entry;
    LogWalker::Step step;
    while ((step = reader.next(entry)) == LogWalker::Step::More) {}
    TEST_ASSERT_TRUE(step == LogWalker::Step::End);
    TEST_ASSERT_EQUAL_UINT32(1, b.grows_.reports().count());
    const std::string csv = b.csv(1);
    TEST_ASSERT_TRUE(has(csv, "\"grow\",\"'=test, \"\"grow\"\"\""));
    TEST_ASSERT_TRUE(has(csv, "\"final note\",\"done, \"\"well\"\"\""));
    TEST_ASSERT_TRUE(has(csv, "\"total grams\",200"));
    TEST_ASSERT_TRUE(has(csv, "\"flush\",1,120,0"));
    TEST_ASSERT_TRUE(has(csv, "\"flush\",2,80,8"));
    TEST_ASSERT_TRUE(has(csv, "\"note\",\"2027-01-15 08:40\",\"pins \xC3\xA9 seen\""));
    TEST_ASSERT_TRUE(has(csv, "\"setting\",\"target\",91.0"));
    TEST_ASSERT_TRUE(has(csv, "\"change\""));
    TEST_ASSERT_TRUE(has(csv, "25.0,25.0,25.0,92.0,92.0,92.0"));
}

TEST(test_grow_stop_needs_a_word_when_there_is_a_diary)
{
    Rig rig;
    Board& b = *rig.board;
    TEST_ASSERT_NULL(b.lifecycle.start("a"));
    b.idle();
    TEST_ASSERT_NULL(b.lifecycle.stop(false));
    TEST_ASSERT_NULL(b.lifecycle.start("b"));
    b.idle();
    TEST_ASSERT_NULL(b.add(DiaryType::Note, "x"));
    TEST_ASSERT_NOT_NULL(b.lifecycle.stop(false));
    TEST_ASSERT_TRUE(b.control.grow);
    TEST_ASSERT_NULL(b.lifecycle.stop(true));
    b.idle();
    TEST_ASSERT_EQUAL_UINT32(0, b.grows_.diary().count());
    TEST_ASSERT_EQUAL_UINT32(0, b.grows_.reports().count());
}

// Abandoned, then started again, with the power going at any point: never the old diary in the new.
TEST(test_grow_a_cut_while_abandoning_and_starting_keeps_no_old_diary)
{
    Media start;
    {
        Power power;
        Board b(start, power);
        fillGrow(b);
        b.idle();
    }
    for (uint32_t cut = 0; cut < 12; ++cut)
    {
        Rig rig;
        rig.media = start;
        rig.reboot();
        rig.board->idle();
        rig.power.left = cut;
        rig.power.how = Power::How::Torn;
        rig.board->lifecycle.stop(true);
        rig.board->step();
        rig.board->lifecycle.start("next");
        rig.board->idle();
        rig.reboot();
        Board& b = *rig.board;
        b.idle();
        if (b.control.grow && std::strcmp(b.control.growInfo.name, "next") == 0)
            TEST_ASSERT_EQUAL_UINT32(0, b.grows_.diary().count());
        // A diary only goes with its grow.
        else if (b.control.grow)
            TEST_ASSERT_EQUAL_UINT32(3, b.grows_.diary().count());
    }
}

TEST(test_grow_faults_end_with_a_restart_and_count_from_the_start)
{
    Rig rig;
    Board& b = *rig.board;
    b.clockKnown(kUnix);
    Event event;
    event.kind = EventKind::FaultRaised;
    event.code = static_cast<uint8_t>(Fault::TooCold);
    b.history.append(event);
    b.idle();
    TEST_ASSERT_NULL(b.lifecycle.start("g"));
    b.idle();
    event.uptimeS = b.uptimeS;
    event.code = static_cast<uint8_t>(Fault::SensorFailed);
    b.history.append(event);
    // Too dry, never told: raised again after the restart.
    event.code = static_cast<uint8_t>(Fault::TooDry);
    b.history.append(event);
    Event boot;
    boot.uptimeS = b.uptimeS + 1;
    b.history.append(boot);
    event.uptimeS = b.uptimeS + 2;
    b.history.append(event);
    b.uptimeS += 1000;
    TEST_ASSERT_NULL(b.lifecycle.finish("", false, b.now()));
    TEST_ASSERT_TRUE(b.run());
    const std::string csv = b.csv(1);
    TEST_ASSERT_TRUE(has(csv, "\"sensor failed\",\"2027-01-15 08:00\",,0"));
    TEST_ASSERT_TRUE(has(csv, "\"too cold\",\"2027-01-15 08:00\",,0"));
    TEST_ASSERT_TRUE(has(csv, "\"too dry\",\"2027-01-15 08:00\",,0"));
    TEST_ASSERT_TRUE(has(csv, "\"too dry\",\"2027-01-15 08:00\",998,1"));
    ReportCsv reader(b.grows_.reports(), b.grows_.reports().find(1));
    ReportCsv::Cursor far{0, UINT32_MAX};
    char chunk[64];
    TEST_ASSERT_TRUE(reader.read(far, chunk, sizeof(chunk)) > 0);
}

TEST(test_grow_gives_up_when_the_report_cannot_be_written)
{
    Rig rig;
    Board& b = *rig.board;
    fillGrow(b);
    rig.media.flash.badSector = FlashLayout::kReports.offset;
    TEST_ASSERT_NULL(b.lifecycle.finish("", false, b.now()));
    TEST_ASSERT_TRUE(b.run());
    TEST_ASSERT_NOT_NULL(b.lifecycle.error());
    TEST_ASSERT_TRUE(b.control.grow);
    TEST_ASSERT_FALSE(b.control.finishing);
    TEST_ASSERT_EQUAL_UINT32(3, b.grows_.diary().count());
    rig.media.flash.badSector = UINT32_MAX;
    TEST_ASSERT_NULL(b.lifecycle.finish("", false, b.now()));
    TEST_ASSERT_TRUE(b.run());
    TEST_ASSERT_FALSE(b.control.grow);
}

// A bad sector stops its own log, not the diary, the reports or the finishing.
TEST(test_grow_a_bad_history_sector_holds_nothing_else_up)
{
    for (const uint32_t area : {FlashLayout::kFine.offset, FlashLayout::kDiary.offset})
    {
        Rig rig;
        Board& b = *rig.board;
        FakeFlash& flash = rig.media.flash;
        flash.badSector = area + Flash::kSectorSize;
        flash.bytes[flash.badSector] = 0;  // not blank, so it wants erasing
        fillGrow(b);
        TEST_ASSERT_NULL(b.lifecycle.finish("", false, b.now()));
        TEST_ASSERT_TRUE(b.run());
        TEST_ASSERT_NULL(b.lifecycle.error());
        TEST_ASSERT_FALSE(b.control.grow);
        TEST_ASSERT_EQUAL_UINT32(1, b.grows_.reports().count());
        TEST_ASSERT_NULL(b.lifecycle.start("next"));
        b.idle();
        // Only the diary's own sector keeps the diary from emptying.
        TEST_ASSERT_EQUAL(area == FlashLayout::kDiary.offset, b.lifecycle.clearPending());
    }
}

TEST(test_grow_a_deleted_reports_number_is_not_given_again)
{
    Rig rig;
    Board& b = *rig.board;
    for (uint32_t i = 0; i < 2; ++i)
    {
        TEST_ASSERT_NULL(b.lifecycle.start("a"));
        b.idle();
        TEST_ASSERT_NULL(b.lifecycle.finish("", false, b.now()));
        TEST_ASSERT_TRUE(b.run());
    }
    TEST_ASSERT_NULL(b.grows_.remove(2));
    b.idle();
    TEST_ASSERT_NULL(b.lifecycle.start("b"));
    b.idle();
    TEST_ASSERT_NULL(b.lifecycle.finish("", false, b.now()));
    TEST_ASSERT_TRUE(b.run());
    TEST_ASSERT_EQUAL_UINT32(kUnknown, b.grows_.reports().find(2));
    TEST_ASSERT_EQUAL_UINT32(3, b.grows_.reports().newestSeq());
}

// A download may be asked for a few bytes at a time: a character split over two is not the end.
TEST(test_grow_a_report_download_in_tiny_pieces_is_whole)
{
    Rig rig;
    Board& b = *rig.board;
    fillGrow(b);
    TEST_ASSERT_NULL(b.lifecycle.finish("", false, b.now()));
    TEST_ASSERT_TRUE(b.run());
    CsvDownload download;
    TEST_ASSERT_TRUE(download.open(b, "report", 1));
    std::string all;
    char byte[1];
    while (download.read(byte, 1) == 1) all += byte[0];
    TEST_ASSERT_EQUAL_STRING(b.csv(1).c_str(), all.c_str());
}

TEST(test_grow_finishing_survives_a_cut_at_every_write)
{
    Media start;
    {
        Power power;
        Board b(start, power);
        fillGrow(b);
        b.idle();
    }
    const std::vector<uint8_t> flash = start.flash.bytes;
    const auto blobs = start.store.blobs;
    uint32_t cuts = 0;
    for (const Power::How how : {Power::How::Before, Power::How::Torn, Power::How::After})
    {
        for (uint32_t cut = 0;; ++cut)
        {
            Rig rig;
            rig.media.flash.bytes = flash;
            rig.media.store.blobs = blobs;
            rig.media.boots = start.boots;
            rig.reboot();
            rig.board->clockKnown(kUnix + 4000);
            rig.board->idle();
            const uint32_t id = rig.board->control.growInfo.id;
            rig.power.left = cut;
            rig.power.how = how;
            TEST_ASSERT_NULL(rig.board->lifecycle.finish("bye", false, rig.board->now()));
            rig.board->run();
            rig.board->idle(30);
            const bool died = rig.power.dead;
            rig.reboot();
            Board& b = *rig.board;
            // Never both lost: the diary, or the report.
            TEST_ASSERT_TRUE(b.grows_.diary().count() >= 3 || reportsOf(b, id) == 1);
            b.clockKnown(kUnix + 8000);
            TEST_ASSERT_TRUE(b.run());
            b.idle(30);
            if (b.control.grow)
            {
                // The request itself was lost; asked again.
                TEST_ASSERT_NULL(b.lifecycle.finish("bye", false, b.now()));
                TEST_ASSERT_TRUE(b.run());
                b.idle(30);
            }
            TEST_ASSERT_FALSE(b.control.grow);
            TEST_ASSERT_NULL(b.lifecycle.error());
            TEST_ASSERT_EQUAL_UINT32(1, reportsOf(b, id));
            TEST_ASSERT_EQUAL_UINT32(1, b.grows_.reports().count());
            TEST_ASSERT_EQUAL_UINT32(0, b.grows_.diary().count());
            const std::string csv = b.csv(b.grows_.reports().newestSeq());
            TEST_ASSERT_TRUE(has(csv, "\"total grams\",200"));
            TEST_ASSERT_TRUE(has(csv, "\"final note\",\"bye\""));
            TEST_ASSERT_TRUE(has(csv, "25.0,25.0,25.0"));
            ++cuts;
            if (!died) break;
        }
    }
    TEST_ASSERT_TRUE(cuts > 60);
}

TEST(test_grow_the_eleventh_report_needs_a_yes_and_replaces_the_oldest_only_when_safe)
{
    Media full;
    {
        Power power;
        Board b(full, power);
        b.clockKnown(kUnix);
        for (uint32_t i = 0; i < kMaxReports; ++i)
        {
            TEST_ASSERT_NULL(b.lifecycle.start("g"));
            b.idle();
            TEST_ASSERT_NULL(b.lifecycle.finish("", false, b.now()));
            TEST_ASSERT_TRUE(b.run());
        }
        TEST_ASSERT_EQUAL_UINT32(kMaxReports, b.grows_.reports().count());
        fillGrow(b);
        b.idle();
        TEST_ASSERT_NOT_NULL(b.lifecycle.finish("", false, b.now()));
        TEST_ASSERT_FALSE(b.control.finishing);
    }
    const std::vector<uint8_t> flash = full.flash.bytes;
    const auto blobs = full.store.blobs;
    for (const Power::How how : {Power::How::Torn, Power::How::After})
    {
        for (uint32_t cut = 0;; ++cut)
        {
            Rig rig;
            rig.media.flash.bytes = flash;
            rig.media.store.blobs = blobs;
            rig.media.boots = full.boots;
            rig.reboot();
            rig.board->clockKnown(kUnix + 4000);
            rig.board->idle();
            const uint32_t id = rig.board->control.growInfo.id;
            rig.power.left = cut;
            rig.power.how = how;
            TEST_ASSERT_NULL(rig.board->lifecycle.finish("", true, rig.board->now()));
            rig.board->run();
            rig.board->idle(30);
            const bool died = rig.power.dead;
            rig.reboot();
            Board& b = *rig.board;
            TEST_ASSERT_TRUE(b.grows_.reports().find(1) != kUnknown || reportsOf(b, id) == 1);
            TEST_ASSERT_TRUE(b.grows_.reports().count() >= kMaxReports);
            b.clockKnown(kUnix + 8000);
            TEST_ASSERT_TRUE(b.run());
            b.idle(30);
            if (b.control.grow)
            {
                TEST_ASSERT_NULL(b.lifecycle.finish("", true, b.now()));
                TEST_ASSERT_TRUE(b.run());
                b.idle(30);
            }
            TEST_ASSERT_EQUAL_UINT32(1, reportsOf(b, id));
            TEST_ASSERT_EQUAL_UINT32(kMaxReports, b.grows_.reports().count());
            TEST_ASSERT_TRUE(b.grows_.reports().find(1) == kUnknown);
            if (!died) break;
        }
    }
    // One can be deleted.
    Rig rig;
    rig.media.flash.bytes = flash;
    rig.media.store.blobs = blobs;
    rig.reboot();
    TEST_ASSERT_NOT_NULL(rig.board->grows_.remove(99));
    TEST_ASSERT_NULL(rig.board->grows_.remove(4));
    rig.board->idle();
    rig.reboot();
    TEST_ASSERT_EQUAL_UINT32(kMaxReports - 1, rig.board->grows_.reports().count());
}

// 60 days, a mist of 60 s every 10 min, three flushes, power cuts, days without a clock, and a
// cut in the middle of finishing.
TEST(test_grow_a_whole_grow_of_60_days)
{
    Rig rig;
    uint32_t unixS = kUnix;  // of the world
    rig.board->clockKnown(unixS);
    TEST_ASSERT_NULL(rig.board->lifecycle.start("long grow"));
    rig.board->idle();
    unixS += rig.board->uptimeS;
    uint32_t grams = 0;
    uint32_t recorded = 0;
    bool clock = true;
    for (uint32_t minute = 0; minute < 60 * 1440; ++minute)
    {
        const uint32_t day = minute / 1440 + 1;
        if (minute % 1440 == 720 && day % 13 == 0)
        {
            // Off for two hours; on days 26 and 52 the clock stays unknown until the next day.
            rig.reboot();
            unixS += 7200;
            clock = day % 26 != 0;
            if (clock) rig.board->clockKnown(unixS);
        }
        if (!clock && minute % 1440 == 0)
        {
            rig.board->clockKnown(unixS);
            clock = true;
        }
        Board& b = *rig.board;
        SensorReading reading;
        reading.state = SensorState::Ok;
        reading.temperatureTenths = static_cast<int16_t>(200 + day);
        reading.humidityTenths = day % 2 == 0 ? 950 : 850;
        reading.timeMs = (b.uptimeS + 60) * 1000;
        b.step(60, false, minute % 10 == 0, &reading);
        unixS += 60;
        ++recorded;
        if (minute % 1440 == 60 && (day == 20 || day == 22 || day == 35 || day == 55))
        {
            grams += day * 10;
            TEST_ASSERT_NULL(b.add(DiaryType::Picking, "", day * 10));
            TEST_ASSERT_NULL(b.add(DiaryType::Note, "picked"));
            unixS += 4;
        }
    }
    Board& b = *rig.board;
    TEST_ASSERT_NULL(b.lifecycle.finish("enough", false, b.now()));
    rig.power.left = 12;
    rig.power.how = Power::How::Torn;
    rig.board->run();
    TEST_ASSERT_TRUE(rig.power.dead);
    rig.reboot();
    Board& after = *rig.board;
    after.clockKnown(unixS + 600);
    TEST_ASSERT_TRUE(after.run());
    after.idle(30);
    TEST_ASSERT_FALSE(after.control.grow);
    TEST_ASSERT_EQUAL_UINT32(1, after.grows_.reports().count());

    const uint32_t slot = after.grows_.reports().find(1);
    ReportSummary s;
    TEST_ASSERT_TRUE(after.grows_.reports().readSummary(slot, s));
    TEST_ASSERT_EQUAL_UINT32(grams, s.grams);
    TEST_ASSERT_EQUAL_UINT16(4, s.pickings);
    TEST_ASSERT_EQUAL_UINT16(3, s.flushes);
    TEST_ASSERT_EQUAL_UINT16(1, s.daysPerLine);
    TEST_ASSERT_UINT32_WITHIN(1, 61, s.lines);
    uint8_t raw[DayLine::kBytes];
    TEST_ASSERT_TRUE(after.grows_.reports().readBody(slot, s.totalsAt(), raw, sizeof(raw)));
    const DayLine total = DayLine::decode(raw);
    // Each cut loses the period being gathered and no more.
    const uint32_t expected = recorded * 60;
    TEST_ASSERT_UINT32_WITHIN(5 * 1200, expected, total.coveredS);
    TEST_ASSERT_UINT32_WITHIN(5 * 180, recorded / 10 * 60, total.misterS);
    // Every line that is a whole day with a clock.
    TEST_ASSERT_TRUE(
        after.grows_.reports().readBody(slot, s.linesAt() + 9 * DayLine::kBytes, raw, sizeof(raw)));
    const DayLine tenth = DayLine::decode(raw);
    TEST_ASSERT_UINT32_WITHIN(1200, 86400, tenth.coveredS);
    TEST_ASSERT_UINT32_WITHIN(120, 8640, tenth.misterS);
    TEST_ASSERT_INT_WITHIN(2, 210, tenth.temperature);
    TEST_ASSERT_UINT32_WITHIN(20, 950, tenth.humidity);
}

// Past kMaxLines days, neighbouring lines merge and nothing is left out of the totals.
TEST(test_grow_a_very_long_grow_thins_its_days)
{
    Rig rig;
    Board& b = *rig.board;
    b.clockKnown(kUnix);
    TEST_ASSERT_NULL(b.lifecycle.start("very long"));
    b.idle();
    // A record a day is enough to make a day.
    for (uint32_t day = 0; day < 250; ++day)
    {
        b.history.append(Tier::Coarse, b.control.growInfo.startUptimeS + 600 + day * 86400,
                         Sample());
    }
    b.uptimeS += 251 * 86400;
    TEST_ASSERT_NULL(b.lifecycle.finish("", false, b.now()));
    TEST_ASSERT_TRUE(b.run());
    ReportSummary s;
    TEST_ASSERT_TRUE(b.grows_.reports().readSummary(b.grows_.reports().find(1), s));
    TEST_ASSERT_EQUAL_UINT16(4, s.daysPerLine);
    TEST_ASSERT_TRUE(s.lines <= kMaxLines && s.lines >= 60);
}
