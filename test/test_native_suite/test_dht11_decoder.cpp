#include <unity.h>

#include <initializer_list>
#include <vector>

#define TEST_SUITE_NAME "test_dht11_decoder"
#include "../support/registry.h"
#include "dht11-decoder.h"

using Dht11Decoder::Error;
using Dht11Decoder::Frame;

namespace
{
struct Timing
{
    uint32_t response = 160;
    uint32_t zero = 77;
    uint32_t one = 120;
};

// Edge times for five data bytes.
std::vector<uint32_t> edges(std::initializer_list<uint8_t> bytes, const Timing& timing = Timing(),
                            uint32_t start = 1000)
{
    std::vector<uint32_t> times = {start, start + timing.response};
    for (const uint8_t byte : bytes)
        for (int32_t bit = 7; bit >= 0; --bit)
            times.push_back(times.back() + ((byte >> bit) & 1 ? timing.one : timing.zero));
    return times;
}

// With the checksum filled in.
std::vector<uint32_t> frame(uint8_t h, uint8_t hd, uint8_t t, uint8_t td,
                            const Timing& timing = Timing())
{
    return edges({h, hd, t, td, static_cast<uint8_t>(h + hd + t + td)}, timing);
}

std::vector<uint32_t> good(const Timing& timing = Timing()) { return frame(85, 0, 23, 4, timing); }

Frame decode(const std::vector<uint32_t>& e) { return Dht11Decoder::decode(e.data(), e.size()); }

void expect(Error error, const std::vector<uint32_t>& e)
{
    TEST_ASSERT_EQUAL_STRING(Dht11Decoder::errorName(error),
                             Dht11Decoder::errorName(decode(e).error));
}

void expectValues(int16_t temperature, uint16_t humidity, const std::vector<uint32_t>& e)
{
    const Frame f = decode(e);
    TEST_ASSERT_TRUE(f.error == Error::None);
    TEST_ASSERT_EQUAL_INT16(temperature, f.temperatureTenths);
    TEST_ASSERT_EQUAL_UINT16(humidity, f.humidityTenths);
}

// Stretches the period that ends at edge `index`, moving every later edge.
std::vector<uint32_t> withPeriod(std::vector<uint32_t> e, size_t index, uint32_t period)
{
    const uint32_t delta = period - (e[index] - e[index - 1]);
    for (size_t i = index; i < e.size(); ++i) e[i] += delta;
    return e;
}
}  // namespace

TEST(test_decodes_a_frame)
{
    expectValues(234, 850, good());
    expectValues(235, 556, frame(55, 6, 23, 5));
}

TEST(test_decodes_a_negative_temperature) { expectValues(-53, 400, frame(40, 0, 5, 0x83)); }

TEST(test_decodes_across_a_micros_wrap)
{
    expectValues(234, 850, edges({85, 0, 23, 4, 112}, Timing(), UINT32_MAX - 2000));
}

TEST(test_accepts_timing_at_the_tolerance_limits)
{
    expectValues(234, 850, good({135, 60, 101}));
    expectValues(234, 850, good({200, 100, 145}));
}

TEST(test_rejects_timing_outside_the_tolerance)
{
    // Edge 2 ends bit 0 (a zero), edge 3 ends bit 1 (a one).
    expect(Error::BadTiming, withPeriod(good(), 2, 59));
    expect(Error::BadTiming, withPeriod(good(), 3, 146));
    expect(Error::BadTiming, withPeriod(good(), 41, 500));
    expect(Error::BadTiming, withPeriod(good(), 1, 134));
    expect(Error::BadTiming, withPeriod(good(), 1, 201));
}

TEST(test_tolerates_one_stray_edge_before_the_response)
{
    std::vector<uint32_t> e = good();
    e.insert(e.begin(), 970);
    expectValues(234, 850, e);
}

TEST(test_rejects_silence)
{
    TEST_ASSERT_TRUE(Dht11Decoder::decode(nullptr, 0).error == Error::NoResponse);
}

TEST(test_rejects_every_truncation)
{
    const std::vector<uint32_t> whole = good();
    for (size_t n = 1; n < whole.size(); ++n)
        expect(Error::Truncated, std::vector<uint32_t>(whole.begin(), whole.begin() + n));
}

TEST(test_rejects_a_missed_edge)
{
    std::vector<uint32_t> e = good();
    e.erase(e.begin() + 20);
    expect(Error::Truncated, e);
}

TEST(test_rejects_a_glitch_inside_the_frame)
{
    std::vector<uint32_t> e = good();
    e.insert(e.begin() + 20, e[19] + 10);
    expect(Error::BadTiming, e);
}

TEST(test_rejects_a_trailing_edge)
{
    std::vector<uint32_t> e = good();
    e.push_back(e.back() + 100);
    expect(Error::BadTiming, e);
}

TEST(test_rejects_a_flood_of_edges)
{
    std::vector<uint32_t> e = good();
    while (e.size() < Dht11Decoder::kCaptureSize) e.push_back(e.back() + 10);
    expect(Error::ExtraEdges, e);
}

TEST(test_rejects_a_bad_checksum) { expect(Error::BadChecksum, edges({85, 0, 23, 4, 113})); }

TEST(test_rejects_any_single_flipped_bit)
{
    for (size_t bit = 0; bit < Dht11Decoder::kBits; ++bit)
    {
        const std::vector<uint32_t> e = good();
        const uint32_t period = e[bit + 2] - e[bit + 1];
        expect(Error::BadChecksum, withPeriod(e, bit + 2, period == 77 ? 120 : 77));
    }
}

// 99 + 9 + 20 + 128 = 256, sent as 0.
TEST(test_checksum_keeps_only_the_low_byte)
{
    expectValues(-200, 999, edges({99, 9, 20, 0x80, 0}));
}

TEST(test_accepts_the_plausible_extremes)
{
    expectValues(600, 1000, frame(100, 0, 60, 0));
    expectValues(-200, 1, frame(0, 1, 20, 0x80));
}

TEST(test_rejects_implausible_values)
{
    expect(Error::Implausible, frame(0, 0, 0, 0));  // checksum holds
    expect(Error::Implausible, frame(100, 1, 20, 0));
    expect(Error::Implausible, frame(50, 0, 60, 1));
    expect(Error::Implausible, frame(50, 0, 20, 0x81));  // -20.1
    expect(Error::Implausible, frame(50, 10, 20, 0));
    expect(Error::Implausible, frame(50, 0, 20, 10));
    expect(Error::Implausible, frame(255, 255, 255, 255));
}

// An interrupt served late, as when the radio is busy: a failed read is fine, a wrong one is not.
TEST(test_a_late_edge_never_changes_the_values)
{
    for (uint32_t humidity = 20; humidity <= 95; ++humidity)
    {
        const std::vector<uint32_t> clean =
            frame(static_cast<uint8_t>(humidity), 0, 23, static_cast<uint8_t>(humidity % 10));
        const Frame right = decode(clean);
        for (size_t edge = 0; edge < clean.size(); ++edge)
            for (uint32_t late = 1; late < 60; ++late)
            {
                std::vector<uint32_t> e = clean;
                e[edge] += late;
                const Frame got = decode(e);
                if (got.error != Error::None) continue;
                TEST_ASSERT_EQUAL_INT16(right.temperatureTenths, got.temperatureTenths);
                TEST_ASSERT_EQUAL_UINT16(right.humidityTenths, got.humidityTenths);
            }
    }
}
