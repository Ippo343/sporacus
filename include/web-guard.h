#pragma once

// Who may talk to the box and how much. There is no password, so a web page elsewhere must not be
// able to drive it through a visitor's browser: a request is taken only for a host that is us
// (which stops DNS rebinding) and, where the browser says where it comes from, only from there.

#include <cstdint>
#include <cstdio>
#include <cstring>

namespace WebGuard
{
struct Us
{
    uint32_t ips[3];    // network byte order as in NetStatus; 0: unused
    const char* label;  // of `<label>.local`, or nullptr
    bool loopback;      // the development server: 127.0.0.1 and localhost
};

inline bool same(const char* a, const char* b, size_t length)
{
    for (size_t i = 0; i < length; ++i)
    {
        const char x = a[i] >= 'A' && a[i] <= 'Z' ? static_cast<char>(a[i] + 32) : a[i];
        const char y = b[i] >= 'A' && b[i] <= 'Z' ? static_cast<char>(b[i] + 32) : b[i];
        if (x != y || x == '\0') return false;
    }
    return true;
}

// `host` as in the Host header, with or without a port.
inline bool hostAllowed(const char* host, const Us& us)
{
    if (host == nullptr) return false;
    size_t length = 0;
    while (host[length] != '\0' && host[length] != ':') ++length;
    if (host[length] == ':')
    {
        size_t digits = 0;
        for (const char* c = host + length + 1; *c != '\0'; ++c, ++digits)
            if (*c < '0' || *c > '9') return false;
        if (digits < 1 || digits > 5) return false;
    }
    const auto is = [&](const char* name)
    { return std::strlen(name) == length && same(host, name, length); };
    if (us.loopback && (is("127.0.0.1") || is("localhost"))) return true;
    if (us.label != nullptr && us.label[0] != '\0')
    {
        const size_t label = std::strlen(us.label);
        if (length == label + 6 && same(host, us.label, label) && same(host + label, ".local", 6))
            return true;
    }
    for (const uint32_t ip : us.ips)
    {
        if (ip == 0) continue;
        char text[16];
        snprintf(text, sizeof(text), "%u.%u.%u.%u", static_cast<unsigned>(ip & 255),
                 static_cast<unsigned>(ip >> 8 & 255), static_cast<unsigned>(ip >> 16 & 255),
                 static_cast<unsigned>(ip >> 24));
        if (is(text)) return true;
    }
    return false;
}

// No Origin is not a browser's cross-site request; "null" and any other site are refused.
inline bool originAllowed(const char* origin, const char* host, const Us& us)
{
    if (!hostAllowed(host, us)) return false;
    if (origin == nullptr || origin[0] == '\0') return true;
    const size_t length = std::strlen(host);
    return std::strlen(origin) == 7 + length && same(origin, "http://", 7) &&
           same(origin + 7, host, length);
}

enum class Route : uint8_t
{
    Serve,
    Portal,  // send to the access point's own page
    Refuse,
};

// What a plain request gets. Over the access point every name leads to us (captive DNS), so a
// GET for another is a phone testing for the internet (Android /generate_204, iOS
// /hotspot-detect.html, Windows /connecttest.txt): sending it to our page makes it offer that.
inline Route route(const char* host, const Us& us, bool overAp, bool get)
{
    if (hostAllowed(host, us)) return Route::Serve;
    return overAp && get ? Route::Portal : Route::Refuse;
}

// A token bucket: kBurst messages at once, kPerSecond after that.
class Rate
{
   public:
    static constexpr uint32_t kBurst = 40;
    static constexpr uint32_t kPerSecond = 20;

    void reset(uint32_t nowMs)
    {
        mMilli = kBurst * 1000;
        mMs = nowMs;
    }
    bool take(uint32_t nowMs)
    {
        const uint32_t passed = nowMs - mMs;
        mMs = nowMs;
        const uint64_t milli = mMilli + static_cast<uint64_t>(passed) * kPerSecond;
        mMilli = milli < kBurst * 1000 ? static_cast<uint32_t>(milli) : kBurst * 1000;
        if (mMilli < 1000) return false;
        mMilli -= 1000;
        return true;
    }

   private:
    uint32_t mMilli = kBurst * 1000;
    uint32_t mMs = 0;
};
}  // namespace WebGuard
