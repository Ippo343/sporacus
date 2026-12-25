#include <Arduino.h>
#include <esp_partition.h>
#include <esp_system.h>

#include <cinttypes>

#include "flash-layout.h"
#include "version.h"

namespace
{
const char* resetReasonName(esp_reset_reason_t reason)
{
    switch (reason)
    {
        case ESP_RST_POWERON:
            return "power-on";
        case ESP_RST_EXT:
            return "external pin";
        case ESP_RST_SW:
            return "software";
        case ESP_RST_PANIC:
            return "panic";
        case ESP_RST_INT_WDT:
            return "interrupt watchdog";
        case ESP_RST_TASK_WDT:
            return "task watchdog";
        case ESP_RST_WDT:
            return "other watchdog";
        case ESP_RST_DEEPSLEEP:
            return "deep sleep";
        case ESP_RST_BROWNOUT:
            return "brownout";
        case ESP_RST_USB:
            return "USB";
        case ESP_RST_JTAG:
            return "JTAG";
        case ESP_RST_PWR_GLITCH:
            return "power glitch";
        case ESP_RST_CPU_LOCKUP:
            return "CPU lockup";
        default:
            return "unknown";
    }
}

void printHistoryPartition()
{
    const esp_partition_t* history = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, static_cast<esp_partition_subtype_t>(FlashLayout::kHistorySubtype),
        FlashLayout::kHistoryName);
    if (history == nullptr)
    {
        Serial.println("history partition: MISSING");
        return;
    }
    Serial.printf("history partition: %s, %" PRIu32 " bytes (expected %" PRIu32 ")\n",
                  history->size == FlashLayout::kHistorySize ? "ok" : "WRONG SIZE", history->size,
                  FlashLayout::kHistorySize);
}

void printBanner()
{
    Serial.printf("\nSporacus %s\n", VERSION);
    Serial.printf("board: ESP32-S3-Zero (%s)\n", ESP.getChipModel());
    Serial.printf("reset reason: %s\n", resetReasonName(esp_reset_reason()));
    Serial.printf("free heap: %" PRIu32 " bytes\n", ESP.getFreeHeap());
    printHistoryPartition();
}
}  // namespace

void setup()
{
    Serial.begin(115200);
    Serial.setTxTimeoutMs(0);  // drop output rather than wait for a host that is not reading
    enableLoopWDT();           // the core feeds it between loop() calls
}

void loop()
{
    // USB serial has no host at boot and nothing may wait for one, so the banner is printed when
    // the link comes up, which may be before a monitor is open. Reopening a monitor is not seen as
    // a new connection: any input, such as Enter, prints it again.
    static bool hostConnected = false;
    const bool connected = static_cast<bool>(Serial);
    bool asked = false;
    while (Serial.available() > 0)
    {
        Serial.read();
        asked = true;
    }
    if (asked || (connected && !hostConnected)) printBanner();
    hostConnected = connected;
    delay(1);  // lets the idle task run instead of spinning the core
}
