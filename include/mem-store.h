#pragma once

// A Store in RAM for the host: power can fail during any write, leaving that blob in any state, and
// nothing changes afterwards until powerOn(). NVS itself is kinder than this.

#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "store.h"

class MemStore : public Store
{
   public:
    enum class Torn : uint8_t
    {
        Old,    // not written
        Mixed,  // the new value's first half over the old
        Short,  // cut off
        Junk,
        Whole,  // written, but the power went before anyone heard
    };
    static constexpr uint32_t kTorn = 5;

    int32_t read(const char* key, uint8_t* to, uint32_t size) override
    {
        const auto found = blobs.find(key);
        if (found == blobs.end()) return 0;
        const std::vector<uint8_t>& blob = found->second;
        if (blob.empty() || blob.size() > size) return -1;
        std::memcpy(to, blob.data(), blob.size());
        return static_cast<int32_t>(blob.size());
    }

    bool write(const char* key, const uint8_t* data, uint32_t size) override
    {
        if (dead) return false;
        ++writes;
        if (writesLeft == 0)
        {
            dead = true;
            if (torn != Torn::Old) tear(blobs[key], data, size);
            return false;
        }
        --writesLeft;
        blobs[key].assign(data, data + size);
        return true;
    }

    void powerOn()
    {
        dead = false;
        writesLeft = UINT32_MAX;
    }

    std::map<std::string, std::vector<uint8_t>> blobs;
    uint32_t writes = 0;
    uint32_t writesLeft = UINT32_MAX;  // the write after these is the one cut
    Torn torn = Torn::Mixed;
    bool dead = false;

   private:
    void tear(std::vector<uint8_t>& blob, const uint8_t* data, uint32_t size)
    {
        switch (torn)
        {
            case Torn::Old:
                return;
            case Torn::Mixed:
                blob.resize(size);
                std::memcpy(blob.data(), data, size / 2);
                return;
            case Torn::Short:
                blob.assign(data, data + size / 2);
                return;
            case Torn::Junk:
                blob.assign(size, 0xA5);
                return;
            case Torn::Whole:
                blob.assign(data, data + size);
                return;
        }
    }
};
