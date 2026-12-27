#include <Arduino.h>
#include <esp_partition.h>
#include <esp_random.h>
#include <esp_system.h>
#include <esp_timer.h>

#include <cinttypes>
#include <cstdlib>

#include "console.h"
#include "control.h"
#include "dht11.h"
#include "flash-layout.h"
#include "grow-lifecycle.h"
#include "history-task.h"
#include "led.h"
#include "line-reader.h"
#include "net.h"
#include "relays.h"
#include "serial-console.h"
#include "storage.h"
#include "telegram-task.h"
#include "version.h"
#include "web-server.h"
#include "wiring-setup.h"

namespace
{
constexpr uint32_t kReadingPrintMs = 10000;
constexpr uint32_t kBytesPerLoop = 128;
constexpr uint32_t kRebootDelayMs = 200;  // lets the reply leave
constexpr uint32_t kFlashReadMs = 50;     // quiet needed to read the history

WiringStore wiring(Storage::store());
Dht11 sensor;
Control control(sensor, kSensorTypes[0].trusted);
LineReader reader;
GrowLifecycle grows(control, Storage::lasting(), HistoryTask::port());
GrowLifecycle::Now growNow;
bool rebootPending = false;
uint32_t rebootAskedMs = 0;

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
        SerialConsole::print("history partition: MISSING");
        return;
    }
    SerialConsole::print("history partition: %s, %" PRIu32 " bytes (expected %" PRIu32 ")",
                         history->size == FlashLayout::kHistorySize ? "ok" : "WRONG SIZE",
                         history->size, FlashLayout::kHistorySize);
}

void printWiring()
{
    if (wiring.state() != WiringStore::State::Set)
    {
        SerialConsole::print("wiring: %s, no pin is driven",
                             wiring.state() == WiringStore::State::Unset ? "not set" : "DAMAGED");
        return;
    }
    const Wiring& w = wiring.wiring();
    SerialConsole::print("wiring: %s on GPIO%u, fans GPIO%u, mister GPIO%u, relays on when %s",
                         findSensor(w.sensor)->name, w.sensorPin, w.fansPin, w.misterPin,
                         w.onLevel != 0 ? "high" : "low");
}

void printBanner()
{
    SerialConsole::print("%s", "");
    SerialConsole::print("Sporacus %s", VERSION);
    SerialConsole::print("board: ESP32-S3-Zero (%s)", ESP.getChipModel());
    SerialConsole::print("reset reason: %s", resetReasonName(esp_reset_reason()));
    SerialConsole::print("free heap: %" PRIu32 " bytes", ESP.getFreeHeap());
    printHistoryPartition();
    printWiring();
    HistoryTask::printStatus();
    Net::printStatus();
    TelegramTask::printStatus();
    WebServer::printStatus();
    SerialConsole::print("console: type help");
}

const char* humidityRangeNote(HumidityRange range)
{
    switch (range)
    {
        case HumidityRange::Below:
            return " (below sensor range)";
        case HumidityRange::Above:
            return " (above sensor range)";
        case HumidityRange::Within:
            break;
    }
    return "";
}

void printSensor(uint32_t nowMs)
{
    static SensorState shownState = SensorState::Waiting;
    static bool shownInjected = false;
    static bool readingShown = false;
    static uint32_t readingShownMs = 0;

    const SensorReading& reading = control.sensor.reading();
    const bool injected = control.sensor.injected();
    const char* note = injected ? " (injected)" : "";
    if (reading.state != shownState || injected != shownInjected)
    {
        shownState = reading.state;
        shownInjected = injected;
        readingShown = false;
        if (reading.state == SensorState::Ok)
            SerialConsole::print("sensor: ok%s", note);
        else if (reading.state == SensorState::Failed)
            SerialConsole::print(
                "sensor: failed (%s)",
                injected ? "injected" : Dht11Decoder::errorName(sensor.lastError()));
    }
    if (reading.state != SensorState::Ok) return;
    if (readingShown && nowMs - readingShownMs < kReadingPrintMs) return;
    readingShown = true;
    readingShownMs = nowMs;
    SerialConsole::print(
        "reading%s: %s%d.%d C, %d.%d %%RH%s", note, reading.temperatureTenths < 0 ? "-" : "",
        std::abs(reading.temperatureTenths) / 10, std::abs(reading.temperatureTenths) % 10,
        reading.humidityTenths / 10, reading.humidityTenths % 10, humidityRangeNote(reading.range));
}

// Restarts kRebootDelayMs after the first time it is asked.
void askReboot(uint32_t nowMs)
{
    if (rebootPending) return;
    rebootPending = true;
    rebootAskedMs = nowMs;
}

// At most one command a loop, so that control.update() runs between any two of them. True if one
// was taken.
bool pollConsole(uint32_t nowMs)
{
    static char reply[Console::kReplySize];
    for (uint32_t i = 0; i < kBytesPerLoop && !rebootPending && Serial.available() > 0; ++i)
    {
        const LineReader::Result result = reader.feed(static_cast<char>(Serial.read()), nowMs);
        if (result == LineReader::Result::None) continue;

        Console::Action action = Console::Action::None;
        if (result == LineReader::Result::Line)
        {
            const Console::DeviceInfo info{VERSION,
                                           resetReasonName(esp_reset_reason()),
                                           ESP.getFreeHeap(),
                                           Dht11Decoder::errorName(sensor.lastError()),
                                           &HistoryTask::port(),
                                           &Net::core(),
                                           TelegramTask::core(),
                                           esp_random(),
                                           &grows,
                                           growNow,
                                           &wiring};
            action = Console::handle(reader.line(), nowMs, control, info, reply, sizeof(reply));
        }
        else
        {
            Console::reject(result == LineReader::Result::Overlong ? "line too long" : "not text",
                            reply, sizeof(reply));
        }

        if (action == Console::Action::Banner) printBanner();
        if (reply[0] != '\0') SerialConsole::writeLine(reply);
        if (action == Console::Action::Reboot) askReboot(nowMs);
        return true;
    }
    return false;
}
}  // namespace

void setup()
{
    // First, so nothing can delay it. Without a wiring no pin is touched.
    const bool wired = wiring.load() == WiringStore::State::Set;
    if (wired) Relays::begin(wiring.wiring());
    SerialConsole::begin();
    enableLoopWDT();  // the core feeds it between loop() calls
    Led::begin();
    WiringSetup::apply(wiring, control);
    if (wired) sensor.begin(wiring.wiring().sensorPin, control.trusted, millis());
    Storage::begin(control);  // before the first loop(), so that nothing restored is a change
    HistoryTask::begin(static_cast<uint8_t>(esp_reset_reason()));
    Net::begin();  // takes a while; the outputs are already off
    TelegramTask::begin();
    WebServer::begin(control, grows, wiring);
}

void loop()
{
    // USB serial has no host at boot and nothing may wait for one, so the banner is printed when
    // the link comes up, which may be before a monitor is open. The banner command repeats it.
    static bool hostConnected = false;
    const bool connected = static_cast<bool>(Serial);
    if (connected && !hostConnected) printBanner();
    hostConnected = connected;

    const uint32_t nowMs = millis();
    const bool consoleTook = pollConsole(nowMs);
    if (WebServer::update({nowMs, growNow, sensor.idleFor(nowMs, kFlashReadMs), !consoleTook}))
        askReboot(nowMs);
    // Whatever is not saved yet, before the fast clock's first step.
    if (control.fast.on() && !control.fast.ran())
    {
        Storage::save(control, true);
        Storage::markFast();
        TelegramTask::flush();
    }
    const GuardResult outputs = control.update(nowMs);
    Relays::write(outputs);
    const uint64_t uptimeMs = static_cast<uint64_t>(esp_timer_get_time()) / 1000;
    Storage::update(control, uptimeMs);
    growNow = {static_cast<uint32_t>(uptimeMs / 1000), Net::core().unixNow(), HistoryTask::boot()};
    grows.update(growNow.uptimeS);
    HistoryTask::update(uptimeMs, control);
    const bool quiet = sensor.idleFor(millis(), HistoryTask::kWindowMs);
    HistoryTask::window(quiet);
    Net::update(nowMs, quiet);
    TelegramTask::update(nowMs, control, quiet);
    if (quiet) Storage::save(control);
    Led::update(nowMs, control, Net::core().status().accessPoint, sensor.idleFor(millis(), 1));
    printSensor(nowMs);
    if (control.fast.over()) askReboot(nowMs);
    if (rebootPending && nowMs - rebootAskedMs >= kRebootDelayMs)
    {
        Storage::save(control, true);
        Net::flush();
        TelegramTask::flush();
        ESP.restart();
    }

    delay(1);  // lets the idle task run instead of spinning the core
}
