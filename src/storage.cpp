#include "storage.h"

#include <Arduino.h>
#include <Preferences.h>
#include <esp_system.h>

#include "crash-log.h"
#include "history-task.h"
#include "net.h"
#include "outage.h"
#include "persistence.h"
#include "serial-console.h"

namespace
{
class NvsStore : public Store
{
   public:
    int32_t read(const char* key, uint8_t* to, uint32_t size) override
    {
        Preferences preferences;
        if (!preferences.begin(kNamespace)) return -1;
        int32_t result = 0;
        if (preferences.isKey(key))
        {
            const size_t length = preferences.getBytesLength(key);
            result = length > 0 && length <= size && preferences.getBytes(key, to, size) == length
                         ? static_cast<int32_t>(length)
                         : -1;
        }
        preferences.end();
        return result;
    }
    bool write(const char* key, const uint8_t* data, uint32_t size) override
    {
        Preferences preferences;
        if (!preferences.begin(kNamespace)) return false;
        const bool ok = preferences.putBytes(key, data, size) == size;
        preferences.end();
        return ok;
    }

   private:
    static constexpr char kNamespace[] = "state";
};

NvsStore nvs;
Persistence persistence(nvs);
RTC_NOINIT_ATTR CrashLog::Note crashNote;  // outlives a restart that keeps power
CrashLog crashes;
OutageWatch outage;
uint32_t noteS = 0;
constexpr char kFastKey[] = "fast";
bool fastMarked = false;
constexpr uint32_t kRetryMs = 60000;  // after a failed write: not at every loop
bool failed = false;
uint32_t failedMs = 0;

bool crashed()
{
    const esp_reset_reason_t reason = esp_reset_reason();
    return reason == ESP_RST_PANIC || reason == ESP_RST_INT_WDT || reason == ESP_RST_TASK_WDT ||
           reason == ESP_RST_WDT || reason == ESP_RST_CPU_LOCKUP;
}

bool powerLost()
{
    const esp_reset_reason_t reason = esp_reset_reason();
    return reason == ESP_RST_POWERON || reason == ESP_RST_BROWNOUT || reason == ESP_RST_PWR_GLITCH;
}
}  // namespace

Store& Storage::store() { return nvs; }

Persistence& Storage::lasting() { return persistence; }

bool Storage::warmReset() { return crashed() || esp_reset_reason() == ESP_RST_SW; }

void Storage::begin(Control& control)
{
    persistence.restore(control);
    crashes.boot(crashNote, warmReset(), crashed());
    crashNote = crashes.note();
    uint8_t mark = 0;
    fastMarked = nvs.read(kFastKey, &mark, 1) == 1 && mark != 0;
    outage.begin(powerLost(), control, fastMarked);
}

void Storage::update(Control& control, uint64_t uptimeMs)
{
    const uint32_t uptimeS = static_cast<uint32_t>(uptimeMs / 1000);
    if (uptimeS != noteS)
    {
        noteS = uptimeS;
        crashes.update(uptimeS);
        crashNote = crashes.note();
    }
    control.recentCrashes = crashes.recent();
    if (crashes.looping())
        control.faults |= Condition::kCrashLoop;
    else
        control.faults &= static_cast<uint8_t>(~Condition::kCrashLoop);
    if (control.fast.on()) return;
    // By now there is a record again.
    if (fastMarked && uptimeS >= 2 * spec(Tier::Fine).periodS)
    {
        const uint8_t mark = 0;
        nvs.write(kFastKey, &mark, 1);
        fastMarked = false;
    }

    const PastTime* past = HistoryTask::past();
    const uint32_t unixS = Net::core().unixNow();
    outage.update(control, past, unixS, uptimeS);
    persistence.update(control,
                       {uptimeS, unixS, HistoryTask::boot(),
                        past != nullptr && past->unixS != 0 ? past->unixS + past->poweredS : 0});
}

void Storage::markFast()
{
    const uint8_t mark = 1;
    if (!nvs.write(kFastKey, &mark, 1)) SerialConsole::print("storage: could not save");
}

void Storage::save(const Control& control, bool restarting)
{
    static bool reported = false;
    if (!restarting && failed && millis() - failedMs < kRetryMs) return;
    failed = !persistence.save(control);
    failedMs = millis();
    if (failed && !reported)
    {
        reported = true;
        SerialConsole::print("storage: could not save");
    }
}
