// The short, deterministic form of the long random run (tools/simulator/soak.cpp).

#include <unity.h>

#define TEST_SUITE_NAME "test_soak"
#include "../support/registry.h"
#include "../support/soak.h"

TEST(test_soak_weeks_of_faults_and_power_cuts_break_nothing)
{
    for (const uint32_t seed : {1U})
    {
        const auto run = std::make_unique<Soak::Run>(seed);
        const std::string error = run->run(10 * Soak::kDay);
        TEST_ASSERT_TRUE_MESSAGE(error.empty(), error.c_str());
        const Soak::Totals& t = run->totals;
        // Or the run has stopped reaching what it is for.
        TEST_ASSERT_TRUE(t.cuts > 50 && t.cutsInWrite > 25 && t.calms > 1 && t.reports > 0 &&
                         t.edits > 0);
    }
}
