#pragma once

// Wiring of the ESP32-S3-Zero.

#include <cstdint>

namespace Board
{
constexpr uint8_t kDhtDataPin = 4;
constexpr uint8_t kFansRelayPin = 5;
constexpr uint8_t kMisterRelayPin = 6;

// THE POLARITY IS UNKNOWN until the bench test (PLAN.md, open points). This is the level that
// switches a relay ON: 0 = active-low, 1 = active-high. Flipping it here flips everything.
constexpr uint8_t kRelayOnLevel = 0;

constexpr uint8_t relayLevel(bool on) { return on ? kRelayOnLevel : kRelayOnLevel ^ 1; }
}  // namespace Board
