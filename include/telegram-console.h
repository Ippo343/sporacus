#pragma once

// The console's `telegram` (docs/console-telegram.md). Returns why it rejects the words, or
// nullptr. The token is taken and never written into a reply.

#include <cinttypes>
#include <cstdint>
#include <cstring>

#include "telegram.h"

namespace TelegramConsole
{
inline const char* stateName(Telegram::State state)
{
    constexpr const char* kNames[] = {
        "off",          "token-rejected", "waiting-wifi", "waiting-clock", "certificate-date",
        "rate-limited", "unreachable",    "chat-refused", "no-chat",       "connected"};
    static_assert(sizeof(kNames) / sizeof(*kNames) ==
                  static_cast<uint32_t>(Telegram::State::Connected) + 1);
    return kNames[static_cast<uint8_t>(state)];
}

template <typename Reply>
const char* telegram(const char* const* args, uint32_t count, uint32_t nowMs, uint32_t random,
                     Telegram& tg, Reply& reply)
{
    const char* const usage = "expected: [token <token> | code | test | commands on|off | off]";
    const char* error = nullptr;
    if (count == 2 && std::strcmp(args[0], "token") == 0)
        error = tg.setToken(args[1]);
    else if (count == 1 && std::strcmp(args[0], "code") == 0)
        error = tg.startCode(random, nowMs);
    else if (count == 1 && std::strcmp(args[0], "test") == 0)
        error = tg.test();
    else if (count == 1 && std::strcmp(args[0], "off") == 0)
        tg.off();
    else if (count == 2 && std::strcmp(args[0], "commands") == 0 &&
             (std::strcmp(args[1], "on") == 0 || std::strcmp(args[1], "off") == 0))
        tg.setCommands(args[1][1] == 'n');
    else if (count != 0)
        return usage;
    if (error != nullptr) return error;

    reply.add(",\"state\":\"%s\",\"token\":%s,\"bot\":\"%s\",\"chat\":%s", stateName(tg.state()),
              tg.configured() ? "true" : "false", tg.bot(), tg.chat() != 0 ? "true" : "false");
    if (tg.code(nowMs) != nullptr)
        reply.add(",\"code\":\"%s\",\"code_s\":%" PRIu32, tg.code(nowMs),
                  (tg.codeLeftMs(nowMs) + 999) / 1000);
    reply.add(",\"commands\":%s,\"live\":%s", tg.commands() ? "true" : "false",
              tg.live() ? "true" : "false");
    reply.add(",\"test_pending\":%s,\"last_status\":%u", tg.testPending() ? "true" : "false",
              static_cast<unsigned>(tg.lastStatus()));
    return nullptr;
}
}  // namespace TelegramConsole
