#pragma once

// What the event log holds: 8-byte slots behind the same marks as the tiers. An event's time is
// seconds after its mark's uptime. The numbers below are on flash: only ever add to them.

#include <cstdint>
#include <cstring>

#include "history-record.h"

enum class EventKind : uint8_t
{
    MistPulse = 1,  // code: MisterReason, 0 = the console; value: seconds on, ending now
    FanRun,         // code: FanReason, 0 = the console; value: seconds on, ending now
    OverrideSet,    // code: Output, plus kOverrideOn; value: seconds
    OverrideEnded,  // code: Output
    FaultRaised,    // code: Fault; SensorFailed: value: the blind pulses, see kEventLearned
    FaultCleared,   // code: Fault
    Setting,        // code: index in kSettings; before, after (a second slot)
    Boot,           // code: the chip's reset reason
    ClockSet,
    Refilled,
    GrowStarted,
    GrowFinished,
    Note,
    Harvest,  // code: the flush; value: grams
    Outage,   // code: kOutageMinutes or 0 for seconds; value: how long the power was off
};

constexpr uint8_t kOutageMinutes = 1;
// A failed sensor's value: minutes between blind pulses, plus this if that was learned.
constexpr uint16_t kEventLearned = 0x8000;

constexpr uint32_t kWhoSize = 21;  // a first name: 20 bytes and the end

// Who changed a setting. On flash: only ever add.
enum class SettingSource : uint8_t
{
    Console,
    Telegram,
    Web,
};

enum class Fault : uint8_t
{
    SensorFailed,
    TankEmpty,
    TooCold,
    TooHot,
    TooDry,
    CrashLoop,
    StorageDamaged,  // saved settings or grow that neither copy could give
};

enum class Output : uint8_t
{
    Fans,
    Mister,
};

constexpr uint8_t kOverrideOn = 2;

struct Event
{
    uint32_t uptimeS = 0;
    EventKind kind = EventKind::Boot;
    bool fake = false;  // a fake sensor was injected: not to be taken for real
    uint8_t code = 0;
    uint16_t value = 0;
    int16_t before = 0;  // Setting only, as held in ClimateSettings
    int16_t after = 0;
    SettingSource source = SettingSource::Console;
    char who[kWhoSize] = {};
};

constexpr uint32_t kEventSlot = 8;
constexpr uint32_t kEventMaxDelta = 0xFFFF;

namespace EventRecord
{
// The second and further slots of an event that needs them: a setting's values, then the first name
// of who changed it, 5 bytes a slot. Readers skip those they don't expect.
constexpr uint8_t kExtra = 0x7F;
constexpr uint8_t kFake = 0x80;

constexpr uint32_t kWhoPerSlot = 5;
constexpr uint32_t kMaxSlots = 2 + (kWhoSize - 1 + kWhoPerSlot - 1) / kWhoPerSlot;

inline uint32_t whoSlots(uint32_t length) { return (length + kWhoPerSlot - 1) / kWhoPerSlot; }

inline uint32_t slotsOf(const Event& event)
{
    if (event.kind != EventKind::Setting) return 1;
    return 2 + whoSlots(static_cast<uint32_t>(strnlen(event.who, kWhoSize - 1)));
}

inline void put16(uint8_t* to, uint16_t value)
{
    to[0] = static_cast<uint8_t>(value);
    to[1] = static_cast<uint8_t>(value >> 8);
}

inline uint16_t get16(const uint8_t* from)
{
    return static_cast<uint16_t>(from[0] | (from[1] << 8));
}

// slotsOf(event) slots.
inline void encode(uint8_t* to, const Event& event, uint32_t markUptimeS, uint16_t seed)
{
    to[0] = static_cast<uint8_t>(static_cast<uint8_t>(event.kind) | (event.fake ? kFake : 0));
    put16(to + 1, static_cast<uint16_t>(event.uptimeS - markUptimeS));
    to[3] = event.code;
    put16(to + 4, event.value);
    HistoryRecord::seal(to, kEventSlot, seed);
    if (slotsOf(event) == 1) return;
    uint8_t* extra = to + kEventSlot;
    extra[0] = kExtra;
    put16(extra + 1, static_cast<uint16_t>(event.before));
    put16(extra + 3, static_cast<uint16_t>(event.after));
    // The source, and the name's length. 0 is the console, as before there were names.
    const uint32_t length = static_cast<uint32_t>(strnlen(event.who, kWhoSize - 1));
    extra[5] = static_cast<uint8_t>((static_cast<uint32_t>(event.source) << 5) | length);
    HistoryRecord::seal(extra, kEventSlot, seed);
    for (uint32_t at = 0; at < length; at += kWhoPerSlot)
    {
        extra += kEventSlot;
        std::memset(extra, 0, kEventSlot);
        extra[0] = kExtra;
        std::memcpy(extra + 1, event.who + at,
                    length - at < kWhoPerSlot ? length - at : kWhoPerSlot);
        HistoryRecord::seal(extra, kEventSlot, seed);
    }
}

// The first slot. False for an extra one too.
inline bool decode(const uint8_t* from, uint32_t markUptimeS, uint16_t seed, Event& event)
{
    if (from[0] == kExtra || !HistoryRecord::intact(from, kEventSlot, seed)) return false;
    event = Event();
    event.kind = static_cast<EventKind>(from[0] & ~kFake);
    event.fake = (from[0] & kFake) != 0;
    event.uptimeS = markUptimeS + get16(from + 1);
    event.code = from[3];
    event.value = get16(from + 4);
    return true;
}

// `length` is that of the name in the slots that follow.
inline bool decodeExtra(const uint8_t* from, uint16_t seed, Event& event, uint32_t& length)
{
    if (from[0] != kExtra || !HistoryRecord::intact(from, kEventSlot, seed)) return false;
    event.before = static_cast<int16_t>(get16(from + 1));
    event.after = static_cast<int16_t>(get16(from + 3));
    event.source = static_cast<SettingSource>(from[5] >> 5);
    length = from[5] & 0x1F;
    if (length >= kWhoSize) length = 0;
    return true;
}

// The `part`th slot of a name of `length` bytes.
inline bool decodeName(const uint8_t* from, uint16_t seed, uint32_t part, uint32_t length,
                       Event& event)
{
    const uint32_t at = part * kWhoPerSlot;
    if (from[0] != kExtra || at >= length || !HistoryRecord::intact(from, kEventSlot, seed))
        return false;
    std::memcpy(event.who + at, from + 1, length - at < kWhoPerSlot ? length - at : kWhoPerSlot);
    return true;
}
}  // namespace EventRecord
