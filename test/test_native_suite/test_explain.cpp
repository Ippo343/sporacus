#include <unity.h>

#include <cstring>
#include <random>
#include <string>

#define TEST_SUITE_NAME "test_explain"
#include "../support/registry.h"
#include "console.h"

namespace
{
using Explain::Facts;

constexpr TrustedRange kRange = {200, 900};

struct Said
{
    std::string say, why, next, fans, mister;
    bool truncated = false;
    std::string all() const
    {
        return say + " | " + why + " | " + next + " | " + fans + " | " + mister;
    }
};

Said explain(const Facts& facts)
{
    Explain::StatusBuffers buffers;
    Explain::Status status = buffers.status();
    Explain::status(facts, status);
    Said said{buffers.say, buffers.why, buffers.next, buffers.fans, buffers.mister};
    said.truncated = status.say.truncated() || status.why.truncated() || status.next.truncated() ||
                     status.fans.truncated() || status.mister.truncated();
    return said;
}

bool has(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }

void assertHas(const std::string& text, const char* part)
{
    TEST_ASSERT_TRUE_MESSAGE(has(text, part), (std::string(part) + " not in: " + text).c_str());
}

// The real controller and guard, ticking every second.
struct Rig
{
    FakeSensor real{kRange};
    Control control{real, kRange};
    uint32_t ms = 0;
    int32_t clockS = Explain::kNoClock;

    explicit Rig(uint16_t humidity = 870, bool grow = true)
    {
        real.set(230, humidity);
        control.grow = grow;
        control.update(0);
    }
    void to(uint32_t second)
    {
        while (ms < second * 1000)
        {
            ms += 1000;
            control.update(ms);
        }
    }
    Facts facts() const
    {
        Facts f = Console::detail::facts(control);
        f.clockS = clockS;
        return f;
    }
    Said said() const { return explain(facts()); }
};

// Properties every status has to have.
void check(const Facts& facts)
{
    const Said said = explain(facts);
    const std::string all = said.all();
    TEST_ASSERT_FALSE_MESSAGE(said.truncated, all.c_str());
    for (const std::string* part : {&said.say, &said.why, &said.next, &said.fans, &said.mister})
    {
        TEST_ASSERT_FALSE_MESSAGE(part->empty(), all.c_str());
        TEST_ASSERT_TRUE_MESSAGE(part->front() != ' ' && part->back() != ' ', all.c_str());
    }
    for (const char* bad : {"null", "nan", "  ", "\"", "\\", " 1 hours", " 1 mists", " 0 min",
                            " 0 sec", " .", "..", "(null)"})
        TEST_ASSERT_FALSE_MESSAGE(has(all, bad), all.c_str());
    // No number is absurd: the longest are settings, hours at most.
    uint32_t number = 0;
    for (char c : all)
    {
        number = c >= '0' && c <= '9' ? number * 10 + static_cast<uint32_t>(c - '0') : 0;
        TEST_ASSERT_TRUE_MESSAGE(number < 1000, all.c_str());
    }
    // It never claims to mist while the relay is off.
    if (!facts.outputs.mister)
        for (const char* claim : {"Misting and", "Dry, misting", "Very dry, misting", "Topping up",
                                  "Testing the water", "Misting without", "This mist lasts"})
            TEST_ASSERT_FALSE_MESSAGE(has(all, claim), all.c_str());
}
}  // namespace

TEST(test_explain_text_never_overflows_nor_splits_a_character)
{
    for (uint32_t size = 0; size <= 12; ++size)
    {
        char buffer[16];
        std::memset(buffer, '#', sizeof(buffer));
        Explain::Text text(buffer, size);
        text.add(
            "36 \xC2\xB0"
            "C inside");
        text.add("more");
        for (uint32_t i = size; i < sizeof(buffer); ++i) TEST_ASSERT_EQUAL_CHAR('#', buffer[i]);
        TEST_ASSERT_TRUE(text.truncated());
        if (size == 0) continue;
        const std::string kept = buffer;
        TEST_ASSERT_TRUE(kept.size() < size);
        TEST_ASSERT_TRUE(kept.empty() || static_cast<uint8_t>(kept.back()) != 0xC2);
    }
}

TEST(test_explain_status_is_cut_to_small_buffers)
{
    Rig rig;
    char say[8], why[20], next[1], fans[5], mister[3];
    Explain::Status status{Explain::Text(say), Explain::Text(why), Explain::Text(next),
                           Explain::Text(fans), Explain::Text(mister)};
    Explain::status(rig.facts(), status);
    TEST_ASSERT_TRUE(status.say.truncated() && status.why.truncated());
    TEST_ASSERT_TRUE(std::strlen(say) < sizeof(say) && std::strlen(why) < sizeof(why));
    TEST_ASSERT_EQUAL_STRING("", next);
}

TEST(test_explain_the_mist_is_settling)
{
    Rig rig;
    rig.to(100);  // past the boot rest and the 10 s mist
    const Said said = rig.said();
    TEST_ASSERT_EQUAL_STRING("Letting the mist settle", said.say.c_str());
    assertHas(said.why,
              "Humidity is 87%, just under the 90% target. It misted for 10 sec, 1 min ago.");
    assertHas(said.why, "The sensor is slow, so it waits 3 min before deciding again.");
    assertHas(said.next, "Next check in 2 min.");
    check(rig.facts());
}

TEST(test_explain_uses_the_clock_when_it_is_known)
{
    Rig rig;
    rig.to(100);
    rig.clockS = 14 * 3600 + 23 * 60 + 20;
    const Said said = rig.said();
    assertHas(said.why, "It misted for 10 sec, at 14:22.");
    assertHas(said.next, "Next check at 14:26.");
    assertHas(said.fans, "Fresh air at ");
    rig.clockS = 23 * 3600 + 59 * 60;
    assertHas(rig.said().next, "Next check at 00:0");
}

TEST(test_explain_never_claims_to_mist_while_the_guard_holds_it_back)
{
    Rig rig(680);
    const Said said = rig.said();
    TEST_ASSERT_EQUAL_STRING("Waiting for the mister to rest", said.say.c_str());
    assertHas(said.why, "the box has only just started");
    assertHas(said.mister, "Resting, then 60 sec of mist");
    check(rig.facts());
}

TEST(test_explain_very_dry_with_fresh_air_on_hold)
{
    Rig rig(680);
    rig.to(40);
    const Said said = rig.said();
    TEST_ASSERT_EQUAL_STRING("Very dry, misting hard", said.say.c_str());
    assertHas(said.why, "Humidity is 68%, far below the 90% target.");
    assertHas(said.why, "This mist lasts 60 sec, with ");
    check(rig.facts());
    rig.to(2000);
    const Said later = rig.said();
    assertHas(later.why, "waits until humidity is 85%");
    assertHas(later.fans, "On hold until humidity is 85%");
    assertHas(later.next, "Fresh air in ");
    assertHas(later.next, "at the latest.");
    check(rig.facts());
}

TEST(test_explain_above_the_sensor_range)
{
    Rig rig(940);
    rig.to(10);
    const Said said = rig.said();
    TEST_ASSERT_EQUAL_STRING("All good, nothing to do", said.say.c_str());
    assertHas(said.why, "Humidity is above 90%, more than the sensor can measure precisely.");
    assertHas(said.next, "Next: fresh air for 1 min in 30 min.");
    assertHas(said.mister, "Not needed");
    check(rig.facts());
}

TEST(test_explain_an_empty_tank)
{
    Rig rig(760);
    rig.to(1200);
    TEST_ASSERT_TRUE(rig.control.decision().tankSuspected);
    const Said said = rig.said();
    TEST_ASSERT_EQUAL_STRING("Misting is paused", said.say.c_str());
    assertHas(said.why, "did not raise it, so the water tank is probably empty.");
    assertHas(said.next, "It tries one mist in ");
    check(rig.facts());
}

TEST(test_explain_the_sensor_dropping_and_failing)
{
    Rig rig(950);
    rig.to(50);
    rig.real.fail();
    rig.to(60);
    TEST_ASSERT_EQUAL_STRING("Waiting for the sensor", rig.said().say.c_str());
    check(rig.facts());
    rig.to(300);
    const Said said = rig.said();
    TEST_ASSERT_EQUAL_STRING("The sensor has failed", said.say.c_str());
    assertHas(said.next, "Next mist in ");
    check(rig.facts());
}

TEST(test_explain_cooling_and_misting)
{
    Rig rig(870);
    rig.real.set(360, 870);
    rig.to(35);
    const Said said = rig.said();
    TEST_ASSERT_EQUAL_STRING("Topping up the humidity and cooling", said.say.c_str());
    assertHas(said.why, "cooling the box at the same time");
    check(rig.facts());
    rig.to(100);
    assertHas(rig.said().why,
              "It is 36 \xC2\xB0"
              "C inside");
    assertHas(rig.said().why,
              "down to 34 \xC2\xB0"
              "C");
    check(rig.facts());
}

TEST(test_explain_switched_by_hand)
{
    Rig rig(950);
    rig.control.misterOverride.start(0, true, 600000);
    rig.to(5);
    Said said = rig.said();
    TEST_ASSERT_EQUAL_STRING("You switched the mister on", said.say.c_str());
    assertHas(said.why, "resting first");
    assertHas(said.next, "goes back to automatic in 10 min.");
    check(rig.facts());
    rig.control.fansOverride.start(rig.ms, false, 300000);
    rig.to(40);
    said = rig.said();
    TEST_ASSERT_EQUAL_STRING("You switched the mister on and the fans off", said.say.c_str());
    assertHas(said.fans, "Off by hand for ");
    check(rig.facts());

    Rig console(950);
    console.to(40);
    console.control.mister.start(console.ms, 30000);
    console.to(41);
    TEST_ASSERT_EQUAL_STRING("You switched the mister on", console.said().say.c_str());
    check(console.facts());
}

TEST(test_explain_waiting_and_no_grow)
{
    FakeSensor real(kRange);
    Control control(real, kRange);
    control.grow = true;
    control.update(0);
    TEST_ASSERT_EQUAL_STRING("Waiting for the first reading",
                             explain(Console::detail::facts(control)).say.c_str());
    check(Console::detail::facts(control));
    Rig rig(800, false);
    TEST_ASSERT_EQUAL_STRING("No grow in progress", rig.said().say.c_str());
    check(rig.facts());
}

TEST(test_explain_every_reason_has_a_text)
{
    for (uint8_t fan = 0; fan <= static_cast<uint8_t>(FanReason::FreshAir); ++fan)
        for (uint8_t mist = 0; mist <= static_cast<uint8_t>(MisterReason::Dropout); ++mist)
            for (uint8_t hold = 0; hold <= static_cast<uint8_t>(FreshHold::Dropout); ++hold)
                for (uint8_t sensor = 0; sensor <= static_cast<uint8_t>(SensorPhase::Gone);
                     ++sensor)
                    for (uint8_t band = 0; band <= static_cast<uint8_t>(Band::Emergency); ++band)
                    {
                        Facts f;
                        f.sensor = kRange;
                        f.decision.fanReason = static_cast<FanReason>(fan);
                        f.decision.misterReason = static_cast<MisterReason>(mist);
                        f.decision.freshHold = static_cast<FreshHold>(hold);
                        f.decision.sensor = static_cast<SensorPhase>(sensor);
                        f.decision.band = static_cast<Band>(band);
                        const Said said = explain(f);
                        TEST_ASSERT_FALSE_MESSAGE(said.truncated, said.all().c_str());
                        TEST_ASSERT_FALSE_MESSAGE(said.say.empty(), said.all().c_str());
                        TEST_ASSERT_FALSE_MESSAGE(said.fans.empty(), said.all().c_str());
                        TEST_ASSERT_FALSE_MESSAGE(said.mister.empty(), said.all().c_str());
                    }
}

TEST(test_explain_whatever_the_controller_does)
{
    std::mt19937 random(7);
    const auto pick = [&](uint32_t n) { return static_cast<uint32_t>(random() % n); };
    for (uint32_t run = 0; run < 60; ++run)
    {
        Rig rig(static_cast<uint16_t>(500 + pick(500)), pick(8) != 0);
        rig.clockS = pick(2) != 0 ? Explain::kNoClock : static_cast<int32_t>(pick(86400));
        for (uint32_t event = 0; event < 80; ++event)
        {
            switch (pick(12))
            {
                case 0:
                case 1:
                case 2:
                    rig.real.set(static_cast<int16_t>(150 + pick(260)),
                                 static_cast<uint16_t>(pick(1001)));
                    break;
                case 3:
                    rig.real.fail();
                    break;
                case 4:
                    rig.control.fansOverride.start(rig.ms, pick(2) != 0, 1000 * (1 + pick(14400)));
                    break;
                case 5:
                    rig.control.misterOverride.start(rig.ms, pick(2) != 0, 1000 * (1 + pick(900)));
                    break;
                case 6:
                    rig.control.fans.start(rig.ms, 1000 * (1 + pick(60)));
                    break;
                case 7:
                    rig.control.mister.start(rig.ms, 1000 * (1 + pick(120)));
                    break;
                case 8:
                {
                    const SettingDef& def = kSettings[pick(sizeof(kSettings) / sizeof(*kSettings))];
                    rig.control.settings.*def.field =
                        def.min + static_cast<int32_t>(pick(2)) * (def.max - def.min);
                    break;
                }
                case 9:
                    rig.control.grow = pick(3) != 0;
                    break;
                default:
                    break;
            }
            const uint32_t seconds = pick(3) == 0 ? pick(4000) : pick(60);
            for (uint32_t s = 0; s <= seconds; s += 1 + pick(20))
            {
                rig.ms += 1000;
                rig.control.update(rig.ms);
                if (pick(10) == 0) check(rig.facts());
            }
            check(rig.facts());
        }
    }
}

TEST(test_explain_a_dry_box_is_not_promised_fresh_air_after_the_mist)
{
    Rig rig(950);
    rig.to(1795);
    rig.real.set(230, 800);
    rig.to(1805);
    TEST_ASSERT_TRUE(rig.control.decision().freshHold == FreshHold::Pulse);
    assertHas(rig.said().why, "waits until humidity is 85%");
    assertHas(rig.said().fans, "On hold until humidity is 85%");
    check(rig.facts());
}

TEST(test_explain_mentions_the_empty_tank_while_cooling)
{
    Rig rig(700);
    rig.to(1200);
    rig.real.set(400, 700);
    rig.to(1210);
    const Said said = rig.said();
    TEST_ASSERT_EQUAL_STRING("Cooling the box", said.say.c_str());
    assertHas(said.why, "misting is paused");
    assertHas(said.next, "It tries one mist");
    TEST_ASSERT_FALSE(has(said.next, "can still happen"));
    check(rig.facts());
}

TEST(test_explain_blind_misting_is_announced_while_the_sensor_is_gone)
{
    Rig rig(950);
    rig.real.fail();
    for (uint32_t s = 2; s < 3000; ++s)
    {
        rig.to(s);
        if (rig.control.decision().fanReason == FanReason::Spread) break;
    }
    TEST_ASSERT_TRUE(rig.control.decision().fanReason == FanReason::Spread);
    assertHas(rig.said().next, "Next mist in ");
    check(rig.facts());
}

TEST(test_explain_a_sensor_back_during_a_blind_pulse_has_not_failed)
{
    Rig rig(950);
    rig.real.fail();
    for (uint32_t s = 2; s < 3000 && !rig.control.outputs().mister; ++s) rig.to(s);
    rig.real.set(230, 870);
    rig.to(rig.ms / 1000 + 1);
    TEST_ASSERT_TRUE(rig.control.decision().misterReason == MisterReason::FallbackPulse);
    TEST_ASSERT_FALSE(has(rig.said().why, "failed"));
    assertHas(rig.said().say, "Topping up");
    check(rig.facts());
}

TEST(test_explain_a_console_request_the_guard_holds_back_is_mentioned)
{
    Rig rig(950);
    rig.control.mister.start(0, 120000);
    rig.to(5);
    TEST_ASSERT_EQUAL_STRING("You switched the mister on", rig.said().say.c_str());
    assertHas(rig.said().why, "resting first");
    check(rig.facts());
}

TEST(test_explain_a_console_request_over_an_off_override_gets_no_override_time)
{
    Rig rig(950);
    rig.to(10);
    rig.control.fansOverride.start(rig.ms, false, 600000);
    rig.control.fans.start(rig.ms, 30000);
    rig.to(15);
    const Said said = rig.said();
    TEST_ASSERT_EQUAL_STRING("You switched the fans on", said.say.c_str());
    TEST_ASSERT_EQUAL_STRING("On by hand", said.fans.c_str());
    TEST_ASSERT_EQUAL_STRING("It stops by itself when the chosen time is up.", said.next.c_str());
}

TEST(test_explain_a_forced_run_still_follows_the_mist_in_a_dry_box)
{
    Facts f;
    f.sensor = kRange;
    f.decision.sensor = SensorPhase::Ok;
    f.decision.band = Band::Dry;
    f.decision.humidityTenths = 800;
    f.decision.targetTenths = 900;
    f.decision.fanReason = FanReason::Idle;
    f.decision.misterReason = MisterReason::Pulse;
    f.decision.freshHold = FreshHold::Pulse;
    f.decision.freshForced = true;
    f.outputs.mister = true;
    assertHas(explain(f).why, "follows this mist");
    TEST_ASSERT_EQUAL_STRING("Fresh air after this mist", explain(f).fans.c_str());
}

// The rules

namespace
{
std::string section(const Facts& facts, uint32_t index)
{
    std::string text;
    Explain::rules(facts, index,
                   [&](const Explain::Rule& rule)
                   {
                       const std::string item = rule.text;
                       TEST_ASSERT_FALSE(item.empty());
                       TEST_ASSERT_TRUE_MESSAGE(item.size() < Explain::kRuleSize - 1, rule.text);
                       TEST_ASSERT_FALSE_MESSAGE(has(item, "\"") || has(item, "\\"), rule.text);
                       text += item;
                       if (rule.kind == Explain::RuleKind::Band)
                           text += std::string(" = ") + rule.name + ", " + rule.action +
                                   (rule.now ? " (now)" : "");
                       text += "\n";
                   });
    return text;
}

std::string allRules(const Facts& facts)
{
    std::string text;
    for (uint32_t i = 0; i < Explain::kRuleSections; ++i)
    {
        const std::string part = section(facts, i);
        TEST_ASSERT_FALSE(part.empty());
        text += part;
    }
    return text;
}
}  // namespace

TEST(test_explain_the_rules_at_the_defaults)
{
    Facts facts;
    facts.sensor = kRange;
    facts.decision.band = Band::TopUp;
    const std::string text = allRules(facts);
    for (const char* part :
         {"90% or more = Fine, No mist\n", "85 to 90% = Slightly dry, 10 sec (now)\n",
          "75 to 85% = Dry, 20 sec\n", "Under 75% = Very dry, 60 sec\n",
          "After every mist it waits 3 min.", "If 5 mists, or 2 min of misting in total",
          "one mist every hour.", "Fresh air runs for 1 min every 30 min", "After 2 hours",
          "For 5 sec, starting 5 sec after each mist",
          "Above 35 \xC2\xB0"
          "C",
          "would be 10 sec every 10 min", "more than 60 sec in one go", "at least 30 sec", "1/30",
          "for up to 4 hours", "Fans and mister stay off"})
        assertHas(text, part);
}

TEST(test_explain_the_rules_follow_the_settings)
{
    Facts facts;
    facts.sensor = kRange;
    facts.settings.target = 875;
    facts.settings.dryBelow = 825;
    facts.settings.dryPulse = 45;
    facts.settings.settle = 90;
    facts.settings.spread = 0;
    facts.settings.cooling = 0;
    facts.settings.freshInterval = 3660;
    const std::string text = allRules(facts);
    for (const char* part : {"87.5% or more", "82.5 to 87.5%", "Dry, 45 sec", "waits 1 min 30 sec",
                             "every 1 hour 1 min"})
        assertHas(text, part);
    TEST_ASSERT_FALSE(has(text, "after each mist"));
    TEST_ASSERT_FALSE(has(text, "Above "));
    TEST_ASSERT_FALSE(has(text, "(now)"));
}

TEST(test_explain_the_console_replies_fit_whatever_the_settings)
{
    for (const bool high : {false, true})
    {
        Rig rig(760);
        for (const SettingDef& def : kSettings)
            rig.control.settings.*def.field = high ? def.max : def.min;
        rig.to(3000);
        const Console::DeviceInfo info{"v1", "power-on", 1, "none"};
        for (const char* line : {"#999999999 explain", "#999999999 rules", "#999999999 rules 1",
                                 "#999999999 rules 2", "#999999999 rules 3", "#999999999 rules 4",
                                 "#999999999 rules 5", "#999999999 rules 6", "#999999999 rules 7"})
        {
            char out[Console::kReplySize];
            Console::handle(line, rig.ms, rig.control, info, out, sizeof(out));
            assertHas(out, "{\"ok\":true");
            TEST_ASSERT_EQUAL_CHAR('}', out[std::strlen(out) - 1]);
        }
    }
}

TEST(test_explain_the_console_verbs_reject_what_they_do_not_know)
{
    Rig rig;
    const Console::DeviceInfo info{"v1", "power-on", 1, "none"};
    for (const char* line : {"explain now", "rules 0", "rules 8", "rules x", "rules 1 2"})
    {
        char out[Console::kReplySize];
        Console::handle(line, rig.ms, rig.control, info, out, sizeof(out));
        assertHas(out, "{\"ok\":false");
    }
}

TEST(test_explain_mentions_a_temperature_alert)
{
    Facts facts;
    facts.tooCold = true;
    facts.decision.sensor = SensorPhase::Ok;
    facts.decision.temperatureTenths = 230;
    facts.settings.coldLimit = 240;
    assertHas(explain(facts).why,
              "It is colder than the 24 \xC2\xB0"
              "C limit.");
}

TEST(test_explain_a_failed_sensor_says_how_much_it_mists_and_why)
{
    for (const bool learned : {false, true})
    {
        Rig rig(950);
        if (learned) TEST_ASSERT_TRUE(rig.control.learner.restore(900, 86400));
        rig.real.fail();
        rig.to(400);
        const Said said = rig.said();
        assertHas(said.why,
                  learned
                      ? "10 sec every 16 min, as much as it misted in its last day with a sensor."
                      : "10 sec every 10 min, on a fixed timer.");
        check(rig.facts());
        std::string rules;
        Explain::rules(rig.facts(), 3, [&](const Explain::Rule& r) { rules += r.text; });
        assertHas(rules, learned ? "would be 10 sec every 16 min, as much as it misted in its last "
                                   "day with a sensor."
                                 : "would be 10 sec every 10 min, on a fixed timer.");
    }
    Rig rig(950);
    TEST_ASSERT_TRUE(rig.control.learner.restore(0, 8 * 3600));
    rig.real.fail();
    rig.to(400);
    assertHas(rig.said().why,
              "10 sec every 1 hour, the least it allows itself, though it misted less in its last "
              "8 hours with a sensor.");
    check(rig.facts());
}

TEST(test_explain_the_fast_clock_note_is_one_sentence_among_the_others)
{
    Rig rig;
    for (const uint32_t second : {5U, 35U, 100U})
    {
        rig.to(second);
        Facts facts = rig.facts();
        facts.fast = true;
        assertHas(explain(facts).why, "nothing is saved. ");
        check(facts);
    }
}
