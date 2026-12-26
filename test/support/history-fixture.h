#pragma once

#include <vector>

#include "fake-flash.h"
#include "history.h"

namespace HistoryFixture
{
constexpr uint32_t kBytes = FlashLayout::kEvents.end();

inline Sample sample(int16_t temperature, uint16_t humidity)
{
    Sample s;
    s.valid = true;
    s.temperature = s.temperatureMin = s.temperatureMax = temperature;
    s.humidity = s.humidityMin = s.humidityMax = humidity;
    s.fansS = 3;
    s.misterS = 2;
    return s;
}

// A recognisable record for period number `n` of a tier.
inline bool add(History& history, Tier tier, uint32_t n)
{
    return history.append(tier, n * spec(tier).periodS,
                          sample(static_cast<int16_t>(n % 500), static_cast<uint16_t>(n % 1000)));
}

inline std::vector<HistoryEntry> readAll(const History& history, Tier tier,
                                         HistoryReader::Position from = HistoryReader::Position())
{
    HistoryReader reader(history, tier, from);
    std::vector<HistoryEntry> all;
    HistoryEntry entry;
    for (;;)
    {
        const HistoryReader::Step step = reader.next(entry);
        if (step == HistoryReader::Step::End) return all;
        if (step == HistoryReader::Step::Entry) all.push_back(entry);
    }
}

inline bool same(const HistoryEntry& a, const HistoryEntry& b)
{
    return a.boot == b.boot && a.uptimeS == b.uptimeS && a.unixS == b.unixS &&
           a.sample.temperature == b.sample.temperature && a.sample.humidity == b.sample.humidity;
}
}  // namespace HistoryFixture

namespace HistoryFixture
{
// A recognisable event number `n`; every third one takes two slots.
inline Event event(uint32_t n)
{
    Event e;
    e.uptimeS = 10 * n;
    e.kind = n % 3 == 0 ? EventKind::Setting : EventKind::MistPulse;
    e.code = static_cast<uint8_t>(n % 5);
    e.value = static_cast<uint16_t>(n);
    if (e.kind == EventKind::Setting)
    {
        e.value = 0;
        e.before = static_cast<int16_t>(n);
        e.after = static_cast<int16_t>(n + 1);
    }
    return e;
}

inline std::vector<EventEntry> readEvents(const History& history,
                                          HistoryPosition from = HistoryPosition())
{
    EventReader reader(history, from);
    std::vector<EventEntry> all;
    EventEntry entry;
    for (;;)
    {
        const EventReader::Step step = reader.next(entry);
        if (step == EventReader::Step::End) return all;
        if (step == EventReader::Step::Entry) all.push_back(entry);
    }
}

inline bool same(const EventEntry& a, const EventEntry& b)
{
    return a.boot == b.boot && a.unixS == b.unixS && a.event.uptimeS == b.event.uptimeS &&
           a.event.kind == b.event.kind && a.event.fake == b.event.fake &&
           a.event.code == b.event.code && a.event.value == b.event.value &&
           a.event.before == b.event.before && a.event.after == b.event.after;
}
}  // namespace HistoryFixture
