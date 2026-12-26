#include "history-task.h"

#include <Arduino.h>
#include <Preferences.h>
#include <esp_partition.h>
#include <esp_timer.h>

#include <atomic>
#include <cinttypes>

#include "event-recorder.h"
#include "flash-layout.h"
#include "grow-store.h"
#include "history-recorder.h"
#include "history.h"
#include "serial-console.h"

namespace
{
constexpr uint32_t kQueueLength = 64;   // a reset of all settings, and minutes of records
constexpr uint32_t kStackBytes = 8192;  // the report writer's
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
        Clear,
        Fill,
    };
    Kind kind;
    Tier tier;
    uint32_t uptimeS;
    uint32_t unixS;
    Sample sample;
    Event event;
    uint32_t log = 0;
    uint32_t count = 0;
};

PartitionFlash flash;
History history(flash);
HistoryRecorder recorder;
EventRecorder events;
HistoryWorker worker(history);
GrowStore grows(flash, history, worker);
QueueHandle_t queue = nullptr;
SemaphoreHandle_t lock = nullptr;  // around `history` and `worker`; the loop never waits for it
std::atomic<bool> mounted{false};
std::atomic<uint32_t> requests{0};  // clears and fills still queued
std::atomic<bool> working{false};   // worker.working(), for the loop to read without the lock
TaskHandle_t task = nullptr;
std::atomic<uint32_t> bootNumber{0};
PastTime earlier;  // written before pastRead
std::atomic<bool> pastRead{false};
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
    bootNumber = current;
    earlier = pastTime(history);
    pastRead = true;
}

void wait() { ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(kNoWindowMs)); }

class Locked
{
   public:
    Locked() { xSemaphoreTake(lock, portMAX_DELAY); }
    ~Locked() { xSemaphoreGive(lock); }
};

void handle(const Message& message)
{
    switch (message.kind)
    {
        case Message::Kind::Sample:
            history.append(message.tier, message.uptimeS, message.sample);
            return;
        case Message::Kind::Clock:
            if (history.clockKnown(message.unixS, message.uptimeS))
                grows.clockKnown(history.boot(), history.offset());
            return;
        case Message::Kind::Event:
            history.append(message.event);
            return;
        case Message::Kind::Clear:
            worker.startClear();
            break;
        case Message::Kind::Fill:
            worker.fill(message.log, message.count, message.uptimeS);
            break;
    }
    working = worker.working();  // before the request stops counting
    --requests;
}

void run(void*)
{
    wait();
    {
        const Locked locked;
        mount();
    }
    mounted = true;
    for (;;)
    {
        wait();
        // One erase and the records fit in a window. Records never wait on a failing erase.
        {
            const Locked locked;
            grows.window(worker.window());
            working = worker.working();
        }
        Message message;
        while (xQueueReceive(queue, &message, 0) == pdTRUE)
        {
            const Locked locked;
            handle(message);
        }
    }
}

bool request(const Message& message)
{
    if (task == nullptr) return false;
    ++requests;
    if (send(message)) return true;
    --requests;
    return false;
}

class Port : public HistoryPort
{
   public:
    History* acquire() override
    {
        return mounted && xSemaphoreTake(lock, 0) == pdTRUE ? &history : nullptr;
    }
    void release() override { xSemaphoreGive(lock); }
    GrowStore* grows() override { return &::grows; }
    bool clear() override
    {
        return request({Message::Kind::Clear, Tier::Fine, 0, 0, Sample(), Event()});
    }
    bool fill(uint32_t log, uint32_t count, uint32_t uptimeS) override
    {
        return request(
            {Message::Kind::Fill, Tier::Fine, uptimeS, 0, Sample(), Event(), log, count});
    }
    bool working() override { return requests != 0 || ::working; }
    uint32_t dropped() override { return ::dropped; }
    uint32_t errors() override { return flash.errors; }
} devicePort;
}  // namespace

void HistoryTask::begin(uint8_t resetReason)
{
    const esp_partition_t* partition = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, static_cast<esp_partition_subtype_t>(FlashLayout::kHistorySubtype),
        FlashLayout::kHistoryName);
    if (partition == nullptr || partition->size != FlashLayout::kHistorySize) return;
    flash.partition = partition;
    queue = xQueueCreate(kQueueLength, sizeof(Message));
    lock = xSemaphoreCreateMutex();
    if (queue == nullptr || lock == nullptr) return;
    Event started;
    started.code = resetReason;
    send({Message::Kind::Event, Tier::Fine, 0, 0, Sample(), started});
    xTaskCreatePinnedToCore(run, "history", kStackBytes, nullptr, tskIDLE_PRIORITY + 1, &task, 0);
}

void HistoryTask::update(uint64_t uptimeMs, const Control& control)
{
    if (task == nullptr || control.fast.on()) return;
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

uint32_t HistoryTask::boot() { return bootNumber; }

const PastTime* HistoryTask::past() { return pastRead ? &earlier : nullptr; }

HistoryPort& HistoryTask::port() { return devicePort; }

bool HistoryTask::clockKnown(uint32_t unixS)
{
    if (task == nullptr) return true;  // no history to date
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
                             bootNumber.load(), dropped.load(), flash.errors.load());
}
