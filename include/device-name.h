#pragma once

// The device's name: the access point's network name and, reduced to a DNS label, `<label>.local`.

#include <cstdint>
#include <cstring>

namespace DeviceName
{
constexpr uint32_t kSize = 33;  // an SSID's 32 bytes and the NUL

// Well-formed UTF-8 without control characters.
inline bool printable(const char* text)
{
    const auto* c = reinterpret_cast<const uint8_t*>(text);
    while (*c != 0)
    {
        const uint8_t lead = *c++;
        if (lead < 0x20 || lead == 0x7F) return false;
        if (lead < 0x80) continue;
        const uint32_t more = lead >= 0xC2 && lead <= 0xDF   ? 1
                              : lead >= 0xE0 && lead <= 0xEF ? 2
                              : lead >= 0xF0 && lead <= 0xF4 ? 3
                                                             : 0;
        if (more == 0) return false;
        for (uint32_t i = 0; i < more; ++i, ++c)
            if ((*c & 0xC0) != 0x80) return false;
    }
    return true;
}

// Why the name is refused, or nullptr.
inline const char* check(const char* name)
{
    const size_t length = std::strlen(name);
    if (length < 1 || length >= kSize) return "name must be 1 to 32 bytes";
    if (name[0] == ' ' || name[length - 1] == ' ') return "name must not start or end with a space";
    return printable(name) ? nullptr : "name has control characters or broken text";
}

// Letters and digits, lower case, joined by single hyphens. out holds kSize.
inline void hostLabel(const char* name, char* out)
{
    uint32_t length = 0;
    bool gap = false;
    for (const char* c = name; *c != '\0' && length < kSize - 2; ++c)
    {
        const char low = *c >= 'A' && *c <= 'Z' ? static_cast<char>(*c - 'A' + 'a') : *c;
        if ((low >= 'a' && low <= 'z') || (low >= '0' && low <= '9'))
        {
            if (gap && length > 0) out[length++] = '-';
            out[length++] = low;
            gap = false;
        }
        else
            gap = true;
    }
    out[length] = '\0';
    if (length == 0) std::strcpy(out, "sporacus");
}
}  // namespace DeviceName
