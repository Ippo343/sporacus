#pragma once

// The device half of docs/web-api.md: HTTP, WebSocket, captive portal and the app's files. The
// server's callbacks run in its own task on core 0 and only queue messages; everything that
// touches the box happens in update().

#include <cstdint>

#include "control.h"
#include "grow-lifecycle.h"
#include "wiring.h"

namespace WebServer
{
// In setup(), after Net::begin() and TelegramTask::begin().
void begin(Control& control, GrowLifecycle& grows, WiringStore& wiring);

struct Pass
{
    uint32_t nowMs;
    GrowLifecycle::Now grow;
    bool quiet;      // the sensor is not being read for a moment: history may be read
    bool mayChange;  // the console has taken no command in this pass
};
// Every loop. At most one command. True: restart, once the reply has left.
bool update(const Pass& pass);
// One log line.
void printStatus();
}  // namespace WebServer
