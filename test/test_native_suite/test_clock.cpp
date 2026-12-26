#include <unity.h>

#include <string>

#define TEST_SUITE_NAME "test_clock"
#include "../support/registry.h"
#include "device-name.h"
#include "local-time.h"
#include "tz-table.h"
#include "wall-clock.h"

namespace
{
constexpr uint32_t kNoon = 1798977600;  // 2027-01-03 12:00:00 UTC

int32_t offsetAt(const char* zone, uint32_t unixS)
{
    return LocalTime::offset(TzTable::find(zone)->posix, unixS);
}

// The offset the second before a change and at it.
void assertChange(const char* zone, uint32_t at, int32_t before, int32_t after)
{
    TEST_ASSERT_EQUAL_INT32_MESSAGE(before, offsetAt(zone, at - 1), zone);
    TEST_ASSERT_EQUAL_INT32_MESSAGE(after, offsetAt(zone, at), zone);
}

std::string label(const char* name)
{
    char out[DeviceName::kSize];
    DeviceName::hostLabel(name, out);
    return out;
}
}  // namespace

TEST(test_daylight_saving_changes)
{
    assertChange("Europe/Berlin", 1806195600, 3600, 7200);  // 2027-03-28 01:00 UTC
    assertChange("Europe/Berlin", 1824944400, 7200, 3600);  // 2027-10-31 01:00 UTC
    assertChange("Europe/London", 1806195600, 0, 3600);
    assertChange("America/New_York", 1805007600, -18000, -14400);  // 2027-03-14 07:00 UTC
    assertChange("America/New_York", 1825567200, -14400, -18000);  // 2027-11-07 06:00 UTC
    assertChange("Australia/Sydney", 1806768000, 39600, 36000);    // 2027-04-03 16:00 UTC
    assertChange("Australia/Sydney", 1822492800, 36000, 39600);    // 2027-10-02 16:00 UTC
    // Winter is the "daylight" half here.
    assertChange("Europe/Dublin", 1806195600, 0, 3600);
}

TEST(test_zones_without_daylight_saving)
{
    TEST_ASSERT_EQUAL_INT32(0, offsetAt("UTC", kNoon));
    TEST_ASSERT_EQUAL_INT32(19800, offsetAt("Asia/Calcutta", kNoon));
    TEST_ASSERT_EQUAL_INT32(20700, offsetAt("Asia/Kathmandu", kNoon));
    TEST_ASSERT_EQUAL_INT32(-36000, offsetAt("Pacific/Honolulu", kNoon));
    TEST_ASSERT_EQUAL_INT32(12600, offsetAt("Asia/Tehran", kNoon));
    // Both gave up changing clocks in 2026 (tzdata 2026f).
    TEST_ASSERT_EQUAL_INT32(-25200, offsetAt("America/Vancouver", kNoon));
    TEST_ASSERT_EQUAL_INT32(0, offsetAt("Africa/Casablanca", kNoon));
    TEST_ASSERT_NULL(TzTable::find("Europe/Nowhere"));
    TEST_ASSERT_EQUAL_INT32(13 * 3600, LocalTime::secondsOfDay("CET-1", kNoon));
    TEST_ASSERT_EQUAL_INT32(23 * 3600, LocalTime::secondsOfDay("<-13>13", kNoon));
}

TEST(test_every_zone_has_a_sane_offset_all_year)
{
    for (const TzTable::Entry& zone : TzTable::TABLE)
        for (uint32_t day = 0; day < 730; ++day)
        {
            const int32_t offset = LocalTime::offset(zone.posix, kNoon + day * 86400);
            TEST_ASSERT_TRUE_MESSAGE(offset >= -12 * 3600 && offset <= 14 * 3600, zone.iana);
            TEST_ASSERT_EQUAL_INT32_MESSAGE(0, offset % 900, zone.iana);
        }
}

TEST(test_clock_is_unknown_until_told_and_ntp_beats_a_phone)
{
    WallClock clock;
    TEST_ASSERT_TRUE(clock.source() == ClockSource::Unknown);
    TEST_ASSERT_EQUAL_UINT32(0, clock.unixAt(1000));
    TEST_ASSERT_FALSE(clock.set(ClockSource::Phone, 1000, 10));
    TEST_ASSERT_FALSE(clock.set(ClockSource::Phone, WallClock::kMaxUnix, 10));
    TEST_ASSERT_TRUE(clock.set(ClockSource::Phone, kNoon, 3 * 86400));  // days late
    TEST_ASSERT_EQUAL_UINT32(kNoon + 100, clock.unixAt(3 * 86400 + 100));
    TEST_ASSERT_TRUE(clock.set(ClockSource::Phone, kNoon - 7200, 3 * 86400));  // back
    TEST_ASSERT_EQUAL_UINT32(kNoon - 7200, clock.unixAt(3 * 86400));
    TEST_ASSERT_TRUE(clock.set(ClockSource::Ntp, kNoon + 7200, 3 * 86400));  // forward
    TEST_ASSERT_FALSE(clock.set(ClockSource::Phone, kNoon, 3 * 86400));
    TEST_ASSERT_TRUE(clock.set(ClockSource::Ntp, kNoon, 3 * 86400));
    TEST_ASSERT_TRUE(clock.source() == ClockSource::Ntp);
}

TEST(test_clock_survives_only_a_provable_restart)
{
    WallClock before;
    before.set(ClockSource::Ntp, kNoon, 500);
    const WallClock::Note note = before.note(kNoon);
    WallClock after;
    TEST_ASSERT_FALSE(after.restore(note, false, kNoon + 2, 1));  // power was lost
    TEST_ASSERT_FALSE(after.restore(note, true, 5, 1));           // the chip's clock restarted
    TEST_ASSERT_FALSE(after.restore(note, true, kNoon - 1, 1));
    TEST_ASSERT_FALSE(after.restore(note, true, kNoon + WallClock::kMaxRestartS + 1, 1));
    WallClock::Note broken = note;
    broken.unixS ^= 1;
    TEST_ASSERT_FALSE(after.restore(broken, true, kNoon + 2, 1));
    TEST_ASSERT_FALSE(after.restore(WallClock::Note{}, true, 0, 1));
    TEST_ASSERT_TRUE(after.source() == ClockSource::Unknown);
    TEST_ASSERT_TRUE(after.restore(note, true, kNoon + 2, 1));
    TEST_ASSERT_TRUE(after.source() == ClockSource::Ntp);
    TEST_ASSERT_EQUAL_UINT32(kNoon + 2, after.unixAt(1));
}

TEST(test_names_and_their_local_names)
{
    TEST_ASSERT_EQUAL_STRING("sporacus", label("Sporacus").c_str());
    TEST_ASSERT_EQUAL_STRING("mario-s-box-2", label("Mario's  Box #2!").c_str());
    TEST_ASSERT_EQUAL_STRING("k-che", label("K\xc3\xbc"
                                            "che")
                                          .c_str());
    TEST_ASSERT_EQUAL_STRING("sporacus", label("\xf0\x9f\x8d\x84").c_str());
    TEST_ASSERT_EQUAL_STRING("sporacus", label("---").c_str());
    TEST_ASSERT_NULL(
        DeviceName::check("K\xc3\xbc"
                          "che \"1\" \\ 2"));
    TEST_ASSERT_NULL(DeviceName::check(std::string(32, 'a').c_str()));
    // Among them an overlong character, a surrogate and one past the last.
    for (const char* bad : {"", " a", "a ", "a\nb", "a\x7f", "\xc3", "\x80", "\xff", "\xe0\x80\x80",
                            "\xed\xa0\x80", "\xf4\x90\x80\x80"})
        TEST_ASSERT_NOT_NULL_MESSAGE(DeviceName::check(bad), bad);
    TEST_ASSERT_NOT_NULL(DeviceName::check(std::string(33, 'a').c_str()));
}
