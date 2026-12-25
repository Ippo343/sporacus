#pragma once

// The two relay pins. Nothing else writes them, and only with what OutputGuard allowed.

#include "output-guard.h"

namespace Relays
{
// First thing in setup(): both off, without a glitch.
void begin();
void write(const GuardResult& allowed);
}  // namespace Relays
