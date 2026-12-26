#pragma once

// One command from the app: a flat JSON object. Parsed in place, so that nothing is allocated;
// whatever is not exactly that is refused.

#include <cstdint>
#include <cstring>

#include "text-codec.h"

class WebRequest
{
   public:
    static constexpr uint32_t kMaxFields = 8;

    // Cuts `text` up. False if it is not an object of strings, numbers, booleans and nulls.
    bool parse(char* text)
    {
        mCount = 0;
        char* in = blank(text);
        if (*in++ != '{') return false;
        in = blank(in);
        if (*in == '}') return *blank(in + 1) == '\0';
        while (mCount < kMaxFields)
        {
            Field& field = mFields[mCount];
            if (*in != '"' || (field.key = string(in)) == nullptr) return false;
            in = blank(in);
            if (*in++ != ':') return false;
            in = blank(in);
            char* end = nullptr;
            if (*in == '"')
            {
                field.quoted = true;
                if ((field.value = string(in)) == nullptr) return false;
            }
            else
            {
                field.quoted = false;
                field.value = in;
                while (*in != '\0' && *in != ',' && *in != '}' && !space(*in)) ++in;
                end = in;
                if (!literal(field.value, end)) return false;
            }
            in = blank(in);
            const char next = *in++;
            if (end != nullptr) *end = '\0';
            ++mCount;
            if (next == '}') return *blank(in) == '\0';
            if (next != ',') return false;
            in = blank(in);
        }
        return false;
    }

    // Each is nullptr or false if the field is missing or of another kind.
    const char* text(const char* key) const
    {
        const Field* field = find(key);
        return field != nullptr && field->quoted ? field->value : nullptr;
    }
    bool has(const char* key) const { return find(key) != nullptr; }
    bool isTrue(const char* key) const
    {
        const Field* field = find(key);
        return field != nullptr && !field->quoted && std::strcmp(field->value, "true") == 0;
    }
    bool flag(const char* key, bool& value) const
    {
        const Field* field = find(key);
        if (field == nullptr || field->quoted) return false;
        value = std::strcmp(field->value, "true") == 0;
        return value || std::strcmp(field->value, "false") == 0;
    }
    bool number(const char* key, uint32_t& value) const
    {
        const Field* field = find(key);
        return field != nullptr && !field->quoted && TextCodec::number(field->value, value);
    }
    // With at most one decimal: the value in tenths.
    bool tenths(const char* key, int32_t& value) const
    {
        const Field* field = find(key);
        return field != nullptr && !field->quoted && TextCodec::tenths(field->value, value);
    }

   private:
    struct Field
    {
        const char* key;
        const char* value;
        bool quoted;
    };

    static bool space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
    static char* blank(char* in)
    {
        while (space(*in)) ++in;
        return in;
    }

    // A number, true, false or null, up to `end`.
    static bool literal(const char* from, const char* end)
    {
        const size_t length = static_cast<size_t>(end - from);
        for (const char* word : {"true", "false", "null"})
            if (length == std::strlen(word) && std::memcmp(from, word, length) == 0) return true;
        if (length == 0 || !(*from == '-' || (*from >= '0' && *from <= '9'))) return false;
        for (const char* c = from + 1; c < end; ++c)
            if (std::strchr("0123456789.eE+-", *c) == nullptr) return false;
        return true;
    }

    // `in` is at the opening quote and ends up past the closing one. Never longer than what it
    // came from, so it is decoded onto itself. No NUL, so that nothing is silently cut short.
    static const char* string(char*& in)
    {
        char* const start = ++in;
        char* out = start;
        while (*in != '"')
        {
            if (static_cast<uint8_t>(*in) < 0x20) return nullptr;
            if (*in != '\\')
            {
                *out++ = *in++;
                continue;
            }
            const char escape = in[1];
            in += 2;
            const char* const plain = "\"\\/bfnrt";
            const char* const found = escape == '\0' ? nullptr : std::strchr(plain, escape);
            if (found != nullptr)
            {
                *out++ = "\"\\/\b\f\n\r\t"[found - plain];
                continue;
            }
            if (escape != 'u') return nullptr;
            uint32_t code = 0;
            if (!TextCodec::hex4(in, code) || code == 0) return nullptr;
            in += 4;
            if (code >= 0xD800 && code <= 0xDFFF)
            {
                if (code > 0xDBFF || in[0] != '\\' || in[1] != 'u') return nullptr;
                uint32_t low = 0;
                if (!TextCodec::hex4(in + 2, low) || low < 0xDC00 || low > 0xDFFF) return nullptr;
                in += 6;
                code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
            }
            out += TextCodec::utf8Encode(code, out);
        }
        ++in;
        *out = '\0';
        return start;
    }

    const Field* find(const char* key) const
    {
        for (uint32_t i = 0; i < mCount; ++i)
            if (std::strcmp(mFields[i].key, key) == 0) return &mFields[i];
        return nullptr;
    }

    Field mFields[kMaxFields];
    uint32_t mCount = 0;
};
