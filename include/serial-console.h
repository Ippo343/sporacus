#pragma once

// The USB serial port: whole lines out, never waiting. Log lines never start with '{'; replies
// always do.

namespace SerialConsole
{
// Instead of Serial.begin().
void begin();
// One line, sent whole or dropped. Call from loop() only.
void writeLine(const char* line);
__attribute__((format(printf, 1, 2))) void print(const char* format, ...);
}  // namespace SerialConsole
