#include "relays.h"

#include <Arduino.h>
#include <driver/gpio.h>

#include "board.h"

namespace
{
void startOff(uint8_t pin)
{
    // Latch the level while the pin is still an input. digitalWrite() ignores a pin that has no
    // mode yet, so go to the driver.
    gpio_set_level(static_cast<gpio_num_t>(pin), Board::relayLevel(false));
    pinMode(pin, OUTPUT);
}
}  // namespace

void Relays::begin()
{
    startOff(Board::kFansRelayPin);
    startOff(Board::kMisterRelayPin);
}

void Relays::write(const GuardResult& allowed)
{
    digitalWrite(Board::kFansRelayPin, Board::relayLevel(allowed.fans));
    digitalWrite(Board::kMisterRelayPin, Board::relayLevel(allowed.mister));
}
