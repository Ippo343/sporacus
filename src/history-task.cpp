#include "history-task.h"

#include <Arduino.h>
#include <Preferences.h>
#include <esp_partition.h>
#include <esp_timer.h>

#include <atomic>
#include <cinttypes>

#include "event-recorder.h"
#include "flash-layout.h"
#include "history-recorder.h"
#include "history.h"
#include "serial-console.h"

namespace
{
constexpr uint32_t kQueueLength = 64;  // a reset of all settings, and minutes of records
constexpr uint32_t kStackBytes = 4096;
constexpr uint32_t kNoWindowMs = 5000;  // go on without one, should the sensor stop announcing
constexpr char kNamespace[] = "history";
constexpr char kBootKey[] = "boot";

class PartitionFlash : public Flash
{
   public:
    const esp_partition_t* partition = nullptr;

    bool read(uint32_t address, void* data, uint32_t size) override
    {
        return check(esp_partition_read(partition, address, data, size));
    }
    bool program(uint32_t address, const void* data, uint32_t size) override
    {
        return check(esp_partition_write(partition, address, data, size));
    }
    bool erase(uint32_t address) override
    {
        return check(esp_partition_erase_range(partition, address, kSectorSize));
    }

    std::atomic<uint32_t> errors{0};

   private:
    bool check(esp_err_t result)
    {
        if (result != ESP_OK) ++errors;
        return result == ESP_OK;
    }
};

struct Message
{
    enum class Kind : uint8_t
    {
        Sample,
        Clock,
        Event,
    };
    Kind kind;
    Tier tier;
    uint32_t uptimeS;
    uint32_t unixS;
    Sample sample;
    Event event;
};

PartitionFlash flash;
History history(flash);
HistoryRecorder recorder;
EventRecorder events;
QueueHandle_t queue = nullptr;
TaskHandle_t task = nullptr;
std::atomic<uint32_t> boot{0};
std::atomic<uint32_t> dropped{0};

bool send(const Message& message)
{
    if (xQueueSend(queue, &message, 0) == pdTRUE) return true;
    ++dropped;
    return false;
}

// Kept in NVS, so it never repeats even if the history partition is lost.
void mount()
{
    Preferences preferences;
    const bool stored = preferences.begin(kNamespace);
    const uint32_t current = history.mount(stored ? preferences.getUInt(kBootKey, 0) : 0);
    if (!stored || preferences.putUInt(kBootKey, current) == 0) ++flash.errors;
    preferences.end();
    boot = current;
}

void wait() { ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(kNoWindowMs)); }

void run(void*)
{
    wait();
    mount();
    for (;;)
    {
        wait();
        // One erase and the records fit in a window. Records never wait on a failing erase.
        history.prepare();
        Message message;
        while (xQueueReceive(queue, &message, 0) == pdTRUE)
        {
            if (message.kind == Message::Kind::Clock)
                history.clockKnown(message.unixS, message.uptimeS);
            else if (message.kind == Message::Kind::Event)
                history.append(message.event);
            else
                history.append(message.tier, message.uptimeS, message.sample);
        }
    }
}
}  // namespace

void HistoryTask::begin(uint8_t resetReason)
{
    const esp_partition_t* partition = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, static_cast<esp_partition_subtype_t>(FlashLayout::kHistorySubtype),
        FlashLayout::kHistoryName);
    if (partition == nullptr || partition->size != FlashLayout::kHistorySize) return;
    flash.partition = partition;
    queue = xQueueCreate(kQueueLength, sizeof(Message));
    if (queue == nullptr) return;
    Event boot;
    boot.code = resetReason;
    send({Message::Kind::Event, Tier::Fine, 0, 0, Sample(), boot});
    xTaskCreatePinnedToCore(run, "history", kStackBytes, nullptr, tskIDLE_PRIORITY + 1, &task, 0);
}

void HistoryTask::update(uint64_t uptimeMs, const Control& control)
{
    if (task == nullptr) return;
    recorder.update(uptimeMs, control.sensor.reading(), control.sensor.injected(),
                    control.outputs().fans, control.outputs().mister,
                    [](Tier tier, uint32_t startS, const Sample& sample)
                    { send({Message::Kind::Sample, tier, startS, 0, sample, Event()}); });
    events.update(uptimeMs, control, [](const Event& event)
                  { send({Message::Kind::Event, Tier::Fine, 0, 0, Sample(), event}); });
}

void HistoryTask::window(bool quiet)
{
    static bool was = false;
    if (quiet && !was && task != nullptr) xTaskNotifyGive(task);
    was = quiet;
}

bool HistoryTask::clockKnown(uint32_t unixS)
{
    if (task == nullptr) return false;
    const uint32_t uptimeS = static_cast<uint32_t>(esp_timer_get_time() / 1000000);
    return send({Message::Kind::Clock, Tier::Fine, uptimeS, unixS, Sample(), Event()});
}

void HistoryTask::printStatus()
{
    if (task == nullptr)
        SerialConsole::print("history: disabled (partition, or memory)");
    else
        SerialConsole::print("history: boot %" PRIu32 ", %" PRIu32 " records dropped, %" PRIu32
                             " flash errors",
                             boot.load(), dropped.load(), flash.errors.load());
}
