#pragma once

#include <vector>

#include "fake-flash.h"
#include "history.h"

namespace HistoryFixture
{
constexpr uint32_t kBytes = FlashLayout::kCoarse.end();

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
