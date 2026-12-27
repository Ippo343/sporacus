#pragma once

// A DHT11 for the simulator, in two halves. SensorElement is the part out in the box: lag, noise,
// offset, saturation, death. SimDht11 is the driver on the board, lost at a power cut, and judges
// health exactly like the real one. The numbers are guesses like the box's.

#include <cmath>
#include <cstdint>

#include "box-model.h"
#include "dht11-decoder.h"
#include "sensor.h"

// xorshift32: the same numbers on every host.
struct SimRandom
{
    uint32_t state;
    explicit SimRandom(uint32_t seed) : state(seed ? seed : 1) {}
    double next()  // 0 to 1
    {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return state / 4294967296.0;
    }
};

struct SensorElement
{
    double lagSeconds = 15;  // PLAN.md: 6 to 30 s for two thirds of a change
    double offsetRh = 0;
    double noiseRh = 0.7;      // either way, before rounding
    double saturationRh = 95;  // never reads higher, though trusted only to 90
    double floorRh = 20;
    double dropoutChance = 0;  // of one read
    bool dead = false;         // every read fails
    bool held = false;         // reads `hold` as it is, whatever the box does
    AirState hold = {0, 0};

    AirState felt = {55, 21};
    SimRandom random;

    explicit SensorElement(uint32_t seed) : random(seed) {}

    void step(double seconds, const AirState& air)
    {
        const double share = 1 - std::exp(-seconds / lagSeconds);
        felt.humidity += (air.humidity - felt.humidity) * share;
        felt.temperature += (air.temperature - felt.temperature) * share;
    }

    // Tenths, in the DHT11's whole percent. False: the read failed.
    bool read(int16_t& temperatureTenths, uint16_t& humidityTenths)
    {
        const bool dropped = random.next() < dropoutChance;
        const double noise = (random.next() * 2 - 1) * noiseRh;
        if (dead || dropped) return false;
        double rh = felt.humidity + offsetRh + noise;
        rh = rh > saturationRh ? saturationRh : rh < floorRh ? floorRh : rh;
        if (held) rh = hold.humidity;
        humidityTenths = static_cast<uint16_t>(std::lround(rh) * 10);
        temperatureTenths =
            static_cast<int16_t>(std::lround((held ? hold.temperature : felt.temperature) * 10));
        return true;
    }
};

class SimDht11 : public SensorSource
{
   public:
    static constexpr uint32_t kReadIntervalMs = 2000;

    explicit SimDht11(SensorElement& element)
        : mElement(element), mHealth(Dht11Decoder::kTrustedRange)
    {
    }

    void update(uint32_t nowMs) override
    {
        if (!connected) return;  // no wiring: the board reads no pin
        mHealth.tick(nowMs);
        if (!mStarted)
        {
            mStarted = true;
            mReadMs = nowMs;
        }
        if (nowMs - mReadMs < kReadIntervalMs) return;
        mReadMs = nowMs;
        int16_t temperature = 0;
        uint16_t humidity = 0;
        if (mElement.read(temperature, humidity))
            mHealth.success(nowMs, temperature, humidity);
        else
            mHealth.failure(nowMs);
    }
    const SensorReading& reading() const override { return mHealth.reading(); }
    // The next update reads at once: the simulator's page changed something.
    void readNow() { mReadMs -= kReadIntervalMs; }
    bool connected = true;

   private:
    SensorElement& mElement;
    SensorHealth mHealth;
    bool mStarted = false;
    uint32_t mReadMs = 0;
};
