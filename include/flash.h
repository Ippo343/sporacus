#pragma once

// NOR flash as the history store sees it: erased is 0xFF, programming only clears bits.

#include <cstdint>

class Flash
{
   public:
    static constexpr uint32_t kSectorSize = 4096;

    virtual ~Flash() = default;
    virtual bool read(uint32_t address, void* data, uint32_t size) = 0;
    virtual bool program(uint32_t address, const void* data, uint32_t size) = 0;
    // The sector starting at `address`.
    virtual bool erase(uint32_t address) = 0;
};
