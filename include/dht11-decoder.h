#pragma once

// Turns the times of the falling edges a DHT11 puts on its data line into a reading.
//
// After the host releases the line the sensor makes 42 falling edges: the first two span the
// response (80 us low, 80 us high), then each of the 40 bits is one period (50 us low, then high
// for 27 us = 0 or 70 us = 1), most significant bit first.

#include <cstddef>
#include <cstdint>

#include "sensor.h"

namespace Dht11Decoder
{
constexpr TrustedRange kTrustedRange = {200, 900};

constexpr size_t kBits = 40;
constexpr size_t kEdges = kBits + 2;
// Room to see that there were too many.
constexpr size_t kCaptureSize = kEdges + 6;

constexpr uint32_t kResponseMinUs = 135;
constexpr uint32_t kResponseMaxUs = 200;
constexpr uint32_t kZeroMinUs = 60;
constexpr uint32_t kOneMinUs = 101;
constexpr uint32_t kOneMaxUs = 145;

enum class Error : uint8_t
{
    None,
    NoResponse,
    Truncated,
    ExtraEdges,
    BadTiming,
    BadChecksum,
    Implausible,
};

struct Frame
{
    Error error;
    int16_t temperatureTenths;
    uint16_t humidityTenths;
};

inline const char* errorName(Error error)
{
    switch (error)
    {
        case Error::None:
            return "none";
        case Error::NoResponse:
            return "no response";
        case Error::Truncated:
            return "truncated";
        case Error::ExtraEdges:
            return "extra edges";
        case Error::BadTiming:
            return "bad timing";
        case Error::BadChecksum:
            return "bad checksum";
        case Error::Implausible:
            return "implausible";
    }
    return "?";
}

// Times in microseconds, which may wrap.
inline Frame decode(const uint32_t* edgeUs, size_t count)
{
    if (count == 0) return {Error::NoResponse, 0, 0};
    if (count < kEdges) return {Error::Truncated, 0, 0};
    // One stray edge is tolerated ahead of the response: releasing the line can ring.
    if (count > kEdges + 1) return {Error::ExtraEdges, 0, 0};
    edgeUs += count - kEdges;

    const uint32_t response = edgeUs[1] - edgeUs[0];
    if (response < kResponseMinUs || response > kResponseMaxUs) return {Error::BadTiming, 0, 0};

    uint8_t data[kBits / 8] = {};
    for (size_t i = 0; i < kBits; ++i)
    {
        const uint32_t period = edgeUs[i + 2] - edgeUs[i + 1];
        if (period < kZeroMinUs || period > kOneMaxUs) return {Error::BadTiming, 0, 0};
        data[i / 8] = static_cast<uint8_t>((data[i / 8] << 1) | (period >= kOneMinUs ? 1 : 0));
    }
    if (static_cast<uint8_t>(data[0] + data[1] + data[2] + data[3]) != data[4])
        return {Error::BadChecksum, 0, 0};

    // Integer and decimal byte each; bit 7 of the temperature's decimal byte is the minus sign.
    const uint8_t temperatureDecimal = data[3] & 0x7F;
    if (data[1] > 9 || temperatureDecimal > 9) return {Error::Implausible, 0, 0};
    const int32_t humidity = data[0] * 10 + data[1];
    int32_t temperature = data[2] * 10 + temperatureDecimal;
    if (data[3] & 0x80) temperature = -temperature;
    // 0 %RH is what an all-zero frame says, and its checksum holds.
    if (humidity == 0 || humidity > 1000 || temperature < -200 || temperature > 600)
        return {Error::Implausible, 0, 0};
    return {Error::None, static_cast<int16_t>(temperature), static_cast<uint16_t>(humidity)};
}
}  // namespace Dht11Decoder
