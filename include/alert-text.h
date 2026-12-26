#pragma once

// The alerts in words, for the web app's banners and the messages. Values and limits are those of
// the moment of writing.

#include <cinttypes>
#include <cstdint>

#include "alerts.h"
#include "explain.h"

namespace AlertText
{
constexpr uint32_t kBannerSize = 160;
constexpr uint32_t kMessageSize = 256;
constexpr uint32_t kLateS = 120;  // older than this, a message says when

struct Facts
{
    const Alerts& alerts;
    const ClimateSettings& settings;
    int32_t clockS = Explain::kNoClock;
};

inline const char* title(Fault fault)
{
    switch (fault)
    {
        case Fault::SensorFailed:
            return "Sensor failed";
        case Fault::TankEmpty:
            return "Water tank probably empty";
        case Fault::TooCold:
            return "Too cold";
        case Fault::TooHot:
            return "Too hot";
        case Fault::TooDry:
            return "Too dry";
        case Fault::CrashLoop:
            return "Repeated crashes";
        case Fault::StorageDamaged:
            break;
    }
    return "Saved data damaged";
}

namespace detail
{
using Explain::Text;

// Whole minutes: "40 min".
inline void minutes(Text& out, uint32_t seconds)
{
    Explain::detail::duration(out, seconds < 60 ? seconds : (seconds + 30) / 60 * 60);
}

// "at 14:06" or "25 min ago".
inline void ago(Text& out, const Facts& f, uint32_t seconds)
{
    Explain::Facts clock;
    clock.clockS = f.clockS;
    Explain::detail::ago(out, clock, (seconds < 90000 ? seconds : 90000) * 1000);
}

// What is wrong, as a sentence or two.
inline void problem(Text& out, const Facts& f, Fault fault, bool injected = false)
{
    using Explain::detail::celsius;
    using Explain::detail::percent;
    const Alerts::Reading& reading = f.alerts.reading(injected);
    if (fault >= Fault::TooCold && fault <= Fault::TooDry && !reading.any)
    {
        out.add("No reading yet since the restart.");
        return;
    }
    switch (fault)
    {
        case Fault::SensorFailed:
            out.add("The sensor gives no good reading. Misting runs on a timer until it does.");
            return;
        case Fault::TankEmpty:
            out.add("Misting did not raise the humidity, so it is paused. Refill the tank.");
            return;
        case Fault::TooCold:
        case Fault::TooHot:
        {
            const bool cold = fault == Fault::TooCold;
            out.add("It is ");
            celsius(out, reading.temperatureTenths);
            out.add(cold ? ", the limit is at least " : ", the limit is at most ");
            celsius(out, cold ? f.settings.coldLimit : f.settings.hotLimit);
            out.add(cold ? ". Check the heating mat." : ".");
            return;
        }
        case Fault::TooDry:
            out.add("Humidity is ");
            percent(out, reading.humidityTenths / 10 * 10);
            out.add(", it should be at least ");
            percent(out, f.settings.dryLimit);
            out.add(".");
            return;
        case Fault::CrashLoop:
            out.add("It restarted after a crash 3 times within an hour.");
            return;
        case Fault::StorageDamaged:
            break;
    }
    out.add("Saved settings or the grow could not be read. Please check them.");
}

inline void fine(Text& out, const Facts& f, Fault fault)
{
    switch (fault)
    {
        case Fault::SensorFailed:
            out.add("The sensor is answering again.");
            return;
        case Fault::TankEmpty:
            out.add("Misting works again.");
            return;
        case Fault::TooCold:
        case Fault::TooHot:
            out.add("The temperature is fine again, ");
            Explain::detail::celsius(out, f.alerts.reading().temperatureTenths);
            out.add(".");
            return;
        case Fault::TooDry:
            out.add("Humidity is fine again, ");
            Explain::detail::percent(out, f.alerts.reading().humidityTenths / 10 * 10);
            out.add(".");
            return;
        case Fault::CrashLoop:
            out.add("No more crashes for a while.");
            return;
        case Fault::StorageDamaged:
            break;
    }
    out.add("The saved data has been set again.");
}
}  // namespace detail

// The text under a banner's title.
inline void banner(const Facts& f, Fault fault, Explain::Text& out)
{
    const bool fake = f.alerts.fake(fault);
    const bool test = fake && f.alerts.testing(fault);
    if (fake) out.add(test ? "A test, nothing is wrong." : "From injected readings, not real.");
    out.space();
    detail::problem(out, f, fault, fake && !test);
}

inline void message(const Facts& f, const AlertMessage& m, Explain::Text& out)
{
    out.add("Sporacus: ");
    if (m.kind == AlertMessage::Kind::Outage)
    {
        if (m.offKnown)
        {
            out.add("I was off for ");
            detail::minutes(out, m.offS);
            out.add(", most likely a power cut.");
        }
        else
            out.add("I lost power, and for how long is unknown.");
        out.add(" I am running again.");
        if (m.ageS >= kLateS)
        {
            out.add(" I came back ");
            detail::ago(out, f, m.ageS);
            out.add(".");
        }
        return;
    }
    if (m.test) out.add("TEST, nothing is wrong. ");
    switch (m.kind)
    {
        case AlertMessage::Kind::Start:
            out.add("%s! ", title(m.fault));
            detail::problem(out, f, m.fault);
            if (m.ageS >= kLateS && !m.sinceUnknown)
            {
                out.add(" It started ");
                detail::ago(out, f, m.ageS);
                out.add(".");
            }
            return;
        case AlertMessage::Kind::Reminder:
            out.add("Reminder, %s", title(m.fault));
            if (!m.sinceUnknown)
            {
                out.add(" for ");
                detail::minutes(out, m.ageS);
            }
            out.add(". ");
            detail::problem(out, f, m.fault);
            return;
        case AlertMessage::Kind::Cleared:
            out.add("Fixed: %s. ", title(m.fault));
            detail::fine(out, f, m.fault);
            if (!m.sinceUnknown)
            {
                out.add(" It lasted ");
                detail::minutes(out, m.lastedS);
                out.add(".");
            }
            return;
        case AlertMessage::Kind::Summary:
            out.add("Earlier: %s", title(m.fault));
            if (m.times > 1) out.add(", %u times", static_cast<unsigned>(m.times));
            out.add(". It started ");
            detail::ago(out, f, m.ageS);
            out.add(" and was over after ");
            detail::minutes(out, m.lastedS);
            out.add(". All fine now.");
            return;
        case AlertMessage::Kind::Outage:
            return;
    }
}
}  // namespace AlertText
