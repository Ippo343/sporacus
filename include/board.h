#pragma once

// Wiring of the ESP32-S3-Zero.

#include <cstdint>
#ifdef ARDUINO
#include <esp32-hal-rgb-led.h>
#endif

namespace Board
{
constexpr uint8_t kDhtDataPin = 4;
constexpr uint8_t kFansRelayPin = 5;
constexpr uint8_t kMisterRelayPin = 6;
#ifdef ARDUINO
// The onboard WS2812. To check on the bench: the core's variant for this board says the order is
// RGB, unlike the usual GRB. If a fault shows green, it is the other one.
constexpr uint8_t kRgbPin = 21;
constexpr rgb_led_color_order_t kRgbOrder = LED_COLOR_ORDER_RGB;
#endif

// THE POLARITY IS UNKNOWN until the bench test (PLAN.md, open points). This is the level that
// switches a relay ON: 0 = active-low, 1 = active-high. Flipping it here flips everything.
constexpr uint8_t kRelayOnLevel = 0;

constexpr uint8_t relayLevel(bool on) { return on ? kRelayOnLevel : kRelayOnLevel ^ 1; }
}  // namespace Board
