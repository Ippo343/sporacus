#include <unity.h>

#define TEST_SUITE_NAME "test_history_recorder"
#include <vector>

#include "../support/registry.h"
#include "history-recorder.h"

namespace
{
struct Closed
{
    Tier tier;
    uint32_t startS;
    Sample sample;
};

struct Rig
{
    HistoryRecorder recorder;
    std::vector<Closed> closed;
    SensorReading reading;
    bool injected = false;
    bool fans = false;
    bool mister = false;
    uint64_t now = 0;

    void tick()
    {
        recorder.update(now, reading, injected, fans, mister,
                        [this](Tier tier, uint32_t startS, const Sample& sample)
                        { closed.push_back({tier, startS, sample}); });
    }
    void read(int16_t temperature, uint16_t humidity)
    {
        reading = {SensorState::Ok, HumidityRange::Within, temperature, humidity,
                   static_cast<uint32_t>(now)};
    }
    // Ticks every 100 ms up to `toMs`.
    void run(uint64_t toMs)
    {
        while (now < toMs)
        {
            now += 100;
            tick();
        }
    }
    std::vector<Closed> of(Tier tier) const
    {
        std::vector<Closed> out;
        for (const Closed& c : closed)
            if (c.tier == tier) out.push_back(c);
        return out;
    }
};
}  // namespace

TEST(test_averages_and_extremes_of_each_tier_come_from_the_readings)
{
    Rig rig;
    rig.tick();
    // One reading a second: temperature counts up, so every tier's figures are known.
    for (int16_t i = 0; i <= 600; ++i)
    {
        rig.now = static_cast<uint64_t>(i) * 1000;
        rig.read(i, 800);
        rig.tick();
    }
    const Sample fine = rig.of(Tier::Fine)[1].sample;
    TEST_ASSERT_EQUAL_INT16(7, fine.temperature);
    const Sample medium = rig.of(Tier::Medium)[1].sample;
    TEST_ASSERT_EQUAL_INT16(90, medium.temperature);  // 60..119, rounded up
    const Sample coarse = rig.of(Tier::Coarse)[0].sample;
    TEST_ASSERT_EQUAL_INT16(0, coarse.temperatureMin);
    TEST_ASSERT_EQUAL_INT16(300, coarse.temperature);
    TEST_ASSERT_EQUAL_INT16(599, coarse.temperatureMax);
    TEST_ASSERT_EQUAL_UINT16(800, coarse.humidityMin);
}

TEST(test_run_times_are_split_at_the_boundary)
{
    Rig rig;
    rig.tick();
    rig.run(3000);
    rig.mister = true;
    rig.fans = true;
    rig.tick();
    rig.run(7000);
    rig.mister = false;
    rig.tick();
    rig.run(10000);
    const std::vector<Closed> fine = rig.of(Tier::Fine);
    TEST_ASSERT_EQUAL_UINT32(2, fine.size());
    TEST_ASSERT_EQUAL_UINT16(2, fine[0].sample.misterS);
    TEST_ASSERT_EQUAL_UINT16(2, fine[1].sample.misterS);
    TEST_ASSERT_EQUAL_UINT16(5, fine[1].sample.fansS);
}

TEST(test_no_reading_is_never_the_old_value)
{
    Rig rig;
    rig.tick();
    rig.run(1000);
    rig.read(200, 900);
    rig.tick();
    rig.run(12000);  // still Ok, but nothing new
    rig.reading.state = SensorState::Failed;
    rig.run(15000);
    const std::vector<Closed> fine = rig.of(Tier::Fine);
    TEST_ASSERT_TRUE(fine[0].sample.valid);
    TEST_ASSERT_FALSE(fine[1].sample.valid);
    TEST_ASSERT_FALSE(fine[2].sample.valid);
    TEST_ASSERT_EQUAL_INT16(0, fine[1].sample.temperature);
}

TEST(test_a_sensor_failing_in_the_middle_leaves_the_good_readings)
{
    Rig rig;
    rig.tick();
    rig.run(10000);
    rig.read(200, 900);
    rig.tick();
    rig.reading.state = SensorState::Failed;
    rig.run(30000);
    rig.read(220, 950);
    rig.reading.range = HumidityRange::Above;
    rig.tick();
    rig.run(60000);
    const Sample medium = rig.of(Tier::Medium)[0].sample;
    TEST_ASSERT_TRUE(medium.valid && medium.above && !medium.below);
    TEST_ASSERT_EQUAL_INT16(210, medium.temperature);
}

TEST(test_a_period_with_anything_injected_is_no_reading)
{
    Rig rig;
    rig.tick();
    rig.run(61000);
    rig.read(200, 900);
    rig.mister = true;
    rig.tick();
    rig.injected = true;
    rig.run(62000);
    rig.injected = false;
    rig.tick();
    rig.run(119000);
    rig.read(200, 900);
    rig.tick();
    rig.run(180000);
    const Sample minute = rig.of(Tier::Medium)[1].sample;
    TEST_ASSERT_FALSE(minute.valid);
    TEST_ASSERT_EQUAL_UINT16(59, minute.misterS);  // the relay did run
    TEST_ASSERT_FALSE(rig.of(Tier::Fine)[12].sample.valid);
}

TEST(test_an_injection_that_ends_after_a_boundary_taints_both_sides)
{
    Rig rig;
    rig.tick();
    rig.injected = true;
    rig.run(4900);
    rig.injected = false;
    rig.now = 5100;
    rig.read(200, 900);
    rig.tick();
    rig.run(10000);
    TEST_ASSERT_FALSE(rig.of(Tier::Fine)[1].sample.valid);
}

TEST(test_partial_first_period_and_a_restart)
{
    Rig rig;
    rig.now = 3000;
    rig.tick();
    rig.run(4000);
    rig.read(200, 900);
    rig.tick();
    rig.run(5000);
    TEST_ASSERT_EQUAL_UINT32(0, rig.of(Tier::Fine)[0].startS);
    TEST_ASSERT_TRUE(rig.of(Tier::Fine)[0].sample.valid);

    Rig rebooted;  // nothing carries over, periods count from the new uptime
    rebooted.tick();
    rebooted.run(5000);
    TEST_ASSERT_EQUAL_UINT32(0, rebooted.of(Tier::Fine)[0].startS);
    TEST_ASSERT_FALSE(rebooted.of(Tier::Fine)[0].sample.valid);
}

TEST(test_skipped_periods_are_left_out)
{
    Rig rig;
    rig.tick();
    rig.fans = true;
    rig.tick();
    rig.now = 22000;
    rig.tick();
    rig.run(25000);
    const std::vector<Closed> fine = rig.of(Tier::Fine);
    TEST_ASSERT_EQUAL_UINT32(2, fine.size());
    TEST_ASSERT_EQUAL_UINT32(20, fine[1].startS);
    TEST_ASSERT_EQUAL_UINT16(3, fine[1].sample.fansS);
}

TEST(test_readings_across_the_millis_wrap)
{
    Rig rig;
    rig.now = (1ULL << 32) - 2000;
    rig.tick();
    rig.run((1ULL << 32) + 100);
    rig.read(200, 900);
    rig.tick();
    rig.run((1ULL << 32) + 6000);
    bool valid = false;
    for (const Closed& c : rig.of(Tier::Fine)) valid = valid || c.sample.valid;
    TEST_ASSERT_TRUE(valid);
    TEST_ASSERT_TRUE(rig.of(Tier::Fine).back().startS >= 4294965);
}
