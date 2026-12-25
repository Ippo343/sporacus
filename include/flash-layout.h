#pragma once

// What the firmware expects of partitions/sporacus_4mb.csv; the native tests hold the two together.

#include <cstdint>

namespace FlashLayout
{
constexpr char kHistoryName[] = "history";
constexpr uint8_t kHistorySubtype = 0x40;
constexpr uint32_t kHistorySize = 0x1E0000;
}  // namespace FlashLayout
