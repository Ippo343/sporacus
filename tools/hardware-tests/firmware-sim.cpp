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
#include "fake-flash.h"
#include "line-reader.h"
#include "mem-store.h"
#include "persistence.h"

namespace
{
constexpr TrustedRange kRange = Dht11Decoder::kTrustedRange;

class SimHistory : public HistoryPort
{
   public:
    void boot()
    {
        history.mount(history.boot());
        worker.fill(0, 0, 0);  // nothing under way
    }
    History* acquire() override { return &history; }
    void release() override {}
    bool clear() override
    {
        worker.startClear();
        return true;
    }
    bool fill(uint32_t log, uint32_t count, uint32_t uptimeS) override
    {
        worker.fill(log, count, uptimeS);
        return true;
    }
    bool working() override { return worker.working(); }
    uint32_t dropped() override { return 0; }
    uint32_t errors() override { return 0; }

    FakeFlash flash{FlashLayout::kEvents.end()};
    History history{flash};
    HistoryWorker worker{history};
};

MemStore store;  // outlives a reboot, as NVS does

struct Firmware
{
    FakeSensor real{kRange};
    Control control{real, kRange};
    Persistence persistence{store};
    LineReader reader;
    NetCore net;  // no radio: never connects, finds nothing
    uint32_t bootMs;
    const char* resetReason;

    Firmware(uint32_t nowMs, const char* reason) : bootMs(nowMs), resetReason(reason)
    {
        real.set(215, 800);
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
        persistence.update(control, {upMs / 1000, net.unixNow(), 0, 0});
        persistence.save(control);
    }
};
}  // namespace

int main()
{
    SimHistory history;
    history.boot();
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
                const Console::DeviceInfo info{"sim",  board->resetReason, 1000,
                                               "none", &history,           &board->net};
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
        history.worker.window();
        if (reboot) history.boot();
        if (reboot)
            board = std::make_unique<Firmware>(nowMs, "software");
        else
            board->update(upMs);
        std::puts(".");
        std::fflush(stdout);
    }
}
