#pragma once

// One value kept twice in a Store, so that a half-written or damaged copy falls back to the other.
// A save writes both, one after the other: a cut leaves the old value or the new one.
// A copy: magic, version, sequence, payload length, payload, CRC-16.

#include <cstdint>
#include <cstring>

#include "ring-log.h"
#include "store.h"

class SavedRecord
{
   public:
    static constexpr uint32_t kMaxPayload = 500;

    enum class Load : uint8_t
    {
        Ok,
        Empty,    // never saved
        Damaged,  // saved, and neither copy can be read
    };

    SavedRecord(const char* keyA, const char* keyB) : mKeys{keyA, keyB} {}

    // `payload` holds kMaxPayload. `redundant`: both copies are sound and alike.
    Load load(Store& store, uint8_t* payload, uint32_t& size, bool& redundant)
    {
        uint8_t copy[2][kMaxSize];
        int32_t length[2];
        bool sound[2];
        for (uint32_t i = 0; i < 2; ++i)
        {
            length[i] = store.read(mKeys[i], copy[i], kMaxSize);
            sound[i] = length[i] > 0 && intact(copy[i], static_cast<uint32_t>(length[i]));
        }
        size = 0;
        redundant = false;
        if (!sound[0] && !sound[1])
        {
            // One copy half written and no other: the first save never finished.
            const bool first =
                (length[0] == 0 && length[1] >= 0) || (length[1] == 0 && length[0] >= 0);
            return first ? Load::Empty : Load::Damaged;
        }
        mNewest = !sound[0] || (sound[1] && get32(copy[1] + 2) > get32(copy[0] + 2)) ? 1 : 0;
        mSeq = get32(copy[mNewest] + 2);
        redundant = sound[0] && sound[1] && length[0] == length[1] &&
                    std::memcmp(copy[0], copy[1], static_cast<size_t>(length[0])) == 0;
        size = static_cast<uint32_t>(length[mNewest]) - kOverhead;
        std::memcpy(payload, copy[mNewest] + kHeader, size);
        return Load::Ok;
    }

    bool save(Store& store, const uint8_t* payload, uint32_t size)
    {
        if (size > kMaxPayload) return false;
        uint8_t copy[kMaxSize];
        copy[0] = kMagic;
        copy[1] = kVersion;
        put32(copy + 2, mSeq + 1);
        copy[6] = static_cast<uint8_t>(size);
        copy[7] = static_cast<uint8_t>(size >> 8);
        std::memcpy(copy + kHeader, payload, size);
        const uint16_t crc = crc16(copy, kHeader + size, 0xFFFF);
        copy[kHeader + size] = static_cast<uint8_t>(crc);
        copy[kHeader + size + 1] = static_cast<uint8_t>(crc >> 8);

        // The older one first: the newest stays whole until the other is.
        const uint8_t older = 1 - mNewest;
        if (!store.write(mKeys[older], copy, size + kOverhead)) return false;
        mNewest = older;
        ++mSeq;
        return store.write(mKeys[1 - older], copy, size + kOverhead);
    }

   private:
    static constexpr uint8_t kMagic = 0x5C;
    static constexpr uint8_t kVersion = 1;
    static constexpr uint32_t kHeader = 8;
    static constexpr uint32_t kOverhead = kHeader + 2;
    static constexpr uint32_t kMaxSize = kMaxPayload + kOverhead;

    static bool intact(const uint8_t* copy, uint32_t length)
    {
        if (length < kOverhead || copy[0] != kMagic || copy[1] != kVersion) return false;
        const uint32_t size = static_cast<uint32_t>(copy[6] | (copy[7] << 8));
        if (size != length - kOverhead) return false;
        const uint16_t stored = static_cast<uint16_t>(copy[length - 2] | (copy[length - 1] << 8));
        return crc16(copy, length - 2, 0xFFFF) == stored;
    }

    const char* const mKeys[2];
    uint32_t mSeq = 0;
    uint8_t mNewest = 1;  // so that the first save writes copy 0 first
};
