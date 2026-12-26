#pragma once

// A POSIX TZ string applied to a Unix time, with daylight saving by "Mm.w.d" rules (all the table
// uses). Our own rather than the C library's, so the host tests run what the board runs.

#include <cstdint>

namespace LocalTime
{
namespace detail
{
inline int32_t number(const char*& c)
{
    int32_t value = 0;
    while (*c >= '0' && *c <= '9') value = value * 10 + (*c++ - '0');
    return value;
}

// [+-]h[:mm[:ss]] in seconds.
inline int32_t clock(const char*& c)
{
    const int32_t sign = *c == '-' ? -1 : 1;
    if (*c == '+' || *c == '-') ++c;
    int32_t seconds = number(c) * 3600;
    if (*c == ':') seconds += number(++c) * 60;
    if (*c == ':') seconds += number(++c);
    return sign * seconds;
}

inline void skipName(const char*& c)
{
    if (*c == '<')
    {
        while (*c != '\0' && *c++ != '>') {}
        return;
    }
    while ((*c >= 'A' && *c <= 'Z') || (*c >= 'a' && *c <= 'z')) ++c;
}

// Days since 1970-01-01 (Howard Hinnant's days_from_civil).
inline int32_t daysFrom(int32_t year, int32_t month, int32_t day)
{
    year -= month <= 2;
    const int32_t era = year / 400;
    const int32_t yoe = year - era * 400;
    const int32_t doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
    return era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
}

inline int32_t yearOf(uint32_t unixS)
{
    int32_t year = 1970 + static_cast<int32_t>(unixS / 31556952);
    const int32_t days = static_cast<int32_t>(unixS / 86400);
    while (daysFrom(year, 1, 1) > days) --year;
    while (daysFrom(year + 1, 1, 1) <= days) ++year;
    return year;
}

// "Mm.w.d[/time]": weekday d (0 = Sunday) number w of month m, 5 meaning the last. In seconds since
// 1970 of the local time that is in force before the change.
inline int64_t change(const char*& c, int32_t year)
{
    ++c;  // M
    const int32_t month = number(c);
    const int32_t week = number(++c);
    const int32_t weekday = number(++c);
    int32_t at = 7200;
    if (*c == '/') at = clock(++c);
    const int32_t first = daysFrom(year, month, 1);
    const int32_t length = daysFrom(month == 12 ? year + 1 : year, month % 12 + 1, 1) - first;
    int32_t day = (weekday - (first + 4) % 7 + 7) % 7 + (week - 1) * 7;
    if (day >= length) day -= 7;
    return static_cast<int64_t>(first + day) * 86400 + at;
}
}  // namespace detail

// What to add to UTC, in seconds.
inline int32_t offset(const char* posix, uint32_t unixS)
{
    const char* c = posix;
    detail::skipName(c);
    const int32_t standard = -detail::clock(c);  // POSIX counts west of Greenwich
    if (*c == '\0') return standard;
    detail::skipName(c);
    const int32_t daylight = *c == ',' ? standard + 3600 : -detail::clock(c);
    if (*c != ',') return standard;
    const int32_t year = detail::yearOf(unixS);
    const int64_t start = detail::change(++c, year) - standard;
    const int64_t end = detail::change(++c, year) - daylight;
    const int64_t now = unixS;
    // South of the equator summer spans the new year.
    const bool summer = start < end ? now >= start && now < end : now >= start || now < end;
    return summer ? daylight : standard;
}

inline int32_t secondsOfDay(const char* posix, uint32_t unixS)
{
    const int64_t local = static_cast<int64_t>(unixS) + offset(posix, unixS);
    return static_cast<int32_t>((local % 86400 + 86400) % 86400);
}
}  // namespace LocalTime
