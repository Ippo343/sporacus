#pragma once

// The device's name: the access point's network name and, reduced to a DNS label, `<label>.local`.

#include <cstdint>
#include <cstring>

#include "text-codec.h"

namespace DeviceName
{
constexpr uint32_t kSize = 33;  // an SSID's 32 bytes and the NUL

// Well-formed UTF-8 without control characters.
inline bool printable(const char* text)
{
    while (*text != '\0')
    {
        const uint8_t lead = static_cast<uint8_t>(*text);
        const uint32_t length = TextCodec::utf8Length(text);
        if (lead < 0x20 || lead == 0x7F || length == 0) return false;
        text += length;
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
