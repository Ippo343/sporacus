#pragma once

// History on the device: the loop aggregates and queues, a low-priority task does the flash work.
// Nothing here waits.
//
// A flash write or erase stops code running from flash on both cores, for up to 400 ms for a 4 KB
// sector erase (tSE maximum, Winbond W25Q32JW datasheet, AC characteristics; Espressif publishes
// no figure for the in-package part). The DHT11's edge interrupt is not in IRAM
// (CONFIG_ARDUINO_ISR_IRAM is off), so a capture meanwhile would fail; flash work therefore only
// starts in the quiet time after a read, which window() announces. The loop and task watchdogs
// allow 5 s, the tick that feeds the interrupt watchdog stays in IRAM, and the OutputGuard's 60 s
// mister limit is at worst 0.4 s late, against its 120 s ceiling.

#include <cstdint>

#include "control.h"
#include "history-port.h"

namespace HistoryTask
{
// How long a window() must still be quiet for.
constexpr uint32_t kWindowMs = 1000;

// In setup(). Without a sound partition there is no history, and everything else goes on.
void begin(uint8_t resetReason);
// Every loop, after the outputs are written.
void update(uint64_t uptimeMs, const Control& control);
// Every loop: whether the sensor will not be read for kWindowMs.
void window(bool quiet);
// For the clock source to come. False if it could not be queued.
bool clockKnown(uint32_t unixS);
// For the console, and for finishing a grow: clear(), then wait until not working().
HistoryPort& port();
// One log line.
void printStatus();
}  // namespace HistoryTask
