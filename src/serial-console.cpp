#include "serial-console.h"

#include <Arduino.h>

#include <cstdarg>

#include "console.h"

namespace
{
constexpr uint32_t kRxBytes = 512;
constexpr uint32_t kTxBytes = 4096;  // a line longer than the free space is dropped
}  // namespace

void SerialConsole::begin()
{
    Serial.setRxBufferSize(kRxBytes);
    Serial.setTxBufferSize(kTxBytes);
    Serial.begin(115200);
    Serial.setTxTimeoutMs(0);  // drop output rather than wait for a host that is not reading
}

void SerialConsole::writeLine(const char* line)
{
    static char out[Console::kReplySize + 1];
    const size_t length = strlcpy(out, line, sizeof(out) - 1);
    if (length >= sizeof(out) - 1) return;
    out[length] = '\n';
    // Connected, a write that does not fit is cut short. With no host the core drops the oldest
    // bytes instead, so the newest lines are the ones waiting for a monitor.
    if (Serial && Serial.availableForWrite() < static_cast<int>(length + 1)) return;
    Serial.write(reinterpret_cast<const uint8_t*>(out), length + 1);
}

void SerialConsole::print(const char* format, ...)
{
    char line[128];
    va_list args;
    va_start(args, format);
    vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    writeLine(line);
}
