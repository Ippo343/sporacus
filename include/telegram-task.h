#pragma once

// The device half of Telegram. A task of its own does the blocking part, one job at a time, on one
// TLS connection; the loop hands jobs over and takes results back without waiting. Only the loop
// touches the core, the alerts and NVS.
//
// The server's certificate is checked against the core's root bundle, with its host name. The
// prebuilt mbedTLS ignores dates, so the leaf's are checked here, and nothing is sent while the
// clock is unknown.

#include <cstdint>

#include "control.h"
#include "telegram.h"

namespace TelegramTask
{
// In setup(), after Storage::begin() and Net::begin().
void begin();
// Every loop, after Net::update(). quiet: flash may be written.
void update(uint32_t nowMs, Control& control, bool quiet);
// nullptr if the task could not be started.
Telegram* core();
// Saves now what would wait for a quiet moment: before a restart.
void flush();
// One log line.
void printStatus();
}  // namespace TelegramTask
