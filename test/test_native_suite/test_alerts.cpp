#include <unity.h>

#include <cstring>

#define TEST_SUITE_NAME "test_alerts"
#include "../support/registry.h"
#include "alert-text.h"

namespace
{
constexpr uint32_t kMinute = 60000;
constexpr uint32_t kHour = 60 * kMinute;

struct Rig
{
    Alerts alerts;
    ClimateSettings settings;
    AlertInput in;
    uint32_t stepMs = 10000;

    explicit Rig(uint32_t startMs = 0)
    {
        in.nowMs = startMs;
        in.sensor = SensorPhase::Ok;
        in.temperatureTenths = 270;
        in.humidityTenths = 900;
        in.grow = true;
        alerts.update(in, settings);
    }
    void run(uint32_t ms)
    {
        for (uint32_t done = 0; done < ms; done += stepMs)
        {
            in.nowMs += stepMs;
            alerts.update(in, settings);
        }
    }
    // Everything owed is delivered; how many of one kind there were.
    uint32_t deliver(AlertMessage::Kind kind)
    {
        uint32_t count = 0;
        AlertMessage m;
        while (alerts.next(m))
        {
            if (m.kind == kind) ++count;
            alerts.sent(m);
        }
        return count;
    }
    // Delivering as soon as anything is owed.
    uint32_t live(uint32_t ms, AlertMessage::Kind kind)
    {
        uint32_t count = 0;
        for (uint32_t done = 0; done < ms; done += stepMs)
        {
            run(stepMs);
            count += deliver(kind);
        }
        return count;
    }
    uint32_t owed()
    {
        uint32_t count = 0;
        AlertMessage m;
        for (uint32_t i = 0; i < Alerts::kOwedSlots; ++i) count += alerts.owed(i, m);
        return count;
    }
    const char* text(const AlertMessage& m, int32_t clockS = Explain::kNoClock)
    {
        static char buffer[AlertText::kMessageSize];
        Explain::Text out(buffer);
        AlertText::message({alerts, settings, clockS}, m, out);
        TEST_ASSERT_FALSE_MESSAGE(out.truncated(), buffer);
        return buffer;
    }
};

using Kind = AlertMessage::Kind;
}  // namespace

TEST(test_the_temperature_limits_themselves_are_fine_and_a_brief_excursion_too)
{
    Rig rig;
    for (const int16_t fine : {250, 300})
    {
        rig.in.temperatureTenths = fine;
        rig.run(kHour);
    }
    rig.in.temperatureTenths = 249;
    rig.run(4 * kMinute);
    rig.in.temperatureTenths = 250;
    rig.run(10000);
    rig.in.temperatureTenths = 301;
    rig.run(4 * kMinute);
    TEST_ASSERT_FALSE(rig.alerts.active(Fault::TooCold));
    TEST_ASSERT_FALSE(rig.alerts.active(Fault::TooHot));
    rig.run(kMinute);
    TEST_ASSERT_TRUE(rig.alerts.active(Fault::TooHot));
}

TEST(test_a_reading_wobbling_around_a_limit_is_one_alert)
{
    Rig rig;
    rig.in.temperatureTenths = 249;
    rig.run(5 * kMinute);
    uint32_t cleared = 0;
    for (int32_t i = 0; i < 30; ++i)
    {
        rig.in.temperatureTenths = i % 2 == 0 ? 250 : 249;
        cleared += rig.live(8 * kMinute, Kind::Cleared);
    }
    TEST_ASSERT_EQUAL_UINT32(0, cleared);
    TEST_ASSERT_TRUE(rig.alerts.active(Fault::TooCold));
    rig.in.temperatureTenths = 250;
    TEST_ASSERT_EQUAL_UINT32(1, rig.live(11 * kMinute, Kind::Cleared));
}

TEST(test_too_dry_needs_its_whole_time_without_interruption_and_starts_with_the_grow)
{
    Rig rig;
    rig.in.grow = false;
    rig.in.humidityTenths = 500;
    rig.in.temperatureTenths = 200;
    rig.run(2 * kHour);
    TEST_ASSERT_EQUAL_UINT32(0, rig.owed());
    TEST_ASSERT_FALSE(rig.alerts.active(Fault::TooDry));
    rig.in.grow = true;
    rig.in.temperatureTenths = 270;
    rig.run(29 * kMinute);
    TEST_ASSERT_FALSE(rig.alerts.active(Fault::TooDry));
    rig.in.humidityTenths = 750;  // the limit itself
    rig.run(10000);
    rig.in.humidityTenths = 500;
    rig.run(29 * kMinute);
    TEST_ASSERT_FALSE(rig.alerts.active(Fault::TooDry));
    rig.in.sensor = SensorPhase::Holding;  // a dropout is not an interruption
    rig.run(kMinute);
    rig.in.sensor = SensorPhase::Ok;
    rig.run(kMinute);
    TEST_ASSERT_TRUE(rig.alerts.active(Fault::TooDry));
    TEST_ASSERT_EQUAL_UINT32(1, rig.deliver(Kind::Start));
}

TEST(test_start_hourly_reminders_and_clear_across_a_millis_wrap)
{
    Rig rig(UINT32_MAX - kHour);
    rig.in.sensor = SensorPhase::Gone;
    TEST_ASSERT_EQUAL_UINT32(1, rig.live(10000, Kind::Start));
    TEST_ASSERT_EQUAL_UINT32(5, rig.live(5 * kHour, Kind::Reminder));
    rig.in.sensor = SensorPhase::Ok;
    TEST_ASSERT_EQUAL_UINT32(1, rig.live(kHour, Kind::Cleared));
    TEST_ASSERT_EQUAL_UINT32(0, rig.owed());
}

TEST(test_hours_without_delivery_collapse_into_one_message_each)
{
    Rig rig;
    rig.in.sensor = SensorPhase::Gone;
    TEST_ASSERT_EQUAL_UINT32(1, rig.live(10000, Kind::Start));
    rig.run(5 * kHour);
    TEST_ASSERT_EQUAL_UINT32(1, rig.owed());
    TEST_ASSERT_EQUAL_UINT32(1, rig.deliver(Kind::Reminder));
    rig.run(2 * kHour);
    rig.in.sensor = SensorPhase::Ok;
    rig.run(kHour);
    TEST_ASSERT_EQUAL_UINT32(1, rig.owed());
    TEST_ASSERT_EQUAL_UINT32(1, rig.deliver(Kind::Cleared));
}

TEST(test_a_fault_that_came_and_went_unsent_is_one_summary)
{
    Rig rig;
    for (int32_t i = 0; i < 3; ++i)
    {
        rig.in.temperatureTenths = 320;
        rig.run(20 * kMinute);
        rig.in.temperatureTenths = 270;
        rig.run(20 * kMinute);
    }
    AlertMessage m;
    TEST_ASSERT_TRUE(rig.alerts.next(m));
    TEST_ASSERT_TRUE(m.kind == Kind::Summary);
    TEST_ASSERT_EQUAL_UINT8(3, m.times);
    TEST_ASSERT_EQUAL_STRING(
        "Sporacus: Earlier: Too hot, 3 times. It started 1 hour 55 min ago and was over after "
        "1 hour 45 min. All fine now.",
        rig.text(m));
    TEST_ASSERT_EQUAL_UINT32(1, rig.deliver(Kind::Summary));
    TEST_ASSERT_EQUAL_UINT32(0, rig.owed());
}

TEST(test_what_happens_while_a_message_is_on_its_way_is_still_owed)
{
    Rig rig;
    rig.in.sensor = SensorPhase::Gone;
    rig.run(10000);
    AlertMessage start;
    TEST_ASSERT_TRUE(rig.alerts.next(start));
    rig.in.sensor = SensorPhase::Ok;
    rig.run(kHour);
    rig.alerts.sent(start);
    AlertMessage cleared;
    TEST_ASSERT_TRUE(rig.alerts.next(cleared));
    TEST_ASSERT_TRUE(cleared.kind == Kind::Cleared);
    rig.in.sensor = SensorPhase::Gone;
    rig.run(10000);
    TEST_ASSERT_EQUAL_UINT32(0, rig.owed());  // on again, which the reader still believes
    rig.alerts.sent(cleared);
    TEST_ASSERT_EQUAL_UINT32(1, rig.deliver(Kind::Start));
}

TEST(test_a_restart_announces_nothing_twice_and_still_clears)
{
    Rig before;
    before.in.sensor = SensorPhase::Gone;
    before.run(10000);
    before.deliver(Kind::Start);

    Rig after;
    after.alerts.restore(before.alerts.told());
    after.in.sensor = SensorPhase::Waiting;
    after.run(kMinute);
    TEST_ASSERT_TRUE(after.alerts.active(Fault::SensorFailed));
    TEST_ASSERT_EQUAL_UINT32(0, after.owed());
    after.in.sensor = SensorPhase::Ok;
    after.run(9 * kMinute);
    TEST_ASSERT_EQUAL_UINT32(0, after.owed());
    after.run(2 * kMinute);
    AlertMessage m;
    TEST_ASSERT_TRUE(after.alerts.next(m));
    TEST_ASSERT_EQUAL_STRING("Sporacus: Fixed: Sensor failed. The sensor is answering again.",
                             after.text(m));
}

TEST(test_the_tank_alert_ignores_a_flapping_suspicion)
{
    Rig rig;
    rig.in.humidityTenths = 800;  // not too dry, not near the target
    uint32_t starts = 0;
    uint32_t clears = 0;
    for (int32_t i = 0; i < 20; ++i)
    {
        rig.in.tankSuspected = true;
        starts += rig.live(10 * kMinute, Kind::Start);
        rig.in.tankSuspected = false;
        clears += rig.live(30 * kMinute, Kind::Cleared);
    }
    TEST_ASSERT_EQUAL_UINT32(1, starts);
    TEST_ASSERT_EQUAL_UINT32(0, clears);
    rig.in.humidityTenths = 880;
    TEST_ASSERT_EQUAL_UINT32(1, rig.live(11 * kMinute, Kind::Cleared));

    rig.in.humidityTenths = 700;
    rig.in.tankSuspected = true;
    rig.run(10000);
    rig.in.tankSuspected = false;
    ++rig.in.refills;  // "I refilled it"
    rig.run(10000);
    TEST_ASSERT_FALSE(rig.alerts.active(Fault::TankEmpty));
}

TEST(test_injected_readings_show_but_send_nothing_and_leave_real_alerts_alone)
{
    Rig rig;
    rig.in.temperatureTenths = 320;
    rig.run(10 * kMinute);
    rig.deliver(Kind::Start);
    rig.in.injected = true;
    rig.in.temperatureTenths = 100;
    rig.run(20 * kMinute);
    TEST_ASSERT_TRUE(rig.alerts.active(Fault::TooCold));
    TEST_ASSERT_TRUE(rig.alerts.fake(Fault::TooCold));
    TEST_ASSERT_TRUE(rig.alerts.active(Fault::TooHot));
    TEST_ASSERT_FALSE(rig.alerts.fake(Fault::TooHot));
    TEST_ASSERT_EQUAL_UINT32(0, rig.owed());
    rig.in.injected = false;
    rig.in.temperatureTenths = 320;
    rig.run(10000);
    TEST_ASSERT_FALSE(rig.alerts.active(Fault::TooCold));
    TEST_ASSERT_EQUAL_UINT32(0, rig.owed());

    // An injected failure's tail is as fake.
    rig.in.injected = true;
    rig.in.sensor = SensorPhase::Gone;
    rig.run(kMinute);
    rig.in.injected = false;
    rig.run(kMinute);
    TEST_ASSERT_TRUE(rig.alerts.fake(Fault::SensorFailed));
    TEST_ASSERT_EQUAL_UINT32(0, rig.owed());
    rig.run(5 * kMinute);  // it really is dead
    TEST_ASSERT_FALSE(rig.alerts.fake(Fault::SensorFailed));
    TEST_ASSERT_EQUAL_UINT32(1, rig.deliver(Kind::Start));
}

TEST(test_without_a_grow_the_sensor_is_shown_but_not_told_and_a_grow_ends_quietly)
{
    Rig rig;
    rig.in.grow = false;
    rig.in.sensor = SensorPhase::Gone;
    rig.in.crashLoop = true;
    rig.run(kHour);
    TEST_ASSERT_TRUE(rig.alerts.active(Fault::SensorFailed));
    TEST_ASSERT_FALSE(rig.alerts.active(Fault::CrashLoop));
    TEST_ASSERT_EQUAL_UINT32(0, rig.owed());
    rig.in.grow = true;
    rig.run(10000);
    TEST_ASSERT_EQUAL_UINT32(2, rig.deliver(Kind::Start));
    rig.in.grow = false;
    rig.run(kHour);
    TEST_ASSERT_EQUAL_UINT32(0, rig.owed());
    TEST_ASSERT_EQUAL_UINT8(0, rig.alerts.told());
}

TEST(test_a_test_fault_is_marked_and_ends_by_itself)
{
    Rig rig;
    TEST_ASSERT_TRUE(rig.alerts.startTest(Fault::TooHot, kMinute));
    TEST_ASSERT_TRUE(rig.alerts.fake(Fault::TooHot));
    AlertMessage m;
    TEST_ASSERT_TRUE(rig.alerts.next(m));
    TEST_ASSERT_TRUE(m.test);
    TEST_ASSERT_NOT_NULL(std::strstr(rig.text(m), "TEST, nothing is wrong."));
    rig.alerts.sent(m);
    TEST_ASSERT_EQUAL_UINT8(0, rig.alerts.told());
    TEST_ASSERT_EQUAL_UINT32(1, rig.live(2 * kMinute, Kind::Cleared));
    TEST_ASSERT_FALSE(rig.alerts.active(Fault::TooHot));
    rig.in.sensor = SensorPhase::Gone;
    rig.run(10000);
    TEST_ASSERT_FALSE(rig.alerts.startTest(Fault::SensorFailed, kMinute));
}

TEST(test_an_outage_over_two_minutes_is_told_once_its_length_is_known)
{
    for (const uint32_t seconds : {120U, 121U})
    {
        Rig rig;
        rig.run(kHour);
        TEST_ASSERT_EQUAL_UINT32(0, rig.owed());  // unknown: wait
        rig.in.outageKnown = true;
        rig.in.outageS = seconds;
        rig.run(10000);
        TEST_ASSERT_EQUAL_UINT32(seconds > 120, rig.deliver(Kind::Outage));
        rig.run(10000);
        TEST_ASSERT_EQUAL_UINT32(0, rig.owed());
    }
    Rig never;
    never.in.outageUndatable = true;
    never.run(10000);
    AlertMessage m;
    TEST_ASSERT_TRUE(never.alerts.next(m));
    TEST_ASSERT_EQUAL_STRING(
        "Sporacus: I lost power, and for how long is unknown. I am running again.", never.text(m));
}

TEST(test_messages_give_values_limits_and_the_time_when_late)
{
    Rig rig;
    rig.settings.coldLimit = 240;
    rig.in.temperatureTenths = 230;
    rig.run(5 * kMinute);
    AlertMessage m;
    TEST_ASSERT_TRUE(rig.alerts.next(m));
    TEST_ASSERT_EQUAL_STRING(
        "Sporacus: Too cold! It is 23 \xC2\xB0"
        "C, the limit is at least 24 \xC2\xB0"
        "C. Check the heating mat.",
        rig.text(m));
    rig.run(20 * kMinute);
    TEST_ASSERT_TRUE(rig.alerts.next(m));
    TEST_ASSERT_NOT_NULL(std::strstr(rig.text(m), "It started 20 min ago."));
    TEST_ASSERT_NOT_NULL(std::strstr(rig.text(m, 14 * 3600 + 26 * 60), "It started at 14:06."));
}

TEST(test_injected_readings_never_reach_a_real_message)
{
    Rig rig;
    rig.in.temperatureTenths = 320;
    rig.run(10 * kMinute);
    AlertMessage start;
    TEST_ASSERT_TRUE(rig.alerts.next(start));
    rig.in.injected = true;
    rig.in.temperatureTenths = 100;
    rig.run(10000);
    TEST_ASSERT_NOT_NULL(std::strstr(rig.text(start), "It is 32 "));
    rig.alerts.sent(start);
    TEST_ASSERT_EQUAL_UINT32(0, rig.live(2 * kHour, Kind::Reminder));
}

TEST(test_a_test_gives_way_to_the_real_fault)
{
    Rig rig;
    TEST_ASSERT_TRUE(rig.alerts.startTest(Fault::TooHot, 10 * kMinute));
    rig.in.temperatureTenths = 320;
    rig.run(6 * kMinute);
    TEST_ASSERT_FALSE(rig.alerts.testing(Fault::TooHot));
    TEST_ASSERT_FALSE(rig.alerts.fake(Fault::TooHot));
    TEST_ASSERT_EQUAL_UINT32(1, rig.owed());
}

TEST(test_a_restored_alert_without_a_reading_gives_no_value)
{
    Rig rig;
    Alerts alerts;
    alerts.restore(1U << static_cast<uint8_t>(Fault::TooCold));
    char buffer[AlertText::kBannerSize];
    Explain::Text out(buffer);
    AlertText::banner({alerts, rig.settings}, Fault::TooCold, out);
    TEST_ASSERT_EQUAL_STRING("No reading yet since the restart.", buffer);
}

TEST(test_crashes_clear_and_a_grow_ending_drops_the_outage)
{
    Rig rig;
    rig.in.crashLoop = true;
    rig.run(10000);
    TEST_ASSERT_EQUAL_UINT32(1, rig.deliver(Kind::Start));
    rig.in.crashLoop = false;
    TEST_ASSERT_EQUAL_UINT32(1, rig.live(2 * kMinute, Kind::Cleared));
    rig.in.outageKnown = true;
    rig.in.outageS = 600;
    rig.run(10000);
    rig.in.grow = false;
    rig.run(10000);
    TEST_ASSERT_EQUAL_UINT32(0, rig.owed());
}

namespace
{
const char* banner(Rig& rig, Fault fault)
{
    static char buffer[AlertText::kBannerSize];
    Explain::Text out(buffer);
    AlertText::banner({rig.alerts, rig.settings}, fault, out);
    TEST_ASSERT_FALSE(out.truncated());
    return buffer;
}
}  // namespace

// Each fault in every state it can show: bad, holding, only clearing, without a reading, injected,
// a test, restored; with every kind of saved data lost, and the widest numbers.
TEST(test_every_banner_and_message_fits)
{
    constexpr SensorPhase kPhases[] = {SensorPhase::Ok, SensorPhase::Holding, SensorPhase::Gone,
                                       SensorPhase::Waiting};
    for (uint32_t c = 0; c < 2048; ++c)
    {
        const bool restored = (c & 1) != 0;
        const bool injected = (c & 2) != 0;
        const bool over = (c & 4) != 0;  // the conditions end again
        const bool cold = (c & 8) != 0;
        const SensorPhase last = kPhases[(c >> 4) & 3];
        const bool test = (c & 64) != 0;
        const bool long_ = (c & 128) != 0;
        Rig rig;
        rig.stepMs = long_ ? kHour : kMinute;
        rig.settings.coldLimit = -400;
        rig.settings.hotLimit = -400;
        rig.settings.dryLimit = 1000;
        if (cold) rig.settings.coldLimit = 800;
        rig.settings.dryTime = 0;
        if (restored) rig.alerts.restore(0xFF);
        rig.in.wiringDamaged = (c & 256) != 0;
        rig.in.wired = (c & 512) == 0;
        rig.in.dataDamaged = (c & 1024) != 0;
        rig.in.damaged = rig.in.wiringDamaged || rig.in.dataDamaged || !rig.in.wired;
        rig.in.injected = injected;
        rig.in.temperatureTenths = -399;
        rig.in.humidityTenths = 0;
        rig.in.tankSuspected = rig.in.crashLoop = true;
        rig.run(rig.stepMs * 20);
        rig.in.sensor = SensorPhase::Gone;
        rig.run(rig.stepMs * 2);
        if (over)
        {
            rig.in.sensor = SensorPhase::Ok;
            rig.in.tankSuspected = rig.in.crashLoop = rig.in.damaged = false;
            rig.in.wiringDamaged = rig.in.dataDamaged = false;
            rig.in.wired = true;
            rig.settings.coldLimit = -400;
            rig.settings.hotLimit = 800;
            rig.settings.dryLimit = 0;
            rig.run(10000);
        }
        rig.in.sensor = last;
        rig.run(10000);
        for (uint32_t i = 0; i < kFaultCount; ++i)
        {
            const Fault fault = static_cast<Fault>(i);
            if (test) rig.alerts.startTest(fault, kHour);
            if (rig.alerts.active(fault)) banner(rig, fault);
            AlertMessage m;
            for (uint32_t slot = 0; slot < Alerts::kOwedSlots; ++slot)
            {
                if (!rig.alerts.owed(slot, m)) continue;
                rig.text(m, 23 * 3600);
                m.ageS = m.lastedS = UINT32_MAX / 1000;
                for (const Kind kind : {Kind::Start, Kind::Reminder, Kind::Cleared, Kind::Summary})
                {
                    m.kind = kind;
                    m.times = UINT8_MAX;
                    rig.text(m);
                }
            }
            if (test) rig.alerts.stopTest();
        }
    }
}

TEST(test_a_fault_that_is_only_clearing_says_so_until_its_condition_returns)
{
    Rig rig;
    rig.in.temperatureTenths = 320;
    rig.run(5 * kMinute);
    rig.deliver(Kind::Start);
    rig.in.temperatureTenths = 270;
    rig.run(2 * kMinute + 10000);
    TEST_ASSERT_EQUAL_STRING("Was too hot", AlertText::title(rig.alerts, Fault::TooHot));
    TEST_ASSERT_EQUAL_STRING(
        "Now 27 \xC2\xB0"
        "C, back within the limit. This clears in 8 min.",
        banner(rig, Fault::TooHot));
    rig.in.temperatureTenths = 320;
    rig.run(10000);
    TEST_ASSERT_EQUAL_STRING("Too hot", AlertText::title(rig.alerts, Fault::TooHot));
    TEST_ASSERT_NOT_NULL(std::strstr(banner(rig, Fault::TooHot), "It is 32 "));
}

TEST(test_each_fault_clearing_in_words)
{
    const struct
    {
        Fault fault;
        const char* title;
        const char* text;
    } cases[] = {
        {Fault::SensorFailed, "Sensor had failed",
         "The sensor is answering again. This clears in 10 min."},
        {Fault::TankEmpty, "Water tank looked empty",
         "It no longer looks empty. This clears when the humidity holds near the target, or after "
         "6 h without trouble."},
        {Fault::TooCold, "Was too cold",
         "Now 27 \xC2\xB0"
         "C, back within the limit. This clears in 10 min."},
        {Fault::TooDry, "Was too dry", "Now 90%, back within the limit. This clears in 10 min."},
        {Fault::CrashLoop, "Had repeated crashes", "No crash lately. This clears in 1 min."},
        {Fault::StorageDamaged, "Saved data was damaged",
         "It has been set again. This clears in 1 min."},
    };
    for (const auto& c : cases)
    {
        Rig rig;
        rig.alerts.restore(static_cast<uint8_t>(1U << static_cast<uint8_t>(c.fault)));
        rig.run(10000);
        TEST_ASSERT_EQUAL_STRING(c.title, AlertText::title(rig.alerts, c.fault));
        const char* text = banner(rig, c.fault);
        TEST_ASSERT_EQUAL_STRING(c.text, text);
    }
}

TEST(test_a_clearing_time_that_is_not_known_is_left_out)
{
    Rig rig;
    rig.in.temperatureTenths = 320;
    rig.run(5 * kMinute);
    rig.in.temperatureTenths = 270;
    rig.run(kMinute);
    rig.in.injected = true;  // the real one waits
    rig.in.temperatureTenths = 200;
    rig.run(10000);
    TEST_ASSERT_EQUAL_STRING("Back within the limit.", banner(rig, Fault::TooHot));
    rig.in.injected = false;
    rig.in.sensor = SensorPhase::Gone;
    rig.run(10000);
    TEST_ASSERT_EQUAL_STRING("Too hot", AlertText::title(rig.alerts, Fault::TooHot));
    TEST_ASSERT_EQUAL_STRING("No reading from the sensor just now.", banner(rig, Fault::TooHot));
}

TEST(test_a_reminder_waits_while_a_fault_is_only_clearing)
{
    Rig rig;
    rig.in.temperatureTenths = 320;
    rig.run(5 * kMinute);
    rig.deliver(Kind::Start);
    rig.run(55 * kMinute);
    rig.in.temperatureTenths = 270;
    TEST_ASSERT_EQUAL_UINT32(0, rig.live(6 * kMinute, Kind::Reminder));
    rig.in.temperatureTenths = 320;
    TEST_ASSERT_EQUAL_UINT32(1, rig.live(kMinute, Kind::Reminder));
}

TEST(test_a_start_sent_late_does_not_claim_what_is_over)
{
    Rig rig;
    rig.in.temperatureTenths = 320;
    rig.run(5 * kMinute);
    rig.in.temperatureTenths = 270;
    rig.run(kMinute);
    AlertMessage m;
    TEST_ASSERT_TRUE(rig.alerts.next(m));
    TEST_ASSERT_NOT_NULL(std::strstr(rig.text(m), "Sporacus: Was too hot! Now 27 "));
}

TEST(test_a_sensor_dropping_out_again_is_not_said_to_be_answering)
{
    Rig rig;
    rig.in.sensor = SensorPhase::Gone;
    rig.run(10000);
    rig.deliver(Kind::Start);
    rig.run(55 * kMinute);
    rig.in.sensor = SensorPhase::Ok;
    rig.run(6 * kMinute);
    rig.in.sensor = SensorPhase::Holding;
    TEST_ASSERT_EQUAL_UINT32(0, rig.live(kMinute, Kind::Reminder));
    TEST_ASSERT_EQUAL_STRING("The sensor answered again. This clears in 4 min.",
                             banner(rig, Fault::SensorFailed));
}
