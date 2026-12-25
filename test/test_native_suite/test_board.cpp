#include <unity.h>

#define TEST_SUITE_NAME "test_board"
#include "../support/registry.h"
#include "board.h"

TEST(test_relay_off_is_the_opposite_level_of_on)
{
    TEST_ASSERT_EQUAL_UINT8(Board::kRelayOnLevel, Board::relayLevel(true));
    TEST_ASSERT_NOT_EQUAL(Board::relayLevel(true), Board::relayLevel(false));
    TEST_ASSERT_TRUE(Board::relayLevel(false) <= 1);
}

TEST(test_pins_are_as_wired)
{
    TEST_ASSERT_EQUAL_UINT8(4, Board::kDhtDataPin);
    TEST_ASSERT_EQUAL_UINT8(5, Board::kFansRelayPin);
    TEST_ASSERT_EQUAL_UINT8(6, Board::kMisterRelayPin);
}
