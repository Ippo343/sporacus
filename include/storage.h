#pragma once

// The device half of Persistence, the crash log and the outage: NVS, memory that outlives a warm
// restart, and why the chip restarted. All from loop().

#include <cstdint>

#include "control.h"
#include "persistence.h"
#include "store.h"

namespace Storage
{
// In setup(): what was saved goes back into `control`.
void begin(Control& control);
// Every loop, after Control::update() and before HistoryTask::update().
void update(Control& control, uint64_t uptimeMs);
// Writes what has changed: when the sensor is not being read, and before a restart.
void save(const Control& control, bool restarting = false);
// Before the fast clock's first step: the history will have a gap (outage.h).
void markFast();
// The NVS blobs that SavedRecord writes, for others with something to keep.
Store& store();
// What is saved, for the grow's finishing.
Persistence& lasting();
// Whether the last reset kept the memory.
bool warmReset();
}  // namespace Storage
