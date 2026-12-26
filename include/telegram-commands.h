#pragma once

// The chat's commands (docs/console-telegram.md). answer() carries one out and words the reply.
// Pure, and for loop() only: it is where the chat touches the settings.

#include <cinttypes>
#include <cstdint>
#include <cstring>

#include "alert-text.h"
#include "console.h"
#include "telegram.h"

namespace TelegramCommands
{
namespace detail
{
using Explain::Text;
using Explain::detail::celsius;
using Explain::detail::duration;
using Explain::detail::percent;

constexpr uint32_t kWordSize = 24;  // longer than any command or setting
constexpr const char* kCommands[] = {"status", "live", "settings", "set", "help", "start"};

// Takes the next word, in lower case; what does not fit leaves it empty.
inline void word(const char*& text, char (&out)[kWordSize])
{
    while (*text == ' ') ++text;
    uint32_t length = 0;
    for (; *text != ' ' && *text != '\0'; ++text, ++length)
        if (length < kWordSize)
            out[length] = *text >= 'A' && *text <= 'Z' ? static_cast<char>(*text + 32) : *text;
    out[length < kWordSize ? length : 0] = '\0';
}

// Letters to add, drop or change to get from one to the other.
inline uint32_t distance(const char* a, const char* b)
{
    uint32_t row[kWordSize + 1];
    const uint32_t width = static_cast<uint32_t>(strnlen(b, kWordSize));
    for (uint32_t j = 0; j <= width; ++j) row[j] = j;
    for (uint32_t i = 1; a[i - 1] != '\0' && i <= kWordSize; ++i)
    {
        uint32_t diagonal = row[0];
        row[0] = i;
        for (uint32_t j = 1; j <= width; ++j)
        {
            const uint32_t change = diagonal + (a[i - 1] == b[j - 1] ? 0 : 1);
            const uint32_t gap = (row[j] < row[j - 1] ? row[j] : row[j - 1]) + 1;
            diagonal = row[j];
            row[j] = change < gap ? change : gap;
        }
    }
    return row[width];
}

// A setting's value as people write it.
inline void value(Text& out, const SettingDef& def, int32_t v)
{
    switch (def.unit)
    {
        case SettingUnit::Humidity:
            percent(out, v);
            return;
        case SettingUnit::Temperature:
            celsius(out, v);
            return;
        case SettingUnit::Seconds:
            duration(out, static_cast<uint32_t>(v));
            return;
        case SettingUnit::Switch:
            out.add(v != 0 ? "on" : "off");
            return;
        case SettingUnit::Percent:
            out.add("%" PRId32 "%%", v);
            return;
        case SettingUnit::Count:
            out.add("%" PRId32, v);
            return;
    }
}

// "90", "90%", "25,5", "10 min", "30s", "on". The value as ClimateSettings holds it; false for
// anything that could mean something else.
inline bool parseValue(const char* text, SettingUnit unit, int32_t& held)
{
    char rest[kWordSize];
    uint32_t length = 0;
    for (; *text != '\0'; ++text)
    {
        if (length + 1 >= sizeof(rest)) return false;
        const char c = *text >= 'A' && *text <= 'Z' ? static_cast<char>(*text + 32) : *text;
        if (c != ' ' || (length > 0 && rest[length - 1] != ' ')) rest[length++] = c;
    }
    while (length > 0 && rest[length - 1] == ' ') --length;
    rest[length] = '\0';

    if (unit == SettingUnit::Switch &&
        (std::strcmp(rest, "on") == 0 || std::strcmp(rest, "off") == 0))
    {
        held = rest[1] == 'n' ? 1 : 0;
        return true;
    }
    const char* p = rest;
    const bool negative = *p == '-';
    if (negative) ++p;
    int64_t tenths = 0;
    uint32_t digits = 0;
    for (; *p >= '0' && *p <= '9'; ++p, ++digits)
    {
        if (digits == 7) return false;
        tenths = tenths * 10 + (*p - '0') * 10;
    }
    if (digits == 0) return false;
    if (*p == '.' || *p == ',')
    {
        ++p;
        if (*p < '0' || *p > '9') return false;
        tenths += *p++ - '0';
        if (*p >= '0' && *p <= '9') return false;  // "1,000" is a thousand to some
    }
    if (*p == ' ') ++p;

    const auto is = [&](std::initializer_list<const char*> words)
    {
        for (const char* w : words)
            if (std::strcmp(p, w) == 0) return true;
        return false;
    };
    int64_t factor = 1;
    bool known = *p == '\0';
    switch (unit)
    {
        case SettingUnit::Humidity:
            known = known || is({"%", "%rh", "% rh", "rh"});
            break;
        case SettingUnit::Temperature:
            known = known || is({"c",
                                 "\xC2\xB0"
                                 "c"});
            break;
        case SettingUnit::Percent:
            known = known || is({"%"});
            break;
        case SettingUnit::Seconds:
            if (is({"s", "sec", "secs", "second", "seconds"}))
                known = true;
            else if (is({"min", "mins", "minute", "minutes"}))
                factor = 60;
            else if (is({"h", "hr", "hrs", "hour", "hours"}))
                factor = 3600;
            known = known || factor != 1;
            break;
        case SettingUnit::Count:
        case SettingUnit::Switch:
            break;
    }
    if (!known) return false;
    tenths *= negative ? -factor : factor;
    if (!Console::detail::inTenths(unit))
    {
        if (tenths % 10 != 0) return false;
        tenths /= 10;
    }
    constexpr int64_t kFar = 1000000000;  // out of every range
    held = static_cast<int32_t>(tenths > kFar ? kFar : tenths < -kFar ? -kFar : tenths);
    return true;
}

// The settings, up to three, that `name` may have been meant to be.
inline void suggest(Text& out, const char* name)
{
    const char* best[3] = {};
    uint32_t score[3] = {};
    uint32_t count = 0;
    const size_t length = std::strlen(name);
    for (const SettingDef& def : kSettings)
    {
        uint32_t d = distance(name, def.name);
        if (length >= 3 && std::strstr(def.name, name) != nullptr) d = 1;
        if (length == 0 || d > (length > 8 ? length / 3 : 2)) continue;
        uint32_t at = count;
        while (at > 0 && score[at - 1] > d) --at;
        if (at == 3) continue;
        for (uint32_t i = count < 3 ? count : 2; i > at; --i)
        {
            best[i] = best[i - 1];
            score[i] = score[i - 1];
        }
        best[at] = def.name;
        score[at] = d;
        if (count < 3) ++count;
    }
    for (uint32_t i = 0; i < count; ++i)
        out.add("%s%s", i == 0 ? " Did you mean " : i + 1 == count ? " or " : ", ", best[i]);
    out.add(count > 0 ? "?" : " /settings lists them all.");
}

inline void set(const Telegram::Command& command, const char* rest, Control& control, Text& out)
{
    char name[kWordSize];
    word(rest, name);
    while (*rest == ' ') ++rest;
    const SettingDef* def = Console::detail::findSetting(name);
    if (def == nullptr)
    {
        if (name[0] == '\0')
            out.add("Write it like this: /set target 88. /settings lists the names.");
        else
        {
            out.add("I know no setting of that name.");
            suggest(out, name);
        }
        return;
    }
    const int32_t before = control.settings.*def->field;
    int32_t wanted = 0;
    if (*rest == '\0' || !parseValue(rest, def->unit, wanted))
    {
        out.add(*rest == '\0' ? "%s is " : "I can't read that as a value for %s. It stays at ",
                def->name);
        value(out, *def, before);
        out.add(". It goes from ");
        value(out, *def, def->min);
        out.add(" to ");
        value(out, *def, def->max);
        out.add(", for example /set %s %" PRId32, def->name,
                Console::detail::inTenths(def->unit) ? before / 10 : before);
        out.add(".");
        return;
    }
    const char* error = control.change(*def, wanted);
    if (error != nullptr)
    {
        out.add("I did not change %s, it stays at ", def->name);
        value(out, *def, before);
        out.add(". ");
        if (wanted < def->min || wanted > def->max)
        {
            out.add("It must be from ");
            value(out, *def, def->min);
            out.add(" to ");
            value(out, *def, def->max);
        }
        else if (wanted % def->step != 0)
        {
            out.add("It goes in steps of ");
            value(out, *def, def->step);
        }
        else
            out.add("That does not fit the others: %s", error);
        out.add(".");
        return;
    }
    if (wanted == before)
    {
        out.add("%s is already ", def->name);
        value(out, *def, before);
        out.add(".");
        return;
    }
    control.author.note(SettingSource::Telegram, false, static_cast<uint8_t>(def - kSettings),
                        wanted, command.who);
    out.add("%s: ", def->name);
    value(out, *def, before);
    out.add(" -> ");
    value(out, *def, wanted);
}

// The group that starts at a setting, or nullptr.
inline const char* groupAt(uint32_t setting)
{
    switch (setting)
    {
        case 0:
            return "Humidity";
        case 3:
            return "Misting";
        case 7:
            return "Spreading the mist";
        case 9:
            return "Fresh air";
        case 12:
            return "Cooling";
        case 15:
            return "Water tank";
        case 19:
            return "Without a sensor";
        case 21:
            return "Mister safety and manual use";
        case 24:
            return "Alert when";
        case 28:
            return "Status LED";
    }
    return nullptr;
}

// The `part`th message of the list: as many whole lines as fit.
inline bool settings(const ClimateSettings& s, uint32_t part, Text& out, uint32_t size)
{
    constexpr uint32_t kCount = sizeof(kSettings) / sizeof(*kSettings);
    uint32_t page = 0;
    uint32_t used = 0;
    for (uint32_t i = 0; i <= kCount; ++i)
    {
        char buffer[160];
        Text line(buffer);
        if (i == kCount)
            line.add("\nChange one: /set target 88");
        else
        {
            if (groupAt(i) != nullptr) line.add("\n%s\n", groupAt(i));
            line.add("%s: ", kSettings[i].name);
            value(line, kSettings[i], s.*kSettings[i].field);
            line.add(" - %s\n", kSettingMeanings[i]);
        }
        if (used + line.length() >= size)
        {
            if (page == part) return true;
            ++page;
            used = 0;
        }
        if (page == part) out.add("%s", buffer + (used == 0 && buffer[0] == '\n' ? 1 : 0));
        used += line.length();
    }
    return page == part;
}

// `brief`: as the live status has it, without the reasons and with the time it was written.
inline void status(const Control& control, int32_t clockS, Text& out, bool brief = false)
{
    Explain::Facts facts = Console::detail::facts(control);
    facts.clockS = clockS;
    Explain::StatusBuffers buffers;
    Explain::Status said = buffers.status();
    Explain::status(facts, said);
    if (brief)
        out.add("%s\n%s\n\n", buffers.say, buffers.next);
    else
        out.add("%s\n%s %s\n\n", buffers.say, buffers.why, buffers.next);

    const ClimateDecision& d = control.decision();
    if (d.sensor == SensorPhase::Ok)
    {
        out.add("Humidity ");
        percent(out, d.humidityTenths / 10 * 10);
        out.add(", temperature ");
        celsius(out, d.temperatureTenths);
        out.add(control.sensor.injected() ? " (injected, not real)\n" : "\n");
    }
    else
        out.add("No reading from the sensor.\n");
    if (control.grow)
    {
        char name[kGrowNameSize];
        TelegramWire::cleanName(control.growInfo.name, name, sizeof(name));
        out.add("Grow%s%s, day %" PRIu32 "%s\n", name[0] != '\0' ? " " : "", name,
                control.growInfo.day, control.growInfo.dayExact ? "" : " or later");
        if (!brief)
        {
            out.add("Last full fresh air: ");
            if (d.lastFreshAgoMs == Climate::kNever)
                out.add("none since the restart");
            else
                Explain::detail::ago(out, facts.clockS, d.lastFreshAgoMs);
            out.add("\n");
        }
    }
    else
        out.add("No grow.\n");

    const char* separator = "Problems: ";
    for (uint32_t i = 0; i <= static_cast<uint32_t>(Fault::StorageDamaged); ++i)
    {
        const Fault fault = static_cast<Fault>(i);
        if (!control.alerts.active(fault)) continue;
        out.add("%s%s%s", separator, AlertText::title(control.alerts, fault),
                control.alerts.fake(fault) ? " (test)" : "");
        separator = ", ";
    }
    if (std::strcmp(separator, ", ") != 0) out.add("No problems.");
    if (brief && clockS != Explain::kNoClock)
    {
        out.add("\nUpdated ");
        Explain::detail::clockTime(out, clockS);
    }
}
}  // namespace detail

// The live status message.
inline void live(const Control& control, int32_t clockS, Explain::Text& out)
{
    detail::status(control, clockS, out, true);
}

// Carries the command out at part 0 and writes the reply's `part`th message into `out`, which must
// be Telegram's text buffer's size. False: nothing (more) to say.
inline bool answer(Telegram::Command& command, Control& control, int32_t clockS, uint32_t part,
                   Explain::Text& out)
{
    const char* rest = command.line;
    char name[detail::kWordSize];
    detail::word(rest, name);

    bool known = false;
    bool close = false;  // a likely typing mistake
    for (const char* c : detail::kCommands)
    {
        known = known || std::strcmp(name, c) == 0;
        // Short words are close to too much of what other bots take.
        close = close || (name[0] == c[0] && std::strlen(name) >= 3 &&
                          detail::distance(name, c) <= (std::strlen(c) > 4 ? 2U : 1U));
    }
    // A bare command we don't know may be another bot's.
    if (!known && !command.named && !close) return false;

    const bool list = known && std::strcmp(name, "settings") == 0 && !command.late && !command.cut;
    if (list) return detail::settings(control.settings, part, out, TelegramWire::kTextSize);
    if (part != 0) return false;
    if (command.late)
        out.add("That came too late (over 2 min old), so I did nothing. Please send it again.");
    else if (command.cut)
        out.add("That message is too long for me, so I did nothing.");
    else if (!known)
        out.add("I don't know that command. /help lists what I understand.");
    else if (std::strcmp(name, "status") == 0)
        detail::status(control, clockS, out);
    else if (std::strcmp(name, "set") == 0)
        detail::set(command, rest, control, out);
    else if (std::strcmp(name, "live") == 0)
    {
        char argument[detail::kWordSize];
        const bool bare = rest[std::strspn(rest, " ")] == '\0';
        detail::word(rest, argument);
        if (bare)
        {
            command.live = Telegram::Command::Live::Start;
            live(control, clockS, out);
        }
        else if (std::strcmp(argument, "off") != 0)
            out.add("/live starts a status that updates itself, /live off stops it.");
        else if (command.liveOn)
        {
            command.live = Telegram::Command::Live::Stop;
            out.add("Live status stopped.");
        }
        else
            out.add("No live status is running.");
    }
    else
        out.add(
            "/status - how the box is doing\n"
            "/live - a status that updates itself, /live off stops it\n"
            "/settings - every setting and its value\n"
            "/set <name> <value> - change one, for example /set target 88\n"
            "/help - this list, also as /start");
    return true;
}

// The loop's turn of the chat: the next job, worded from the box as it is now.
inline bool next(Telegram& telegram, Control& control, const NetCore& net, uint32_t nowMs,
                 TelegramWire::Job& job)
{
    const ClimateSettings limits = Climate::sanitized(control.settings, control.sensorTopTenths);
    const AlertText::Facts facts{control.alerts, limits, net.localSeconds()};
    return telegram.next(
        nowMs, net.status().connected, net.unixNow(), facts, job,
        [&](Telegram::Command& command, uint32_t part, Explain::Text& out)
        { return answer(command, control, net.localSeconds(), part, out); },
        [&](Explain::Text& out) { live(control, net.localSeconds(), out); });
}
}  // namespace TelegramCommands
