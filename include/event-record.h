#pragma once

// What the event log holds: 8-byte slots behind the same marks as the tiers. An event's time is
// seconds after its mark's uptime. The numbers below are on flash: only ever add to them.

#include <cstdint>

#include "history-record.h"

enum class EventKind : uint8_t
{
    MistPulse = 1,  // code: MisterReason, 0 = the console; value: seconds on, ending now
    FanRun,         // code: FanReason, 0 = the console; value: seconds on, ending now
    OverrideSet,    // code: Output, plus kOverrideOn; value: seconds
    OverrideEnded,  // code: Output
    FaultRaised,    // code: Fault
    FaultCleared,   // code: Fault
    Setting,        // code: index in kSettings; before, after (a second slot)
    Boot,           // code: the chip's reset reason
    ClockSet,
    Refilled,
    GrowStarted,
    GrowFinished,
    Note,     // to come
    Harvest,  // to come
    Outage,   // code: kOutageMinutes or 0 for seconds; value: how long the power was off
};

constexpr uint8_t kOutageMinutes = 1;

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
};

constexpr uint32_t kEventSlot = 8;
constexpr uint32_t kEventMaxDelta = 0xFFFF;

namespace EventRecord
{
// The second slot of an event that needs one. Readers skip those they don't expect, which leaves
// room for more, such as who changed a setting.
constexpr uint8_t kExtra = 0x7F;
constexpr uint8_t kFake = 0x80;

inline uint32_t slotsOf(const Event& event) { return event.kind == EventKind::Setting ? 2 : 1; }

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
    extra[5] = 0;
    HistoryRecord::seal(extra, kEventSlot, seed);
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

inline bool decodeExtra(const uint8_t* from, uint16_t seed, Event& event)
{
    if (from[0] != kExtra || !HistoryRecord::intact(from, kEventSlot, seed)) return false;
    event.before = static_cast<int16_t>(get16(from + 1));
    event.after = static_cast<int16_t>(get16(from + 3));
    return true;
}
}  // namespace EventRecord
