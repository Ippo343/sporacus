#include <unity.h>

#define TEST_SUITE_NAME "test_status_light"
#include "../support/registry.h"
#include "dht11-decoder.h"
#include "fake-sensor.h"
#include "status-light.h"

using StatusLight::colour;
using StatusLight::state;

namespace
{
struct Rig
{
    FakeSensor real{Dht11Decoder::kTrustedRange};
    Control control{real, Dht11Decoder::kTrustedRange};
    uint32_t ms = 0;

    Rig() { real.set(270, 900); }
    void run(uint32_t seconds)
    {
        for (uint32_t i = 0; i < seconds; ++i) control.update(ms += 1000);
    }
};

bool lit(Light light, uint32_t ms, int32_t brightness = 30)
{
    return !(colour(light, ms, brightness) == Rgb{});
}
}  // namespace

TEST(test_light_the_topmost_state_wins)
{
    Rig rig;
    rig.run(5);
    TEST_ASSERT_TRUE(state(rig.control, false) == Light::NoGrow);
    rig.control.fansOverride.start(rig.ms, true, 600000);
    rig.run(30);
    TEST_ASSERT_TRUE(state(rig.control, false) == Light::Fans);
    rig.control.misterOverride.start(rig.ms, true, 20000);
    rig.run(5);
    TEST_ASSERT_TRUE(rig.control.outputs().mister);
    TEST_ASSERT_TRUE(state(rig.control, false) == Light::Misting);
    TEST_ASSERT_TRUE(state(rig.control, true) == Light::AccessPoint);
    rig.control.alerts.startTest(Fault::TooHot, 60000);
    TEST_ASSERT_TRUE(state(rig.control, true) == Light::Attention);
    rig.control.alerts.stopTest();
    rig.control.alerts.startTest(Fault::CrashLoop, 60000);
    TEST_ASSERT_TRUE(state(rig.control, true) == Light::Fault);
    rig.control.previewLight = Light::Good;
    rig.control.lightPreview.start(rig.ms, 5000);
    TEST_ASSERT_TRUE(state(rig.control, true) == Light::Good);
    rig.run(6);
    TEST_ASSERT_TRUE(state(rig.control, true) == Light::Fault);
}

TEST(test_light_patterns_follow_the_design)
{
    TEST_ASSERT_TRUE(lit(Light::Fault, 499));
    TEST_ASSERT_FALSE(lit(Light::Fault, 500));
    for (const uint32_t on : {0U, 179U, 360U, 539U}) TEST_ASSERT_TRUE(lit(Light::Attention, on));
    for (const uint32_t off : {180U, 359U, 540U, 2999U})
        TEST_ASSERT_FALSE(lit(Light::Attention, off));
    TEST_ASSERT_TRUE(lit(Light::NoGrow, 199));
    TEST_ASSERT_FALSE(lit(Light::NoGrow, 200));
    for (uint32_t ms = 0; ms < 4000; ms += 100) TEST_ASSERT_TRUE(lit(Light::Good, ms, 1));
    TEST_ASSERT_TRUE(colour(Light::Good, 2000, 100).g > colour(Light::Good, 0, 100).g);
}

TEST(test_light_brightness_zero_still_shows_red_and_amber)
{
    TEST_ASSERT_FALSE(lit(Light::Good, 2000, 0));
    TEST_ASSERT_FALSE(lit(Light::Misting, 1500, 0));
    TEST_ASSERT_TRUE(lit(Light::Fault, 0, 0));
    TEST_ASSERT_TRUE(lit(Light::Attention, 0, 0));
    TEST_ASSERT_TRUE(colour(Light::Fault, 0, 0).r < colour(Light::Fault, 0, 30).r);
    TEST_ASSERT_TRUE(colour(Light::Fault, 0, 30).r < 80);  // dim by default
}
