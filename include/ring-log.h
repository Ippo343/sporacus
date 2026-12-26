#pragma once

// A ring of sectors holding fixed-size slots. Each sector starts with a header carrying a sequence
// number, so the order survives wrap-around and restarts. What is in a slot, and whether it is
// intact, is the caller's business. One sector ahead of the newest is kept erased. A sector that
// will not erase holds the log up, with nothing older lost, until it does.

#include <cstdint>
#include <cstring>

#include "flash-layout.h"
#include "flash.h"

inline uint16_t crc16(const uint8_t* data, uint32_t size, uint16_t seed = 0xFFFF)
{
    uint16_t crc = seed;
    for (uint32_t i = 0; i < size; ++i)
    {
        crc = static_cast<uint16_t>(crc ^ (data[i] << 8));
        for (uint32_t bit = 0; bit < 8; ++bit)
            crc = static_cast<uint16_t>(crc & 0x8000 ? (crc << 1) ^ 0x1021 : crc << 1);
    }
    return crc;
}

inline void put32(uint8_t* to, uint32_t value)
{
    for (uint32_t i = 0; i < 4; ++i) to[i] = static_cast<uint8_t>(value >> (8 * i));
}

inline uint32_t get32(const uint8_t* from)
{
    uint32_t value = 0;
    for (uint32_t i = 0; i < 4; ++i) value |= static_cast<uint32_t>(from[i]) << (8 * i);
    return value;
}

class RingLog
{
   public:
    static constexpr uint8_t kVersion = 1;
    // magic, version, tier, seq, 6 bytes of ones (room for clearing, later), crc.
    static constexpr uint32_t kHeaderSize = 16;
    static constexpr uint32_t kMaxSlotSize = 16;

    static constexpr uint32_t slotsPerSector(uint32_t slotSize)
    {
        return (Flash::kSectorSize - kHeaderSize) / slotSize;
    }

    RingLog(Flash& flash, const FlashLayout::Area& area, uint8_t tier, uint8_t slotSize)
        : mFlash(flash),
          mBase(area.offset),
          mSectors(area.size / Flash::kSectorSize),
          mTier(tier),
          mSlotSize(slotSize)
    {
    }

    // Reads the headers and the newest sector.
    void mount()
    {
        mSeq = 0;
        mHead = 0;
        mSpareReady = false;
        mEraseFailed = false;
        for (uint32_t i = 0; i < mSectors; ++i)
        {
            const uint32_t seq = sectorSeq(i);
            if (seq <= mSeq) continue;
            mSeq = seq;
            mSector = i;
        }
        if (mSeq == 0) return;
        // Writing resumes after the last slot that is not blank: a cut write leaves a dead one.
        uint8_t slot[kMaxSlotSize];
        for (uint32_t i = slots(); i > 0; --i)
        {
            if (!readSlots(mSector, i - 1, slot, 1) || !blank(slot, mSlotSize))
            {
                mHead = i;
                break;
            }
        }
    }

    bool fits(uint32_t count) const { return mSeq != 0 && mHead + count <= slots(); }

    // `count` slots, together in one sector.
    bool append(const uint8_t* data, uint32_t count)
    {
        if (!fits(count) && !openSector()) return false;
        const uint32_t address = slotAddress(mSector, mHead);
        mHead += count;  // spent even if the write fails
        return mFlash.program(address, data, count * mSlotSize);
    }

    // Erases the sector the log will move into, if it is not blank yet. True if it tried to.
    bool prepare()
    {
        if (mSpareReady) return false;
        const uint32_t next = nextSector();
        if (sectorBlank(next))
        {
            mSpareReady = true;
            return false;
        }
        mSpareReady = mFlash.erase(sectorAddress(next));
        mEraseFailed = !mSpareReady;
        return true;
    }

    // 0 while the log is empty.
    uint32_t newestSeq() const { return mSeq; }
    uint32_t head() const { return mHead; }
    uint32_t sectors() const { return mSectors; }
    uint32_t slots() const { return slotsPerSector(mSlotSize); }
    // Where `seq` is, if it has not been overwritten. seq is at most newestSeq().
    uint32_t sectorOf(uint32_t seq) const
    {
        return (mSector + mSectors - (mSeq - seq) % mSectors) % mSectors;
    }
    bool holds(uint32_t seq) const
    {
        return seq != 0 && seq <= mSeq && mSeq - seq < mSectors && sectorSeq(sectorOf(seq)) == seq;
    }

    bool readSlots(uint32_t sector, uint32_t slot, uint8_t* to, uint32_t count) const
    {
        return mFlash.read(slotAddress(sector, slot), to, count * mSlotSize);
    }

   private:
    static constexpr uint16_t kMagic = 0x5053;

    uint32_t sectorAddress(uint32_t sector) const { return mBase + sector * Flash::kSectorSize; }
    uint32_t slotAddress(uint32_t sector, uint32_t slot) const
    {
        return sectorAddress(sector) + kHeaderSize + slot * mSlotSize;
    }
    uint32_t nextSector() const { return mSeq == 0 ? 0 : (mSector + 1) % mSectors; }

    static bool blank(const uint8_t* data, uint32_t size)
    {
        for (uint32_t i = 0; i < size; ++i)
            if (data[i] != 0xFF) return false;
        return true;
    }

    bool sectorBlank(uint32_t sector) const
    {
        uint8_t chunk[256];
        for (uint32_t at = 0; at < Flash::kSectorSize; at += sizeof(chunk))
        {
            if (!mFlash.read(sectorAddress(sector) + at, chunk, sizeof(chunk))) return false;
            if (!blank(chunk, sizeof(chunk))) return false;
        }
        return true;
    }

    void encodeHeader(uint8_t* header, uint32_t seq) const
    {
        std::memset(header, 0xFF, kHeaderSize);
        header[0] = static_cast<uint8_t>(kMagic);
        header[1] = static_cast<uint8_t>(kMagic >> 8);
        header[2] = kVersion;
        header[3] = mTier;
        put32(header + 4, seq);
        const uint16_t crc = crc16(header, kHeaderSize - 2);
        header[14] = static_cast<uint8_t>(crc);
        header[15] = static_cast<uint8_t>(crc >> 8);
    }

    // 0 for anything that is not a sound header of this log and version.
    uint32_t sectorSeq(uint32_t sector) const
    {
        uint8_t header[kHeaderSize];
        if (!mFlash.read(sectorAddress(sector), header, sizeof(header))) return 0;
        uint8_t expected[kHeaderSize];
        const uint32_t seq = get32(header + 4);
        encodeHeader(expected, seq);
        return std::memcmp(header, expected, sizeof(header)) == 0 ? seq : 0;
    }

    bool openSector()
    {
        // After a failed erase only prepare() tries again: the caller times that one.
        if (!mSpareReady && !mEraseFailed) prepare();
        if (!mSpareReady) return false;
        const uint32_t next = nextSector();
        uint8_t header[kHeaderSize];
        encodeHeader(header, mSeq + 1);
        mSpareReady = false;
        if (!mFlash.program(sectorAddress(next), header, sizeof(header))) return false;
        mSector = next;
        mSeq += 1;
        mHead = 0;
        return true;
    }

    Flash& mFlash;
    const uint32_t mBase;
    const uint32_t mSectors;
    const uint8_t mTier;
    const uint8_t mSlotSize;
    uint32_t mSector = 0;  // the newest
    uint32_t mSeq = 0;
    uint32_t mHead = 0;  // next free slot
    bool mSpareReady = false;
    bool mEraseFailed = false;
};
