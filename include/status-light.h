#pragma once

// PLAN.md "Status light", the "Lively" design: what the RGB LED shows, as a colour for a time.
// Pure; src/led.cpp puts it on the pin.

#include <cmath>
#include <cstdint>

#include "control.h"

struct Rgb
{
    uint8_t r = 0;
    uint8_t g = 0;
    uint8_t b = 0;
    bool operator==(const Rgb& o) const { return r == o.r && g == o.g && b == o.b; }
};

namespace StatusLight
{
constexpr int32_t kLowPercent = 10;  // red and amber never go below it

inline const char* name(Light light)
{
    constexpr const char* kNames[] = {"fault", "attention", "ap",  "misting",
                                      "fans",  "no-grow",   "good"};
    static_assert(sizeof(kNames) / sizeof(*kNames) == static_cast<uint32_t>(Light::Good) + 1);
    return kNames[static_cast<uint8_t>(light)];
}

// The topmost that applies, unless a preview is on.
inline Light state(const Control& control, bool accessPoint)
{
    if (control.lightPreview.running()) return control.previewLight;
    const Alerts& alerts = control.alerts;
    for (const Fault fault :
         {Fault::SensorFailed, Fault::TankEmpty, Fault::CrashLoop, Fault::StorageDamaged})
        if (alerts.active(fault)) return Light::Fault;
    for (const Fault fault : {Fault::TooCold, Fault::TooHot, Fault::TooDry})
        if (alerts.active(fault)) return Light::Attention;
    if (accessPoint) return Light::AccessPoint;
    if (control.outputs().mister) return Light::Misting;
    if (control.outputs().fans) return Light::Fans;
    return control.grow ? Light::Good : Light::NoGrow;
}

// `brightness` is in percent, 0 to 100.
inline Rgb colour(Light light, uint32_t nowMs, int32_t brightness)
{
    const auto breathing = [nowMs](uint32_t periodMs)
    {
        const float turn = static_cast<float>(nowMs % periodMs) / periodMs;
        return 0.12f + 0.78f * (1 - std::cos(6.2831853f * turn)) / 2;
    };
    Rgb base;
    float level = 0;
    switch (light)
    {
        case Light::Fault:
            base = {0xE2, 0x4B, 0x4A};
            level = nowMs % 1000 < 500 ? 1 : 0;
            break;
        case Light::Attention:
        {
            base = {0xEF, 0x9F, 0x27};
            const uint32_t at = nowMs % 3000;
            level = at < 180 || (at >= 360 && at < 540) ? 1 : 0;  // 0-6 % and 12-18 %
            break;
        }
        case Light::AccessPoint:
            base = {0x7F, 0x77, 0xDD};
            level = breathing(3000);
            break;
        case Light::Misting:
            base = {0x37, 0x8A, 0xDD};
            level = breathing(3000);
            break;
        case Light::Fans:
            base = {0x5D, 0xCA, 0xA5};
            level = breathing(3000);
            break;
        case Light::NoGrow:
            base = {0xD1, 0xD1, 0xD1};
            level = nowMs % 5000 < 200 ? 1 : 0;  // 4 %
            break;
        case Light::Good:
            base = {0x97, 0xC4, 0x59};
            level = breathing(4000);
            break;
    }
    if ((light == Light::Fault || light == Light::Attention) && brightness < kLowPercent)
        brightness = kLowPercent;
    if (level <= 0 || brightness <= 0) return {};
    // Gamma 2.2: the colours are meant for a screen, the LED is linear.
    const auto linear = [level, brightness](uint8_t channel)
    {
        return static_cast<uint8_t>(
            std::pow(channel / 255.0f * level, 2.2f) * 255 * brightness / 100 + 0.5f);
    };
    Rgb out{linear(base.r), linear(base.g), linear(base.b)};
    // Never dark while it is meant to glow.
    if (out == Rgb{})
    {
        out.r = base.r >= base.g && base.r >= base.b;
        out.g = base.g >= base.r && base.g >= base.b;
        out.b = base.b >= base.r && base.b >= base.g;
    }
    return out;
}
}  // namespace StatusLight
