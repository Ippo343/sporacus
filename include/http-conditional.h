#pragma once

// Whether If-None-Match says the client already has what `etag` names: a comma-separated list or
// "*", compared weakly (RFC 9110 13.1.2), so a "W/" prefix is ignored.

#include <cstddef>
#include <cstring>

namespace HttpConditional
{
// `etag` with its quotes; `header` may be null.
inline bool ifNoneMatch(const char* header, const char* etag)
{
    if (header == nullptr) return false;
    const size_t wanted = std::strlen(etag);
    const char* at = header;
    while (*at != '\0')
    {
        while (*at == ' ' || *at == '\t' || *at == ',') ++at;
        if (*at == '*') return true;
        if (at[0] == 'W' && at[1] == '/') at += 2;
        const char* const start = at;
        while (*at != '\0' && *at != ',') ++at;
        const char* end = at;
        while (end > start && (end[-1] == ' ' || end[-1] == '\t')) --end;
        if (static_cast<size_t>(end - start) == wanted && std::memcmp(start, etag, wanted) == 0)
            return true;
    }
    return false;
}
}  // namespace HttpConditional
