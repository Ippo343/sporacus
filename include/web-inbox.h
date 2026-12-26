#pragma once

// Messages on their way from the server's task to the loop: put together from their pieces into
// fixed slots, taken in the order they were completed. The owner locks around every call; the
// text next() gave stays untouched until done().

#include <cstdint>
#include <cstring>

#include "web-api.h"

class WebInbox
{
   public:
    static constexpr uint32_t kSlots = 6;
    static constexpr uint32_t kPerClient = 2;  // waiting at once

    enum class Result : uint8_t
    {
        Taken,
        Busy,  // no room
    };

    // A piece of `client`'s message of `total` (< WebApi::kMessageSize) bytes, the pieces in order.
    Result add(uint32_t client, uint32_t index, uint32_t total, const uint8_t* data,
               uint32_t length)
    {
        if (total >= WebApi::kMessageSize || index > total || length > total - index)
            return Result::Busy;
        Slot* slot = filling(client);
        if (index == 0)
        {
            if (slot != nullptr) free(*slot);  // cut off by a new one
            slot = claim(client);
        }
        // The first piece was refused: so is the rest, silently.
        else if (slot == nullptr || index != slot->length)
            return Result::Taken;
        if (slot == nullptr) return Result::Busy;
        std::memcpy(slot->text + index, data, length);
        slot->length = index + length;
        if (slot->length == total)
        {
            slot->text[total] = '\0';
            slot->state = State::Ready;
            slot->order = ++mOrder;
        }
        return Result::Taken;
    }

    // The oldest complete message, or nullptr.
    char* next(uint32_t& client)
    {
        Slot* oldest = nullptr;
        for (Slot& slot : mSlots)
            if (slot.state == State::Ready && (oldest == nullptr || slot.order < oldest->order))
                oldest = &slot;
        if (oldest == nullptr) return nullptr;
        oldest->state = State::Taken;
        client = oldest->client;
        return oldest->text;
    }
    // Wipes what next() gave: it may hold a password.
    void done()
    {
        for (Slot& slot : mSlots)
            if (slot.state == State::Taken) free(slot);
    }
    void drop(uint32_t client)
    {
        for (Slot& slot : mSlots)
            if (slot.client == client && slot.state != State::Taken) free(slot);
    }

   private:
    enum class State : uint8_t
    {
        Free,
        Filling,
        Ready,
        Taken,
    };
    struct Slot
    {
        State state = State::Free;
        uint32_t client = 0;
        uint32_t length = 0;
        uint32_t order = 0;
        char text[WebApi::kMessageSize] = {};
    };

    static void free(Slot& slot)
    {
        for (volatile char* c = slot.text; c < slot.text + sizeof(slot.text); ++c) *c = '\0';
        slot.state = State::Free;
        slot.client = slot.length = 0;
    }
    Slot* filling(uint32_t client)
    {
        for (Slot& slot : mSlots)
            if (slot.state == State::Filling && slot.client == client) return &slot;
        return nullptr;
    }
    Slot* claim(uint32_t client)
    {
        Slot* found = nullptr;
        uint32_t held = 0;
        for (Slot& slot : mSlots)
        {
            if (slot.state == State::Free)
                found = &slot;
            else if (slot.client == client)
                ++held;
        }
        if (found == nullptr || held >= kPerClient) return nullptr;
        found->state = State::Filling;
        found->client = client;
        found->length = 0;
        return found;
    }

    Slot mSlots[kSlots];
    uint32_t mOrder = 0;
};
