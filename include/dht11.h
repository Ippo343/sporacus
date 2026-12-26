#pragma once

// DHT11 on a GPIO. One read every 2 s, spread over several update() calls.
//
// Capture is a falling-edge interrupt: the start signal (20 ms) and the frame (5 ms) pass without
// waiting, one pin does both directions with no driver to hand it over to, and only 42 timestamps
// are needed with ~20 us of margin. An edge delayed by a busy interrupt fails the read, never
// corrupts it (timing and checksum), and one failed read is ignored.

#include "dht11-decoder.h"
#include "sensor.h"

class Dht11 : public SensorSource
{
   public:
    explicit Dht11(uint8_t pin) : mPin(pin), mHealth(Dht11Decoder::kTrustedRange) {}

    void begin(uint32_t nowMs);
    void update(uint32_t nowMs) override;
    const SensorReading& reading() const override { return mHealth.reading(); }
    // No read is running, and none starts for `ms`.
    bool idleFor(uint32_t nowMs, uint32_t ms) const;
    // Why the most recent read failed, or None.
    Dht11Decoder::Error lastError() const { return mError; }

   private:
    enum class Step : uint8_t
    {
        Idle,
        Starting,   // holding the line low
        Capturing,  // released, the interrupt is collecting edges
    };

    const uint8_t mPin;
    SensorHealth mHealth;
    Step mStep = Step::Idle;
    uint32_t mStepMs = 0;  // when the current step began
    uint32_t mReadMs = 0;  // when the last read began
    Dht11Decoder::Error mError = Dht11Decoder::Error::None;
};
