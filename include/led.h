#pragma once

// The status light on the board's RGB LED.

#include <cstdint>

#include "control.h"

namespace Led
{
void begin();
// Every loop. quiet: the sensor is not being read, so writing can't disturb it.
void update(uint32_t nowMs, const Control& control, bool accessPoint, bool quiet);
}  // namespace Led
