#pragma once

// Who is connected, how much each may send, and when the live state goes out. The board's server
// and the development server both go by this. Not thread safe: whoever owns it locks it.

#include <cstdint>

#include "web-api.h"
#include "web-guard.h"

// The answer to a message that is not taken, with the request's id where one can be read, so that
// the app knows which of its requests it was. out holds kRefusalSize.
constexpr uint32_t kRefusalSize = 96;
inline void refusal(const char* message, size_t length, const char* error, char* out)
{
    char copy[WebApi::kMessageSize];
    WebRequest request;
    uint32_t id = 0;
    bool known = false;
    if (length < sizeof(copy))
    {
        std::memcpy(copy, message, length);
        copy[length] = '\0';
        known = request.parse(copy) && request.number("id", id);
        // It may hold a password; volatile, so that the wipe is not optimised away.
        for (volatile char* c = copy; c < copy + sizeof(copy); ++c) *c = '\0';
    }
    Console::Reply reply(out, kRefusalSize);
    reply.add("{\"type\":\"reply\"");
    if (known) reply.add(",\"id\":%" PRIu32, id);
    reply.add(",\"ok\":false,\"error\":\"%s\"}", error);
}

class WebClients
{
   public:
    static constexpr uint32_t kMax = 4;

    // False: from another site, or there is no room.
    bool connect(uint32_t id, const char* host, const char* origin, const WebGuard::Us& us,
                 uint32_t nowMs, bool overAp = false)
    {
        if (id == 0 || !WebGuard::originAllowed(origin, host, us)) return false;
        for (Client& client : mClients)
            if (client.id == 0)
            {
                client.id = id;
                client.overAp = overAp;
                client.rate.reset(nowMs);
                return true;
            }
        return false;
    }
    void disconnect(uint32_t id)
    {
        if (Client* client = find(id)) client->id = 0;
    }

    // Why a message of `length` bytes is not taken, or nullptr.
    const char* accept(uint32_t id, size_t length, uint32_t nowMs)
    {
        Client* client = find(id);
        if (client == nullptr) return "not connected";
        if (!client->rate.take(nowMs)) return "too many messages";
        return length < WebApi::kMessageSize ? nullptr : "message too long";
    }

    bool overAp(uint32_t id)
    {
        const Client* client = find(id);
        return client != nullptr && client->overAp;
    }
    uint32_t id(uint32_t slot) const { return mClients[slot].id; }  // 0 for none

    uint32_t count() const
    {
        uint32_t n = 0;
        for (const Client& client : mClients) n += client.id != 0;
        return n;
    }

   private:
    struct Client
    {
        uint32_t id = 0;
        bool overAp = false;
        WebGuard::Rate rate;
    };

    Client* find(uint32_t id)
    {
        for (Client& client : mClients)
            if (id != 0 && client.id == id) return &client;
        return nullptr;
    }

    Client mClients[kMax];
};

// The state goes out once a second, and soon after anything that changes it.
class StatePush
{
   public:
    static constexpr uint32_t kEveryMs = 1000;
    static constexpr uint32_t kSoonMs = 200;  // no closer than this

    void changed() { mChanged = true; }
    // True once when it is time.
    bool due(uint32_t nowMs)
    {
        const uint32_t since = nowMs - mMs;
        if (since < (mChanged ? kSoonMs : kEveryMs)) return false;
        mMs = nowMs;
        mChanged = false;
        return true;
    }

   private:
    uint32_t mMs = 0;
    bool mChanged = true;
};
