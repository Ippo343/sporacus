#pragma once

// The history task's side of the box for whoever runs the console: history, diary and reports on
// flash in RAM, and for a Control the lifecycle that goes with them.

#include <memory>

#include "fake-flash.h"
#include "grow-lifecycle.h"
#include "mem-store.h"

struct SimHistory : HistoryPort
{
    FakeFlash flash{FlashLayout::kReports.end()};
    History history{flash};
    HistoryWorker worker{history};
    std::unique_ptr<GrowStore> store;

    SimHistory() { boot(); }
    void boot()
    {
        history.mount(history.boot());
        worker.fill(0, 0, 0);  // nothing under way
        store = std::make_unique<GrowStore>(flash, history, worker);
        store->window(false);
    }
    // A turn of the history task.
    void window() { store->window(worker.window()); }

    History* acquire() override { return &history; }
    void release() override {}
    GrowStore* grows() override { return store.get(); }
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
};

struct SimGrows
{
    Control& control;
    SimHistory history;
    MemStore nvs;
    Persistence persistence{nvs};
    GrowLifecycle lifecycle{control, persistence, history};

    explicit SimGrows(Control& control) : control(control) {}
    // What the loop does for a grow after Control::update(), twice: enough for the history task to
    // have done what was asked.
    void loop(uint32_t uptimeS)
    {
        for (uint32_t i = 0; i < 2; ++i)
        {
            persistence.update(control, {uptimeS, 0, history.history.boot(), 0});
            lifecycle.update(uptimeS);
            persistence.save(control);
            history.window();
        }
    }
};
