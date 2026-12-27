// The console, control logic and OutputGuard of the firmware behind a pipe, for test_harness.py.
// In: "<millis> <bytes as hex>" per step. Out: what the board would print, then a line with ".".
// Stands in for src/main.cpp only: the loop, the banner and reboot.

#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>

#include "console.h"
#include "dht11-decoder.h"
#include "line-reader.h"
#include "mem-store.h"
#include "persistence.h"
#include "sim-history.h"
#include "wiring-setup.h"

namespace
{
constexpr TrustedRange kRange = Dht11Decoder::kTrustedRange;

MemStore store;      // outlives a reboot, as NVS does
SimHistory history;  // and this, as flash does

struct Firmware
{
    FakeSensor real{kRange};
    Control control{real, kRange};
    WiringStore wiring{store};
    Persistence persistence{store};
    GrowLifecycle lifecycle{control, persistence, history};
    LineReader reader;
    NetCore net;  // no radio: never connects, finds nothing
    uint32_t bootMs;
    const char* resetReason;

    Firmware(uint32_t nowMs, const char* reason) : bootMs(nowMs), resetReason(reason)
    {
        wiring.load();
        WiringSetup::apply(wiring, control);
        if (control.wired) real.set(215, 800);
        persistence.restore(control);
    }

    uint32_t lastMs = 0;

    // The real loop comes round every millisecond or so, which the fast clock needs.
    void catchUp(uint32_t upMs)
    {
        while (control.fast.on() && upMs - lastMs > 10) update(lastMs + 10);
    }

    void update(uint32_t upMs)
    {
        lastMs = upMs;
        if (net.tick(upMs, upMs / 1000).scan) net.scanDone(nullptr, 0);
        control.update(upMs);
        persistence.update(control, {upMs / 1000, net.unixNow(), history.history.boot(), 0});
        lifecycle.update(upMs / 1000);
        persistence.save(control);
    }
};
}  // namespace

// Any argument: a new box, without a wiring.
int main(int argc, char**)
{
    if (argc == 1)
    {
        Wiring wired;
        wired.onLevel = 0;
        WiringStore(store).save(wired);
    }
    std::unique_ptr<Firmware> board = std::make_unique<Firmware>(0, "power-on");
    std::string step;
    while (std::getline(std::cin, step))
    {
        const uint32_t nowMs = static_cast<uint32_t>(std::strtoul(step.c_str(), nullptr, 10));
        const uint32_t upMs = nowMs - board->bootMs;
        bool reboot = false;
        board->catchUp(upMs);
        for (size_t i = step.find(' ') + 1; i + 1 < step.size() && !reboot; i += 2)
        {
            const char byte =
                static_cast<char>(std::strtoul(step.substr(i, 2).c_str(), nullptr, 16));
            const LineReader::Result result = board->reader.feed(byte, upMs);
            if (result == LineReader::Result::None) continue;
            char reply[Console::kReplySize] = {};
            Console::Action action = Console::Action::None;
            if (result == LineReader::Result::Line)
            {
                const Console::DeviceInfo info{
                    "sim",
                    board->resetReason,
                    1000,
                    "none",
                    &history,
                    &board->net,
                    nullptr,
                    0,
                    &board->lifecycle,
                    {upMs / 1000, board->net.unixNow(), history.history.boot()},
                    &board->wiring};
                action = Console::handle(board->reader.line(), upMs, board->control, info, reply,
                                         sizeof(reply));
            }
            else { Console::reject("not a command", reply, sizeof(reply)); }
            if (action == Console::Action::Banner) std::puts("Sporacus sim");
            if (reply[0] != '\0') std::puts(reply);
            board->update(upMs);
            reboot = action == Console::Action::Reboot;
        }
        reboot = reboot || board->control.fast.over();
        history.window();
        if (reboot) history.boot();
        if (reboot)
            board = std::make_unique<Firmware>(nowMs, "software");
        else
            board->update(upMs);
        std::puts(".");
        std::fflush(stdout);
    }
}
