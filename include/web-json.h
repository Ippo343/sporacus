#pragma once

// What the web messages add to Console::Reply: strings that are anybody's text.

#include <cstdint>

#include "console.h"

namespace WebJson
{
using TextCodec::quoted;

// `,"key":"text"`
inline void text(Console::Reply& reply, const char* key, const char* value)
{
    reply.add(",\"%s\":", key);
    quoted(reply, value);
}

inline const char* boolean(bool value) { return value ? "true" : "false"; }
}  // namespace WebJson
