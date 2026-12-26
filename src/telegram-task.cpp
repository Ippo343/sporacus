#include "telegram-task.h"

#include <Arduino.h>
#include <NetworkClientSecure.h>

#include <ctime>

#include "net.h"
#include "serial-console.h"
#include "storage.h"
#include "telegram-commands.h"
#include "telegram-console.h"

namespace
{
constexpr char kHost[] = "api.telegram.org";
constexpr uint32_t kStackBytes = 10240;  // the TLS handshake is the deep part
constexpr uint32_t kIdleMs = 30000;      // then the connection is closed and its memory freed
constexpr int32_t kConnectMs = 10000;
constexpr uint32_t kRetryMs = 60000;  // after a failed write: not at every loop

uint32_t day(time_t at)
{
    tm t{};
    gmtime_r(&at, &t);
    return static_cast<uint32_t>((t.tm_year + 1900) * 10000 + (t.tm_mon + 1) * 100 + t.tm_mday);
}

uint32_t day(const mbedtls_x509_time& t)
{
    return static_cast<uint32_t>(t.year * 10000 + t.mon * 100 + t.day);
}

class Tls : public TelegramWire::Transport
{
   public:
    uint32_t unixS = 0;

    Open open(uint32_t seconds) override
    {
        mLimitMs = seconds * 1000;
        if (!mClient.connected())
        {
            mClient.stop();
            mClient.useBuiltinCACertBundle();
            mClient.setHandshakeTimeout(TelegramWire::kReplySeconds);
            if (!mClient.connect(kHost, 443, kConnectMs)) return Open::Failed;
        }
        const mbedtls_x509_crt* leaf = mClient.getPeerCertificate();
        const time_t now = static_cast<time_t>(unixS);
        if (leaf == nullptr || !TelegramWire::validOn(day(now), day(now + 86400),
                                                      day(leaf->valid_from), day(leaf->valid_to)))
            return Open::BadDate;
        mStartMs = millis();
        return Open::Ok;
    }
    bool write(const char* data, uint32_t size) override
    {
        return mClient.write(reinterpret_cast<const uint8_t*>(data), size) == size;
    }
    uint32_t read(char* to, uint32_t size) override
    {
        while (millis() - mStartMs < mLimitMs)
        {
            const int waiting = mClient.available();
            if (waiting > 0)
            {
                const int got = mClient.read(reinterpret_cast<uint8_t*>(to),
                                             min(static_cast<uint32_t>(waiting), size));
                if (got > 0) return static_cast<uint32_t>(got);
            }
            else if (!mClient.connected())
                return 0;
            vTaskDelay(pdMS_TO_TICKS(20));
        }
        return 0;
    }
    void close() override { mClient.stop(); }

   private:
    NetworkClientSecure mClient;
    uint32_t mStartMs = 0;
    uint32_t mLimitMs = 0;
};

Telegram telegram;
QueueHandle_t jobs = nullptr;
QueueHandle_t results = nullptr;
TaskHandle_t task = nullptr;

void run(void*)
{
    static Tls tls;
    static TelegramWire::Job job;
    static char request[TelegramWire::kRequestSize];
    static char body[TelegramWire::kBodySize];
    for (;;)
    {
        if (xQueueReceive(jobs, &job, pdMS_TO_TICKS(kIdleMs)) != pdTRUE)
        {
            tls.close();
            continue;
        }
        tls.unixS = job.unixS;
        const TelegramWire::Result result = TelegramWire::exchange(tls, job, request, body);
        xQueueSend(results, &result, portMAX_DELAY);
    }
}

void save()
{
    static bool reported = false;
    static bool failed = false;
    static uint32_t failedMs = 0;
    if (!telegram.dirty() || (failed && millis() - failedMs < kRetryMs)) return;
    failed = !telegram.save(Storage::store());
    failedMs = millis();
    if (failed && !reported)
    {
        reported = true;
        SerialConsole::print("telegram: could not save");
    }
}
}  // namespace

Telegram* TelegramTask::core() { return task != nullptr ? &telegram : nullptr; }

void TelegramTask::begin()
{
    if (!telegram.load(Storage::store())) SerialConsole::print("telegram: saved token unreadable");
    jobs = xQueueCreate(1, sizeof(TelegramWire::Job));
    results = xQueueCreate(1, sizeof(TelegramWire::Result));
    if (jobs == nullptr || results == nullptr) return;
    // Beside the radio, away from the loop and the sensor's timing. At the idle task's priority, so
    // that a long handshake can't keep it from feeding the watchdog.
    xTaskCreatePinnedToCore(run, "telegram", kStackBytes, nullptr, tskIDLE_PRIORITY, &task, 0);
}

void TelegramTask::update(uint32_t nowMs, Control& control, bool quiet)
{
    // Not on the fast clock: nothing is sent, and no command changes anything.
    if (task == nullptr || control.fast.on()) return;
    static TelegramWire::Result result;
    static TelegramWire::Job job;
    if (xQueueReceive(results, &result, 0) == pdTRUE) telegram.done(result, nowMs, control.alerts);

    const ClimateSettings limits = Climate::sanitized(control.settings, control.sensorTopTenths);
    const AlertText::Facts facts{control.alerts, limits, Net::core().localSeconds()};
    const auto answer = [&](Telegram::Command& c, uint32_t part, Explain::Text& out)
    { return TelegramCommands::answer(c, control, Net::core().localSeconds(), part, out); };
    const auto live = [&](Explain::Text& out)
    { TelegramCommands::live(control, Net::core().localSeconds(), out); };
    if (telegram.next(nowMs, Net::core().status().connected, Net::core().unixNow(), facts, job,
                      answer, live))
        xQueueSend(jobs, &job, 0);  // empty: next() gives out one at a time

    static Telegram::State shown = Telegram::State::Off;
    if (telegram.state() != shown)
    {
        shown = telegram.state();
        SerialConsole::print("telegram: %s", TelegramConsole::stateName(shown));
    }
    if (quiet) save();
}

void TelegramTask::flush()
{
    if (telegram.dirty()) telegram.save(Storage::store());
}

void TelegramTask::printStatus()
{
    if (task == nullptr)
        SerialConsole::print("telegram: disabled (memory)");
    else
        SerialConsole::print("telegram: %s", telegram.configured() ? "set up" : "off");
}
