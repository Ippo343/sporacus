#include "led.h"

#include <Arduino.h>

#include "board.h"
#include "status-light.h"

namespace
{
constexpr uint32_t kFrameMs = 40;

Rgb shown;
uint32_t frameMs = 0;

void write(const Rgb& c)
{
    rgbLedWriteOrdered(Board::kRgbPin, Board::kRgbOrder, c.r, c.g, c.b);
    shown = c;
}
}  // namespace

// The LED keeps its colour over a restart.
void Led::begin() { write({}); }

void Led::update(uint32_t nowMs, const Control& control, bool accessPoint, bool quiet)
{
    if (!quiet || nowMs - frameMs < kFrameMs) return;
    frameMs = nowMs;
    const Rgb colour = StatusLight::colour(StatusLight::state(control, accessPoint), nowMs,
                                           control.settings.light);
    if (!(colour == shown)) write(colour);
}
