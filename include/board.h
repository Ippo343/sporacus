#pragma once

// What is fixed on the ESP32-S3-Zero. The rest of the wiring is a saved setting (wiring.h).

#ifdef ARDUINO
#include <esp32-hal-rgb-led.h>

#include <cstdint>

namespace Board
{
// The onboard WS2812. To check on the bench: the core's variant for this board says the order is
// RGB, unlike the usual GRB. If a fault shows green, it is the other one.
constexpr uint8_t kRgbPin = 21;
constexpr rgb_led_color_order_t kRgbOrder = LED_COLOR_ORDER_RGB;
}  // namespace Board
#endif
