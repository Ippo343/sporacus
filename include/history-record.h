#pragma once

// The tiers and what their slots hold. A mark says which boot the data after it belongs to, from
// which uptime, and the unix time of that boot's start if known; data records follow one period
// apart, so they carry no time of their own. A data record's checksum is seeded with its mark's:
// it cannot be read against any other.

#include <cstdint>
#include <cstring>

#include "flash-layout.h"
#include "ring-log.h"

// One period of one tier.
struct Sample
{
    bool valid = false;  // false: no reading; the run times still count
    bool below = false;  // humidity was below the sensor's range at some point
    bool above = false;
    int16_t temperatureMin = 0;  // tenths of degrees C; fine and medium keep the average only
    int16_t temperature = 0;
    int16_t temperatureMax = 0;
    uint16_t humidityMin = 0;  // tenths of % RH
    uint16_t humidity = 0;
    uint16_t humidityMax = 0;
    uint16_t fansS = 0;
    uint16_t misterS = 0;
};

enum class Tier : uint8_t
{
    Fine,
    Medium,
    Coarse,
};

constexpr uint32_t kTiers = 3;
constexpr uint32_t kMarkSize = 16;

struct TierSpec
{
    FlashLayout::Area area;
    uint32_t periodS;
    uint8_t slotSize;
    bool extremes;

    constexpr uint32_t markSlots() const { return kMarkSize / slotSize; }
    // What is surely there: one sector is erased ahead and the newest may be empty.
    constexpr uint32_t capacityS() const
    {
        return (area.size / Flash::kSectorSize - 2) *
               (RingLog::slotsPerSector(slotSize) - markSlots()) * periodS;
    }
};

constexpr TierSpec kTierSpecs[kTiers] = {
    {FlashLayout::kFine, 5, 8, false},
    {FlashLayout::kMedium, 60, 8, false},
    {FlashLayout::kCoarse, 600, 16, true},
};

constexpr const TierSpec& spec(Tier tier) { return kTierSpecs[static_cast<uint32_t>(tier)]; }

static_assert(spec(Tier::Fine).slotSize <= RingLog::kMaxSlotSize &&
                  spec(Tier::Medium).slotSize <= RingLog::kMaxSlotSize &&
                  spec(Tier::Coarse).slotSize <= RingLog::kMaxSlotSize,
              "RingLog::mount() reads a slot into a buffer of that size");
static_assert(spec(Tier::Fine).capacityS() >= 24 * 3600, "fine holds less than a day");
static_assert(spec(Tier::Medium).capacityS() >= 14 * 86400, "medium holds less than 14 days");
static_assert(spec(Tier::Coarse).capacityS() >= 182 * 86400, "coarse holds less than 182 days");

namespace HistoryRecord
{
constexpr uint8_t kMark = 0xA1;
constexpr uint8_t kData = 0xD4;
constexpr int32_t kTemperatureOffset = 400;  // stored as tenths + this, -40.0 to 164.7 C

struct Mark
{
    uint32_t boot;
    uint32_t uptimeS;  // of the first data record after it
    uint32_t offset;   // unix time = offset + uptime; 0 = unknown
};

// Never 0xFFFF, so a record cut short of its checksum cannot pass.
inline uint16_t checksum(const uint8_t* data, uint32_t size, uint16_t seed)
{
    const uint16_t crc = crc16(data, size, seed);
    return crc == 0xFFFF ? 0 : crc;
}

inline void seal(uint8_t* slot, uint32_t size, uint16_t seed)
{
    const uint16_t crc = checksum(slot, size - 2, seed);
    slot[size - 2] = static_cast<uint8_t>(crc);
    slot[size - 1] = static_cast<uint8_t>(crc >> 8);
}

inline uint16_t stored(const uint8_t* slot, uint32_t size)
{
    return static_cast<uint16_t>(slot[size - 2] | (slot[size - 1] << 8));
}

inline bool intact(const uint8_t* slot, uint32_t size, uint16_t seed)
{
    return checksum(slot, size - 2, seed) == stored(slot, size);
}

// Returns the seed for the data that follows.
inline uint16_t encodeMark(uint8_t* to, const Mark& mark)
{
    to[0] = kMark;
    to[1] = 0;
    put32(to + 2, mark.boot);
    put32(to + 6, mark.uptimeS);
    put32(to + 10, mark.offset);
    seal(to, kMarkSize, 0xFFFF);
    return stored(to, kMarkSize);
}

inline bool decodeMark(const uint8_t* from, Mark& mark, uint16_t& seed)
{
    if (from[0] != kMark || !intact(from, kMarkSize, 0xFFFF)) return false;
    mark = {get32(from + 2), get32(from + 6), get32(from + 10)};
    seed = stored(from, kMarkSize);
    return true;
}

// Bit fields, least significant first.
class Bits
{
   public:
    explicit Bits(uint8_t* bytes) : mBytes(bytes) {}
    void put(uint32_t value, uint32_t width)
    {
        for (uint32_t i = 0; i < width; ++i, ++mAt)
            if (value >> i & 1) mBytes[mAt / 8] |= static_cast<uint8_t>(1 << (mAt % 8));
    }
    uint32_t get(uint32_t width)
    {
        uint32_t value = 0;
        for (uint32_t i = 0; i < width; ++i, ++mAt)
            value |= static_cast<uint32_t>(mBytes[mAt / 8] >> (mAt % 8) & 1) << i;
        return value;
    }

   private:
    uint8_t* const mBytes;
    uint32_t mAt = 0;
};

inline uint32_t packTemperature(int16_t tenths)
{
    const int32_t value = tenths + kTemperatureOffset;
    return static_cast<uint32_t>(value < 0 ? 0 : value > 2047 ? 2047 : value);
}

inline int16_t unpackTemperature(uint32_t value)
{
    return static_cast<int16_t>(static_cast<int32_t>(value) - kTemperatureOffset);
}

// A data slot of 8 bytes (no extremes) or 16.
inline void encodeData(uint8_t* to, const TierSpec& tier, const Sample& sample, uint16_t seed)
{
    std::memset(to, 0, tier.slotSize);
    to[0] = kData;
    Bits bits(to + 1);
    bits.put(sample.valid, 1);
    bits.put(sample.below, 1);
    bits.put(sample.above, 1);
    const uint32_t runWidth = tier.extremes ? 10 : 6;  // up to 1023 s and 63 s
    bits.put(sample.fansS, runWidth);
    bits.put(sample.misterS, runWidth);
    bits.put(packTemperature(sample.temperature), 11);
    bits.put(sample.humidity, 10);
    if (tier.extremes)
    {
        bits.put(packTemperature(sample.temperatureMin), 11);
        bits.put(packTemperature(sample.temperatureMax), 11);
        bits.put(sample.humidityMin, 10);
        bits.put(sample.humidityMax, 10);
    }
    seal(to, tier.slotSize, seed);
}

inline bool decodeData(uint8_t* from, const TierSpec& tier, uint16_t seed, Sample& sample)
{
    if (from[0] != kData || !intact(from, tier.slotSize, seed)) return false;
    Bits bits(from + 1);
    sample.valid = bits.get(1) != 0;
    sample.below = bits.get(1) != 0;
    sample.above = bits.get(1) != 0;
    const uint32_t runWidth = tier.extremes ? 10 : 6;
    sample.fansS = static_cast<uint16_t>(bits.get(runWidth));
    sample.misterS = static_cast<uint16_t>(bits.get(runWidth));
    sample.temperature = unpackTemperature(bits.get(11));
    sample.humidity = static_cast<uint16_t>(bits.get(10));
    sample.temperatureMin = sample.temperatureMax = sample.temperature;
    sample.humidityMin = sample.humidityMax = sample.humidity;
    if (tier.extremes)
    {
        sample.temperatureMin = unpackTemperature(bits.get(11));
        sample.temperatureMax = unpackTemperature(bits.get(11));
        sample.humidityMin = static_cast<uint16_t>(bits.get(10));
        sample.humidityMax = static_cast<uint16_t>(bits.get(10));
    }
    return true;
}
}  // namespace HistoryRecord
