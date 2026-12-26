#pragma once

// What the web messages add to Console::Reply: strings that are anybody's text.

#include <cstdint>

#include "console.h"

namespace WebJson
{
// `"text"`, escaped.
inline void quoted(Console::Reply& reply, const char* text)
{
    reply.add("\"");
    while (*text != '\0')
    {
        const uint8_t c = static_cast<uint8_t>(*text);
        const uint32_t n = NetConsole::utf8Length(text);
        if (c == '"' || c == '\\')
            reply.add("\\%c", c);
        else if (c < 0x20 || c == 0x7F || n == 0)
            reply.add("\\u%04x", c);  // a stray byte too: a socket closes on bad UTF-8
        else
            reply.add("%.*s", static_cast<int>(n), text);
        text += n > 0 ? n : 1;
    }
    reply.add("\"");
}

// `,"key":"text"`
inline void text(Console::Reply& reply, const char* key, const char* value)
{
    reply.add(",\"%s\":", key);
    quoted(reply, value);
}

inline const char* boolean(bool value) { return value ? "true" : "false"; }
}  // namespace WebJson
