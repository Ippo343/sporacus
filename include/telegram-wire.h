#pragma once

// The Bot API on the wire: one job becomes one HTTPS request, and whatever comes back becomes a
// small Result. Pure, in bounded memory; the replies are anyone's bytes. The request holds the
// token: nothing here logs or returns it.

#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace TelegramWire
{
constexpr uint32_t kTokenSize = 64;
constexpr uint32_t kBotSize = 33;
constexpr uint32_t kTextSize = 256;  // of an outgoing message
constexpr uint32_t kRequestSize = 2048;
constexpr uint32_t kBodySize = 4096;       // of a reply, kept
constexpr uint32_t kMaxReply = 64 * 1024;  // beyond this the connection is dropped
constexpr uint32_t kReplySeconds = 15;     // on top of a long poll's wait

struct Job
{
    enum class Kind : uint8_t
    {
        GetMe,
        Send,
        Poll,
    };
    Kind kind = Kind::GetMe;
    uint32_t epoch = 0;  // of the token it was made with
    char token[kTokenSize] = {};
    int64_t chat = 0;
    int64_t offset = 0;
    uint32_t unixS = 0;  // for the certificate's dates
    uint32_t waitS = 0;  // long poll
    char text[kTextSize] = {};
};

struct Update
{
    int64_t id = 0;
    int64_t chat = 0;  // 0: no message in it
    int64_t date = 0;
    int64_t migrateTo = 0;
    char text[64] = {};  // cut to fit
};

struct Result
{
    enum class Net : uint8_t
    {
        Unreached,  // nothing was sent
        BadDate,    // the certificate is not valid now; nothing was sent
        Unclear,    // sent, and no reply that can be read: it may have arrived
        Replied,
    };
    Net net = Net::Unreached;
    uint32_t epoch = 0;
    uint16_t status = 0;
    bool ok = false;
    uint32_t retryAfter = 0;
    int64_t migrateTo = 0;
    bool hasUpdate = false;
    Update update;
    char bot[kBotSize] = {};
};

// The connection to api.telegram.org, port 443.
class Transport
{
   public:
    enum class Open : uint8_t
    {
        Ok,
        Failed,
        BadDate,
    };
    virtual ~Transport() = default;
    // Connects, or keeps the connection there is. `seconds` bounds the exchange that follows.
    virtual Open open(uint32_t seconds) = 0;
    virtual bool write(const char* data, uint32_t size) = 0;
    // The bytes read; 0 once the connection is closed or the time is up.
    virtual uint32_t read(char* to, uint32_t size) = 0;
    virtual void close() = 0;
};

// Just enough JSON to pick values out of a reply that may be cut off or nonsense. Everything takes
// nullptr, so that lookups chain.
namespace Json
{
inline const char* space(const char* p, const char* end)
{
    while (p != nullptr && p < end && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t')) ++p;
    return p != nullptr && p < end ? p : nullptr;
}

// Past the value at p, or nullptr if it does not end before `end`.
inline const char* skip(const char* p, const char* end)
{
    p = space(p, end);
    uint32_t depth = 0;
    bool quoted = false;
    for (; p != nullptr && p < end; ++p)
    {
        const char c = *p;
        if (quoted)
        {
            if (c == '\\')
                ++p;
            else if (c == '"')
            {
                quoted = false;
                if (depth == 0) return p + 1;
            }
        }
        else if (c == '"')
            quoted = true;
        else if (c == '{' || c == '[')
            ++depth;
        else if (c == '}' || c == ']')
        {
            if (depth == 0) return p;  // the end of a number or word
            if (--depth == 0) return p + 1;
        }
        else if (depth == 0 && (c == ',' || c == ' ' || c == '\n' || c == '\r' || c == '\t'))
            return p;
    }
    return nullptr;
}

// The value of `key` in the object at p.
inline const char* member(const char* p, const char* end, const char* key)
{
    p = space(p, end);
    if (p == nullptr || *p != '{') return nullptr;
    const size_t length = std::strlen(key);
    for (++p;;)
    {
        p = space(p, end);
        if (p == nullptr || *p != '"') return nullptr;
        const char* name = p + 1;
        p = skip(p, end);
        if (p == nullptr) return nullptr;
        const bool found =
            static_cast<size_t>(p - 1 - name) == length && std::memcmp(name, key, length) == 0;
        p = space(p, end);
        if (p == nullptr || *p != ':') return nullptr;
        p = space(p + 1, end);
        if (p == nullptr || found) return p;
        p = space(skip(p, end), end);
        if (p == nullptr || *p != ',') return nullptr;
        ++p;
    }
}

// The first element of the array at p.
inline const char* first(const char* p, const char* end)
{
    p = space(p, end);
    if (p == nullptr || *p != '[') return nullptr;
    p = space(p + 1, end);
    return p != nullptr && *p != ']' ? p : nullptr;
}

// A whole number that is known to have ended.
inline bool integer(const char* p, const char* end, int64_t& value)
{
    if (p == nullptr || p >= end) return false;
    const bool negative = *p == '-';
    if (negative) ++p;
    uint64_t magnitude = 0;
    uint32_t digits = 0;
    for (; p < end && *p >= '0' && *p <= '9'; ++p, ++digits)
    {
        if (digits == 18) return false;
        magnitude = magnitude * 10 + static_cast<uint32_t>(*p - '0');
    }
    if (digits == 0 || p == end || *p == '.' || *p == 'e' || *p == 'E') return false;
    value = negative ? -static_cast<int64_t>(magnitude) : static_cast<int64_t>(magnitude);
    return true;
}

// The string at p, cut to fit; what is not ASCII becomes '?'.
inline bool string(const char* p, const char* end, char* out, uint32_t size)
{
    out[0] = '\0';
    if (p == nullptr || p >= end || *p != '"') return false;
    uint32_t length = 0;
    for (++p; p < end; ++p)
    {
        char c = *p;
        if (c == '"') return true;
        if (c == '\\')
        {
            if (++p >= end) break;
            c = *p;
            if (c == 'u')
            {
                p += 4;
                c = '?';
            }
            else if (c == 'n' || c == 'r' || c == 't' || c == 'b' || c == 'f')
                c = ' ';
        }
        else if (static_cast<uint8_t>(c) >= 0x80)
        {
            if ((static_cast<uint8_t>(c) & 0xC0) == 0x80) continue;  // the rest of a character
            c = '?';
        }
        if (length + 1 < size)
        {
            out[length++] = c;
            out[length] = '\0';
        }
    }
    return false;
}

// `text` as the inside of a JSON string; false if it does not fit.
inline bool escape(const char* text, char* out, uint32_t size)
{
    uint32_t length = 0;
    for (; *text != '\0'; ++text)
    {
        const uint8_t byte = static_cast<uint8_t>(*text);
        if (length + 7 > size) return false;
        if (byte == '"' || byte == '\\') out[length++] = '\\';
        if (byte < 0x20)
            length += static_cast<uint32_t>(snprintf(out + length, 7, "\\u%04x", byte));
        else
            out[length++] = *text;
    }
    out[length] = '\0';
    return true;
}
}  // namespace Json

// Whether a certificate valid from one day to another is so now. Days as 20270103. A day of grace
// on the early side only: a new certificate and a clock a little behind.
inline bool validOn(uint32_t today, uint32_t tomorrow, uint32_t from, uint32_t to)
{
    return from <= tomorrow && today <= to;
}

// The request for a job; its length, or 0 if it does not fit.
inline uint32_t request(const Job& job, char* out, uint32_t size)
{
    char body[kRequestSize - 256];
    const char* method = "getMe";
    int32_t length = 2;
    std::strcpy(body, "{}");
    if (job.kind == Job::Kind::Send)
    {
        method = "sendMessage";
        char text[sizeof(body) - 64];
        if (!Json::escape(job.text, text, sizeof(text))) return 0;
        length = snprintf(body, sizeof(body), "{\"chat_id\":%" PRId64 ",\"text\":\"%s\"}", job.chat,
                          text);
    }
    else if (job.kind == Job::Kind::Poll)
    {
        method = "getUpdates";
        length = snprintf(body, sizeof(body),
                          "{\"offset\":%" PRId64 ",\"limit\":1,\"timeout\":%" PRIu32
                          ",\"allowed_updates\":[\"message\"]}",
                          job.offset, job.waitS);
    }
    if (length < 0 || static_cast<uint32_t>(length) >= sizeof(body)) return 0;
    const int32_t written =
        snprintf(out, size,
                 "POST /bot%s/%s HTTP/1.1\r\nHost: api.telegram.org\r\n"
                 "Content-Type: application/json\r\nContent-Length: %" PRId32 "\r\n\r\n%s",
                 job.token, method, length, body);
    return written > 0 && static_cast<uint32_t>(written) < size ? static_cast<uint32_t>(written)
                                                                : 0;
}

// Takes an HTTP/1.1 response in whatever pieces it comes.
class HttpReply
{
   public:
    explicit HttpReply(char* body) : mBody(body) {}  // kBodySize

    // True once nothing more is wanted.
    bool feed(const char* data, uint32_t size)
    {
        for (uint32_t i = 0; i < size && mState != State::Done && mState != State::Bad; ++i)
        {
            if (++mTotal > kMaxReply)
            {
                mCut = true;
                mClose = true;
                mState =
                    mState == State::Status || mState == State::Headers ? State::Bad : State::Done;
                break;
            }
            take(data[i]);
        }
        return mState == State::Done || mState == State::Bad;
    }
    // The connection ended.
    void end()
    {
        if (mState == State::Body && !mChunked && !mHasLength) mState = State::Done;
        mClose = true;
    }

    bool complete() const { return mState == State::Done; }
    uint16_t status() const { return mStatus; }
    uint32_t size() const { return mSize; }
    bool close() const { return mClose; }  // the connection is of no further use
    bool cut() const { return mCut; }

   private:
    enum class State : uint8_t
    {
        Status,
        Headers,
        Body,
        ChunkSize,
        ChunkData,
        ChunkEnd,
        Done,
        Bad,
    };

    void take(char c)
    {
        if (mState == State::Body || mState == State::ChunkData)
        {
            if (mSize < kBodySize)
                mBody[mSize++] = c;
            else
                mCut = true;
            if ((mState == State::ChunkData || mHasLength) && --mLeft == 0)
                mState = mState == State::Body ? State::Done : State::ChunkEnd;
            return;
        }
        if (c != '\n')
        {
            if (c != '\r' && mLength < sizeof(mLine) - 1) mLine[mLength++] = c;
            return;
        }
        mLine[mLength] = '\0';
        line();
        mLength = 0;
    }

    void line()
    {
        switch (mState)
        {
            case State::Status:
                if (std::strncmp(mLine, "HTTP/1.", 7) != 0 || mLength < 12)
                {
                    mState = State::Bad;
                    return;
                }
                for (uint32_t i = 9; i < 12; ++i)
                    mStatus = static_cast<uint16_t>(mStatus * 10 + (mLine[i] - '0'));
                mState = State::Headers;
                return;
            case State::Headers:
                if (mLength == 0)
                {
                    mState = mChunked                   ? State::ChunkSize
                             : mHasLength && mLeft == 0 ? State::Done
                                                        : State::Body;
                    if (!mChunked && !mHasLength) mClose = true;
                    return;
                }
                header();
                return;
            case State::ChunkSize:
            {
                uint32_t size = 0;
                uint32_t digits = 0;
                for (const char* p = mLine;; ++p, ++digits)
                {
                    const char c = static_cast<char>(*p | 0x20);
                    if (*p >= '0' && *p <= '9')
                        size = size * 16 + static_cast<uint32_t>(*p - '0');
                    else if (c >= 'a' && c <= 'f')
                        size = size * 16 + static_cast<uint32_t>(c - 'a' + 10);
                    else
                        break;
                    if (size > kMaxReply) break;
                }
                if (digits == 0 || size > kMaxReply)
                    mState = State::Bad;
                else if (size == 0)
                {
                    mState = State::Done;
                    mClose = true;  // the trailer is not read
                }
                else
                {
                    mLeft = size;
                    mState = State::ChunkData;
                }
                return;
            }
            case State::ChunkEnd:
                mState = mLength == 0 ? State::ChunkSize : State::Bad;
                return;
            default:
                return;
        }
    }

    void header()
    {
        for (char* p = mLine; *p != '\0'; ++p)
            if (*p >= 'A' && *p <= 'Z') *p = static_cast<char>(*p + 32);
        if (std::strncmp(mLine, "content-length:", 15) == 0)
        {
            const char* p = mLine + 15;
            while (*p == ' ') ++p;
            mLeft = 0;
            for (; *p >= '0' && *p <= '9' && mLeft <= kMaxReply; ++p)
                mLeft = mLeft * 10 + static_cast<uint32_t>(*p - '0');
            mHasLength = true;
        }
        else if (std::strncmp(mLine, "transfer-encoding:", 18) == 0)
            mChunked = std::strstr(mLine, "chunked") != nullptr;
        else if (std::strncmp(mLine, "connection:", 11) == 0)
            mClose = mClose || std::strstr(mLine, "close") != nullptr;
    }

    char* const mBody;
    char mLine[64] = {};
    uint32_t mLength = 0;
    uint32_t mSize = 0;
    uint32_t mTotal = 0;
    uint32_t mLeft = 0;
    uint16_t mStatus = 0;
    State mState = State::Status;
    bool mHasLength = false;
    bool mChunked = false;
    bool mClose = false;
    bool mCut = false;
};

// Reads the reply's body into `result`. False: not a reply of Telegram's.
inline bool parse(Job::Kind kind, const char* body, uint32_t size, Result& result)
{
    using Json::integer;
    using Json::member;
    const char* const end = body + size;
    const char* ok = member(body, end, "ok");
    if (ok == nullptr || (*ok != 't' && *ok != 'f')) return false;
    result.ok = *ok == 't';
    if (!result.ok)
    {
        const char* parameters = member(body, end, "parameters");
        int64_t value = 0;
        if (integer(member(parameters, end, "retry_after"), end, value) && value > 0)
            result.retryAfter = static_cast<uint32_t>(value < 86400 ? value : 86400);
        if (integer(member(parameters, end, "migrate_to_chat_id"), end, value))
            result.migrateTo = value;
        return true;
    }
    const char* found = member(body, end, "result");
    if (kind == Job::Kind::GetMe)
    {
        Json::string(member(found, end, "username"), end, result.bot, sizeof(result.bot));
        for (const char* p = result.bot; *p != '\0'; ++p)
        {
            if (!(*p == '_' || (*p >= '0' && *p <= '9') ||
                  ((*p | 0x20) >= 'a' && (*p | 0x20) <= 'z')))
            {
                result.bot[0] = '\0';
                break;
            }
        }
        return result.bot[0] != '\0';
    }
    if (kind == Job::Kind::Poll)
    {
        const char* update = Json::first(found, end);
        if (update == nullptr) return found != nullptr;  // nothing new
        Update& u = result.update;
        if (!integer(member(update, end, "update_id"), end, u.id)) return false;
        result.hasUpdate = true;
        const char* message = member(update, end, "message");
        if (!integer(member(member(message, end, "chat"), end, "id"), end, u.chat)) u.chat = 0;
        integer(member(message, end, "date"), end, u.date);
        integer(member(message, end, "migrate_to_chat_id"), end, u.migrateTo);
        Json::string(member(message, end, "text"), end, u.text, sizeof(u.text));
    }
    return true;
}

// Does a job: blocks for as long as the transport does. `body` holds kBodySize, `out` kRequestSize.
inline Result exchange(Transport& transport, const Job& job, char* out, char* body)
{
    Result result;
    result.epoch = job.epoch;
    const uint32_t length = request(job, out, kRequestSize);
    if (length == 0) return result;
    const Transport::Open open = transport.open(job.waitS + kReplySeconds);
    if (open != Transport::Open::Ok)
    {
        if (open == Transport::Open::BadDate) result.net = Result::Net::BadDate;
        transport.close();
        return result;
    }
    result.net = Result::Net::Unclear;
    HttpReply reply(body);
    if (transport.write(out, length))
    {
        char piece[256];
        for (;;)
        {
            const uint32_t read = transport.read(piece, sizeof(piece));
            if (read == 0)
            {
                reply.end();
                break;
            }
            if (reply.feed(piece, read)) break;
        }
    }
    result.status = reply.status();
    if (!reply.complete() || reply.close()) transport.close();
    if (reply.complete() && parse(job.kind, body, reply.size(), result))
        result.net = Result::Net::Replied;
    // An error status says enough without a body that can be read.
    else if (reply.status() >= 400)
        result.net = Result::Net::Replied;
    return result;
}
}  // namespace TelegramWire
