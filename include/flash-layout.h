#pragma once

// What the firmware expects of partitions/sporacus_4mb.csv; the native tests hold the two together.

#include <cstdint>

namespace FlashLayout
{
constexpr char kHistoryName[] = "history";
constexpr uint8_t kHistorySubtype = 0x40;
constexpr uint32_t kHistorySize = 0x1E0000;

// Areas inside that partition, offsets from its start.
struct Area
{
    uint32_t offset;
    uint32_t size;

    constexpr uint32_t end() const { return offset + size; }
};

constexpr Area kFine{0x000000, 192 * 1024};
constexpr Area kMedium{kFine.end(), 192 * 1024};
constexpr Area kCoarse{kMedium.end(), 448 * 1024};
constexpr Area kEvents{kCoarse.end(), 512 * 1024};
constexpr Area kDiary{kEvents.end(), 64 * 1024};
// 10 reports of 16 KB and one spare, so the oldest goes only once the new one is written.
constexpr Area kReports{kDiary.end(), 176 * 1024};

constexpr bool wholeSectors(const Area& area)
{
    return area.offset % 4096 == 0 && area.size % 4096 == 0 && area.size > 0;
}
static_assert(wholeSectors(kFine) && wholeSectors(kMedium) && wholeSectors(kCoarse) &&
                  wholeSectors(kEvents) && wholeSectors(kDiary) && wholeSectors(kReports),
              "areas are whole sectors");
static_assert(kReports.end() <= kHistorySize, "areas exceed the history partition");
}  // namespace FlashLayout
