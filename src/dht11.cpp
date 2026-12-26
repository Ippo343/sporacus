#include "dht11.h"

#include <Arduino.h>

namespace
{
constexpr uint32_t kReadIntervalMs = 2000;
constexpr uint32_t kStartLowMs = 20;  // at least 18
constexpr uint32_t kFrameMs = 10;     // a frame is over in 5

// One sensor, so one buffer.
volatile uint32_t sEdgeUs[Dht11Decoder::kCaptureSize];
volatile uint32_t sEdgeCount = 0;

void IRAM_ATTR onFallingEdge()
{
    if (sEdgeCount < Dht11Decoder::kCaptureSize) sEdgeUs[sEdgeCount++] = micros();
}
}  // namespace

void Dht11::begin(uint32_t nowMs)
{
    pinMode(mPin, OUTPUT_OPEN_DRAIN | PULLUP);
    digitalWrite(mPin, HIGH);  // released
    mReadMs = nowMs;           // the sensor needs a moment after power-up
}

bool Dht11::idleFor(uint32_t nowMs, uint32_t ms) const
{
    return mStep == Step::Idle && nowMs - mReadMs + ms <= kReadIntervalMs;
}

void Dht11::update(uint32_t nowMs)
{
    mHealth.tick(nowMs);
    switch (mStep)
    {
        case Step::Idle:
            if (nowMs - mReadMs < kReadIntervalMs) return;
            digitalWrite(mPin, LOW);
            mReadMs = mStepMs = nowMs;
            mStep = Step::Starting;
            return;
        case Step::Starting:
            if (nowMs - mStepMs < kStartLowMs) return;
            sEdgeCount = 0;
            attachInterrupt(mPin, onFallingEdge, FALLING);
            digitalWrite(mPin, HIGH);
            mStepMs = nowMs;
            mStep = Step::Capturing;
            return;
        case Step::Capturing:
        {
            if (nowMs - mStepMs < kFrameMs) return;
            detachInterrupt(mPin);
            mStep = Step::Idle;
            uint32_t edges[Dht11Decoder::kCaptureSize];
            const uint32_t count = sEdgeCount;
            for (uint32_t i = 0; i < count; ++i) edges[i] = sEdgeUs[i];
            const Dht11Decoder::Frame frame = Dht11Decoder::decode(edges, count);
            mError = frame.error;
            if (frame.error == Dht11Decoder::Error::None)
                mHealth.success(nowMs, frame.temperatureTenths, frame.humidityTenths);
            else
                mHealth.failure(nowMs);
            return;
        }
    }
}
