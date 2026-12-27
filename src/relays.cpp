#include "relays.h"

#include <Arduino.h>
#include <driver/gpio.h>

namespace
{
struct Gpio
{
    // digitalWrite() ignores a pin that has no mode yet, so go to the driver.
    static void latch(uint8_t pin, uint8_t level)
    {
        gpio_set_level(static_cast<gpio_num_t>(pin), level);
    }
    static void output(uint8_t pin) { pinMode(pin, OUTPUT); }
    static void write(uint8_t pin, uint8_t level) { digitalWrite(pin, level); }
};

RelayPins<Gpio> sPins;
}  // namespace

void Relays::begin(const Wiring& wiring) { sPins.begin(wiring); }

void Relays::write(const GuardResult& allowed) { sPins.write(allowed.fans, allowed.mister); }
