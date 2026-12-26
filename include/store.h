#pragma once

// Named blobs that outlive a power cut: NVS on the board, RAM in the tests.

#include <cstdint>

class Store
{
   public:
    virtual ~Store() = default;
    // The length read; 0 if there is nothing under that name, -1 if there is but it cannot be had.
    virtual int32_t read(const char* key, uint8_t* to, uint32_t size) = 0;
    virtual bool write(const char* key, const uint8_t* data, uint32_t size) = 0;
};
