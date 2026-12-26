#pragma once

// The device half of NetCore: radio, access point with captive DNS, mDNS, NTP, NVS. All from
// loop(); no call waits for the network. There are no web pages here: the web server is to report
// requests to core().portalActivity(), pass a phone's time to core().phoneTime(), and read
// core().status().

#include <cstdint>

#include "net-core.h"

namespace Net
{
// In setup(), after HistoryTask::begin(). Starting the radio takes a while.
void begin();
// Every loop. quiet: the sensor is not being read for a while, so flash may be written.
void update(uint32_t nowMs, bool quiet);
NetCore& core();
// Saves now what would wait for a quiet moment: before a restart.
void flush();
// One log line.
void printStatus();
}  // namespace Net
