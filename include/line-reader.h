#pragma once

// Cuts the console's byte stream into lines, in bounded memory. CR, LF and CRLF all end a line.

#include <cstdint>

class LineReader
{
   public:
    static constexpr uint32_t kCapacity = 160;  // including the terminating NUL
    // A half line this old is from someone who has gone: the next byte starts afresh.
    static constexpr uint32_t kStaleMs = 30000;

    enum class Result : uint8_t
    {
        None,      // no line yet, or an empty one
        Line,      // line() holds it until the next feed()
        Overlong,  // dropped: a cut command could mean something else
        Binary,    // dropped: not printable ASCII
    };

    Result feed(char c, uint32_t nowMs)
    {
        if (nowMs - mLastMs >= kStaleMs) reset();
        mLastMs = nowMs;
        if (c == '\n' || c == '\r')
        {
            Result result = Result::None;
            if (mOverlong)
                result = Result::Overlong;
            else if (mBinary)
                result = Result::Binary;
            else if (mLength > 0)
                result = Result::Line;
            mLine[mLength] = '\0';
            reset();
            return result;
        }
        const uint8_t byte = static_cast<uint8_t>(c);
        if (byte != '\t' && (byte < 0x20 || byte > 0x7e)) mBinary = true;
        if (mLength < kCapacity - 1)
            mLine[mLength++] = c;
        else
            mOverlong = true;
        return Result::None;
    }

    const char* line() const { return mLine; }

   private:
    void reset()
    {
        mLength = 0;
        mOverlong = false;
        mBinary = false;
    }

    char mLine[kCapacity] = {};
    uint32_t mLength = 0;
    uint32_t mLastMs = 0;
    bool mOverlong = false;
    bool mBinary = false;
};
