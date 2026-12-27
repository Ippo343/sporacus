#pragma once

// The live state the app is sent: one object, built from scratch each time into a fixed buffer
// (docs/web-api.md). Only loop() calls it. Holds no secret.

#include <cinttypes>
#include <cstdint>

#include "alert-console.h"
#include "web-json.h"

class WebState
{
   public:
    static constexpr uint32_t kSize = 4096;

    struct Env
    {
        Control& control;
        NetCore& net;
        Telegram* telegram;
        GrowLifecycle& grows;
        const char* version;
    };

    void build(const Env& env, uint32_t nowMs, const GrowLifecycle::Now& now, char* out,
               uint32_t size)
    {
        read(env, now);
        if (!write(env, nowMs, now, true, out, size)) write(env, nowMs, now, false, out, size);
    }

    // Goes up whenever a setting changed: time to ask for the table again.
    uint32_t revision(const ClimateSettings& settings)
    {
        for (const SettingDef& def : kSettings)
            if (mSettings.*def.field != settings.*def.field)
            {
                mSettings = settings;
                ++mRevision;
                break;
            }
        return mRevision;
    }

   private:
    // What needs the history's lock: kept when it cannot be had.
    void read(const Env& env, const GrowLifecycle::Now& now)
    {
        env.grows.withStore(
            [&](GrowStore& store) -> const char*
            {
                if (!store.mounted()) return nullptr;
                const Diary& diary = store.diary();
                mGrams = 0;
                for (uint32_t i = 0; i < diary.count(); ++i)
                    if (diary.at(i).type == DiaryType::Picking) mGrams += diary.at(i).grams;
                mFlush = diary.suggestFlush(now.unixS);
                mReports = store.reports().count();
                return nullptr;
            });
    }

    bool write(const Env& env, uint32_t nowMs, const GrowLifecycle::Now& now, bool banners,
               char* out, uint32_t size)
    {
        using Console::detail::addSeconds;
        using Console::detail::addTenths;
        using WebJson::boolean;
        using WebJson::text;
        Control& control = env.control;
        const ClimateDecision& d = control.decision();
        const SensorReading& reading = control.sensor.reading();
        const NetStatus net = env.net.status();

        Console::Reply reply(out, size);
        reply.add("{\"type\":\"state\"");
        text(reply, "version", env.version);
        text(reply, "wiring",
             control.wired                                       ? "set"
             : (control.faults & Condition::kWiringDamaged) != 0 ? "damaged"
                                                                 : "unset");
        reply.add(",\"uptime_s\":%" PRIu32 ",\"time\":%" PRIu32 ",\"utc_offset_s\":%" PRId32,
                  now.uptimeS, net.unixS, env.net.utcOffset());

        reply.add(",\"sensor\":{\"state\":\"%s\",\"fake\":%s", Console::stateName(reading.state),
                  boolean(control.sensor.injected()));
        if (reading.state == SensorState::Ok)
        {
            addTenths(reply, "humidity", reading.humidityTenths);
            addTenths(reply, "temperature_c", reading.temperatureTenths);
            reply.add(",\"range\":\"%s\"", Console::rangeName(reading.range));
        }
        else
            reply.add(",\"humidity\":null,\"temperature_c\":null,\"range\":null");
        addTenths(reply, "trusted_min", control.trusted.minTenths);
        addTenths(reply, "trusted_max", control.trusted.maxTenths);
        reply.add("}");

        const uint32_t timeMs = control.timeMs(nowMs);
        output(reply, "fans", control.relays().fans, control.relays().fansReason,
               Console::detail::fanReasonName(d.fanReason), control.fansOverride.state(timeMs));
        output(reply, "mister", control.relays().mister, control.relays().misterReason,
               Console::detail::misterReasonName(d.misterReason),
               control.misterOverride.state(timeMs));

        Explain::StatusBuffers buffers;
        Explain::Status status = buffers.status();
        Explain::status(Console::detail::facts(control, &env.net), status);
        reply.add(",\"status\":{\"band\":\"%s\"", Console::detail::bandName(d.band));
        text(reply, "say", buffers.say);
        text(reply, "why", buffers.why);
        text(reply, "next", buffers.next);
        text(reply, "fans", buffers.fans);
        text(reply, "mister", buffers.mister);
        addSeconds(reply, "check_in_s", d.nextCheckInMs);
        addSeconds(reply, "fresh_in_s", d.freshDueInMs);
        addSeconds(reply, "pulse_left_s", d.pulseLeftMs);
        reply.add(",\"tank_empty\":%s}", boolean(d.tankSuspected));

        reply.add(",\"banners\":[");
        const ClimateSettings limits =
            Climate::sanitized(control.settings, control.sensorTopTenths);
        const AlertText::Facts facts{control.alerts, limits, env.net.localSeconds()};
        const char* separator = "";
        for (uint32_t i = 0; i < kFaultCount; ++i)
        {
            const Fault fault = static_cast<Fault>(i);
            if (!control.alerts.active(fault)) continue;
            reply.add("%s{\"fault\":\"%s\",\"fake\":%s", separator, AlertConsole::kFaultNames[i],
                      boolean(control.alerts.fake(fault)));
            text(reply, "title", AlertText::title(control.alerts, fault));
            uint32_t leftS;
            if (control.alerts.clearing(fault, leftS)) reply.add(",\"clearing\":true");
            if (banners)
            {
                char body[AlertText::kBannerSize];
                Explain::Text banner(body);
                AlertText::banner(facts, fault, banner);
                text(reply, "text", body);
            }
            reply.add("}");
            separator = ",";
        }
        reply.add("]");

        reply.add(",\"grow\":{\"on\":%s,\"finishing\":%s", boolean(control.grow),
                  boolean(env.grows.finishing()));
        if (env.grows.finishing())
            reply.add(",\"stage\":%u,\"step\":\"%s\"", env.grows.stage(), env.grows.step());
        if (env.grows.error() != nullptr) text(reply, "error", env.grows.error());
        if (control.grow)
        {
            const GrowInfo& grow = control.growInfo;
            text(reply, "name", grow.name);
            reply.add(",\"day\":%" PRIu32 ",\"day_exact\":%s,\"start\":%" PRIu32
                      ",\"flush\":%u,\"grams\":%" PRIu32,
                      grow.day, boolean(grow.dayExact), grow.startUnix,
                      static_cast<unsigned>(mFlush), mGrams);
        }
        reply.add("},\"reports\":%" PRIu32 ",\"settings_rev\":%" PRIu32, mReports,
                  revision(control.settings));

        reply.add(",\"net\":{\"state\":\"%s\",\"ap\":%s", NetConsole::stateName(net),
                  boolean(net.accessPoint));
        text(reply, "network", net.network);
        reply.add(",\"ip\":\"%s\",\"rssi\":%d,\"clock\":\"%s\",\"saved\":%u",
                  TextCodec::Ip(net.ip).text, net.rssi, NetConsole::sourceName(net.clock),
                  static_cast<unsigned>(env.net.networks.count));
        text(reply, "name", env.net.name());
        char label[DeviceName::kSize];
        DeviceName::hostLabel(env.net.name(), label);
        reply.add(",\"host\":\"%s.local\"", label);
        text(reply, "zone", env.net.zone());
        reply.add("}");

        if (env.telegram != nullptr)
        {
            reply.add(",\"telegram\":{\"ok\":true");
            TelegramConsole::telegram(nullptr, 0, nowMs, 0, *env.telegram, reply);
            reply.add("}");
        }
        else
            reply.add(",\"telegram\":null");
        reply.add("}");
        return !reply.overflow();
    }

    static void output(Console::Reply& reply, const char* key, bool on, GuardReason guard,
                       const char* why, const ManualOverride& manual)
    {
        reply.add(",\"%s\":{\"on\":%s,\"guard\":\"%s\",\"reason\":\"%s\"", key,
                  WebJson::boolean(on), Console::reasonName(guard), why);
        if (manual.mode == Override::Auto)
            reply.add(",\"override\":null}");
        else
            reply.add(",\"override\":{\"on\":%s,\"left_s\":%" PRIu32 "}}",
                      WebJson::boolean(manual.mode == Override::On),
                      Console::detail::ceilSeconds(manual.leftMs));
    }

    ClimateSettings mSettings;
    uint32_t mRevision = 0;
    uint32_t mGrams = 0;
    uint32_t mReports = 0;
    uint8_t mFlush = 1;
};
