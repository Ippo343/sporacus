#pragma once

// NOR flash in RAM. Power can fail after any byte of a program and part way through an erase; from
// then on nothing changes until powerOn().

#include <cstdint>
#include <cstring>
#include <vector>

#include "flash.h"

class FakeFlash : public Flash
{
   public:
    // How an interrupted erase leaves its sector.
    enum class Torn : uint8_t
    {
        Head,  // the first bytes erased
        Tail,
        Speckled,  // random bits of every byte erased
    };

    struct Outcome
    {
        bool died;
        bool cutInErase;
    };

    explicit FakeFlash(uint32_t size) : bytes(size, 0xFF) {}

    bool read(uint32_t address, void* data, uint32_t size) override
    {
        if (dead || address + size > bytes.size()) return false;
        std::memcpy(data, bytes.data() + address, size);
        return true;
    }

    bool program(uint32_t address, const void* data, uint32_t size) override
    {
        if (dead || address + size > bytes.size()) return false;
        const uint8_t* from = static_cast<const uint8_t*>(data);
        for (uint32_t i = 0; i < size; ++i)
        {
            if (budget == 0)
            {
                // The byte being programmed gets only some of its bits cleared.
                bytes[address + i] &= static_cast<uint8_t>(from[i] | random());
                dead = true;
                return false;
            }
            --budget;
            ++programmed;
            if ((bytes[address + i] & from[i]) != from[i]) ++overwrites;
            bytes[address + i] &= from[i];
        }
        return true;
    }

    // An erase costs one unit of the budget.
    bool erase(uint32_t address) override
    {
        if (dead || address % kSectorSize != 0 || address + kSectorSize > bytes.size())
            return false;
        ++erases;
        if (address == flakySector)
        {
            flakySector = UINT32_MAX;
            return false;
        }
        if (address == badSector)
        {
            ++badErases;
            return false;
        }
        if (budget == 0)
        {
            cutInErase = true;
            for (uint32_t i = 0; i < kSectorSize; ++i)
            {
                uint8_t& byte = bytes[address + i];
                if (torn == Torn::Speckled)
                    byte |= static_cast<uint8_t>(random());
                else if ((i < tornBytes) == (torn == Torn::Head))
                    byte = 0xFF;
            }
            dead = true;
            return false;
        }
        --budget;
        std::memset(bytes.data() + address, 0xFF, kSectorSize);
        return true;
    }

    // Every way of leaving an erase half done; a cut program looks the same under all of them.
    template <typename Try>
    static void everyCut(Try attempt)
    {
        struct Variant
        {
            Torn torn;
            uint32_t tornBytes;
        };
        const Variant variants[] = {{Torn::Speckled, 0}, {Torn::Head, 1},    {Torn::Head, 16},
                                    {Torn::Head, 200},   {Torn::Head, 4095}, {Torn::Tail, 1},
                                    {Torn::Tail, 16},    {Torn::Tail, 4095}};
        std::vector<uint32_t> erases;
        for (uint32_t cut = 0;; ++cut)
        {
            const Outcome outcome = attempt(cut, variants[0].torn, variants[0].tornBytes);
            if (outcome.cutInErase) erases.push_back(cut);
            if (!outcome.died) break;
        }
        for (uint32_t i = 1; i < 8; ++i)
            for (const uint32_t cut : erases) attempt(cut, variants[i].torn, variants[i].tornBytes);
    }

    // Cuts the power after `units` more programmed bytes or erases.
    void cutAfter(uint32_t units) { budget = units; }
    void powerOn()
    {
        dead = false;
        cutInErase = false;
        budget = UINT32_MAX;
    }

    std::vector<uint8_t> bytes;
    uint32_t budget = UINT32_MAX;
    bool dead = false;
    bool cutInErase = false;
    uint32_t badSector = UINT32_MAX;  // its erase fails, with the power on
    uint32_t badErases = 0;
    uint32_t flakySector = UINT32_MAX;  // its next erase fails, only that one
    uint32_t erases = 0;                // attempts
    Torn torn = Torn::Head;
    uint32_t tornBytes = 100;
    uint32_t programmed = 0;
    uint32_t overwrites = 0;  // programs that tried to set a cleared bit

   private:
    uint32_t random()
    {
        mSeed = mSeed * 1103515245 + 12345;
        return mSeed >> 16;
    }
    uint32_t mSeed = 1;
};
