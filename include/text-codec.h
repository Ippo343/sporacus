#pragma once

// Numbers, UTF-8 and JSON strings, for everything that reads or writes text from outside.

#include <cstdint>
#include <cstdio>

namespace TextCodec
{
// The length of the UTF-8 character at `text`, 0 if the bytes there are not one.
inline uint32_t utf8Length(const char* text)
{
    const uint8_t* const c = reinterpret_cast<const uint8_t*>(text);
    if (c[0] < 0x80) return 1;
    const uint32_t more = c[0] >= 0xC2 && c[0] <= 0xDF   ? 1
                          : c[0] >= 0xE0 && c[0] <= 0xEF ? 2
                          : c[0] >= 0xF0 && c[0] <= 0xF4 ? 3
                                                         : 0;
    if (more == 0) return 0;
    // Neither overlong, nor a surrogate, nor past U+10FFFF.
    const uint8_t low = c[0] == 0xE0 ? 0xA0 : c[0] == 0xF0 ? 0x90 : 0x80;
    const uint8_t high = c[0] == 0xED ? 0x9F : c[0] == 0xF4 ? 0x8F : 0xBF;
    if (c[1] < low || c[1] > high) return 0;
    for (uint32_t i = 2; i <= more; ++i)
        if (c[i] < 0x80 || c[i] > 0xBF) return 0;
    return more + 1;
}

// Writes the character `code` (at most U+10FFFF) and returns its 1 to 4 bytes.
inline uint32_t utf8Encode(uint32_t code, char* out)
{
    if (code < 0x80)
    {
        out[0] = static_cast<char>(code);
        return 1;
    }
    const uint32_t bytes = code < 0x800 ? 2 : code < 0x10000 ? 3 : 4;
    out[0] = static_cast<char>((0xF00U >> bytes) | (code >> (6 * (bytes - 1))));
    for (uint32_t i = 1; i < bytes; ++i)
        out[i] = static_cast<char>(0x80 | ((code >> (6 * (bytes - 1 - i))) & 0x3F));
    return bytes;
}

// The four hex digits of a \u escape. Reads no further than the first that is none.
inline bool hex4(const char* text, uint32_t& value)
{
    value = 0;
    for (uint32_t i = 0; i < 4; ++i)
    {
        const char d = text[i];
        const char low = static_cast<char>(d | 0x20);
        if (d >= '0' && d <= '9')
            value = value * 16 + static_cast<uint32_t>(d - '0');
        else if (low >= 'a' && low <= 'f')
            value = value * 16 + static_cast<uint32_t>(low - 'a' + 10);
        else
            return false;
    }
    return true;
}

// Digits up to `end`, which is passed over unless it is the text's own.
inline bool number(const char*& text, char end, uint32_t& value)
{
    uint64_t sum = 0;
    const char* const start = text;
    for (; *text >= '0' && *text <= '9' && sum <= UINT32_MAX; ++text)
        sum = sum * 10 + static_cast<uint32_t>(*text - '0');
    if (text == start || sum > UINT32_MAX || *text != end) return false;
    value = static_cast<uint32_t>(sum);
    if (end != '\0') ++text;
    return true;
}

// All of `text` as a number. `value` is left as it is if it is none.
inline bool number(const char* text, uint32_t& value) { return number(text, '\0', value); }

// "-12", "22.5": tenths, with at most one decimal but for zeros after it.
inline bool tenths(const char* text, int32_t& value)
{
    const bool negative = *text == '-';
    if (negative) ++text;
    int32_t whole = 0;
    uint32_t digits = 0;
    for (; *text >= '0' && *text <= '9' && digits < 7; ++text, ++digits)
        whole = whole * 10 + (*text - '0');
    if (digits == 0) return false;
    int32_t fraction = 0;
    if (*text == '.')
    {
        ++text;
        if (*text < '0' || *text > '9') return false;
        fraction = *text++ - '0';
        while (*text == '0') ++text;
    }
    if (*text != '\0') return false;
    value = (whole * 10 + fraction) * (negative ? -1 : 1);
    return true;
}

// `"text"`, escaped. A stray byte too: a socket closes on bad UTF-8.
template <class Reply>
void quoted(Reply& reply, const char* text)
{
    reply.add("\"");
    while (*text != '\0')
    {
        const uint8_t c = static_cast<uint8_t>(*text);
        const uint32_t n = utf8Length(text);
        if (c == '"' || c == '\\')
            reply.add("\\%c", c);
        else if (c < 0x20 || c == 0x7F || n == 0)
            reply.add("\\u%04x", c);
        else
            reply.add("%.*s", static_cast<int>(n), text);
        text += n > 0 ? n : 1;
    }
    reply.add("\"");
}

// "192.168.1.50" of an address in network byte order.
struct Ip
{
    char text[16];
    explicit Ip(uint32_t ip)
    {
        snprintf(text, sizeof(text), "%u.%u.%u.%u", static_cast<unsigned>(ip & 255),
                 static_cast<unsigned>(ip >> 8 & 255), static_cast<unsigned>(ip >> 16 & 255),
                 static_cast<unsigned>(ip >> 24));
    }
};
}  // namespace TextCodec
