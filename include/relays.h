#pragma once

// The two relay pins. Nothing else writes them, and only with what OutputGuard allowed.

#include "output-guard.h"
#include "wiring.h"

namespace Relays
{
// First in setup(), with a wiring that is set: both off, without a glitch. Without it, write() does
// nothing.
void begin(const Wiring& wiring);
void write(const GuardResult& allowed);
}  // namespace Relays
