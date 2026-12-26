#pragma once

// The saved WiFi networks, the most recently joined first. NVS holds this struct as one blob, so a
// change is kept whole or not at all. A password goes in here and to the radio, nowhere else.

#include <cstddef>
#include <cstdint>
#include <cstring>

struct WifiNetwork
{
    char ssid[33];
    char password[65];
};

struct WifiNetworks
{
    static constexpr uint32_t kMax = 5;
    static constexpr uint8_t kVersion = 1;

    uint8_t version = kVersion;
    uint8_t count = 0;
    WifiNetwork list[kMax] = {};

    // Why the pair cannot be used, or nullptr. The text never holds what was typed.
    static const char* check(const char* ssid, const char* password)
    {
        const size_t name = std::strlen(ssid);
        if (name < 1 || name > 32) return "network name must be 1 to 32 bytes";
        const size_t length = std::strlen(password);
        if (length == 0) return nullptr;  // an open network
        if (length < 8 || length > 64) return "password must be 8 to 64 characters, or none";
        if (length == 64)
            for (const char* c = password; *c != '\0'; ++c)
                if (std::strchr("0123456789abcdefABCDEF", *c) == nullptr)
                    return "a password of 64 characters must be hexadecimal";
        return nullptr;
    }

    int32_t find(const char* ssid) const
    {
        for (uint32_t i = 0; i < count; ++i)
            if (std::strcmp(list[i].ssid, ssid) == 0) return static_cast<int32_t>(i);
        return -1;
    }

    // Goes to the front. A known network gets the new password; a full list drops its oldest.
    const char* add(const char* ssid, const char* password)
    {
        const char* error = check(ssid, password);
        if (error != nullptr) return error;
        int32_t at = find(ssid);
        if (at < 0)
        {
            if (count < kMax) ++count;
            at = count - 1;
        }
        std::memmove(list + 1, list, static_cast<size_t>(at) * sizeof(WifiNetwork));
        list[0] = WifiNetwork{};
        std::memcpy(list[0].ssid, ssid, std::strlen(ssid));
        std::memcpy(list[0].password, password, std::strlen(password));
        return nullptr;
    }

    bool remove(const char* ssid)
    {
        const int32_t at = find(ssid);
        if (at < 0) return false;
        std::memmove(list + at, list + at + 1, (count - at - 1) * sizeof(WifiNetwork));
        list[--count] = WifiNetwork{};
        return true;
    }

    // After a successful join. False if the order did not change.
    bool promote(uint32_t index)
    {
        if (index == 0 || index >= count) return false;
        const WifiNetwork joined = list[index];
        std::memmove(list + 1, list, index * sizeof(WifiNetwork));
        list[0] = joined;
        return true;
    }

    // For a blob that was just loaded.
    bool sound() const
    {
        if (version != kVersion || count > kMax) return false;
        for (uint32_t i = 0; i < count; ++i)
            if (list[i].ssid[32] != '\0' || list[i].password[64] != '\0' ||
                check(list[i].ssid, list[i].password) != nullptr)
                return false;
        return true;
    }
};

// NVS holds it byte for byte: another size or order would drop every saved network.
static_assert(sizeof(WifiNetwork) == 98 && sizeof(WifiNetworks) == 492 &&
              offsetof(WifiNetworks, list) == 2);
