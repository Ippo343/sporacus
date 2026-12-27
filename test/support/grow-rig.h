#pragma once

// A whole board for the grow's tests: history, diary, reports, saved state and the lifecycle, on
// flash and NVS that survive reboot(). The power can be cut at any program, erase or save.

#include <cstring>
#include <memory>
#include <string>

#include "fake-flash.h"
#include "grow-lifecycle.h"
#include "history-recorder.h"
#include "mem-store.h"
#include "report-csv.h"
#include "wiring-setup.h"

namespace GrowRig
{
constexpr TrustedRange kRange = {200, 900};
constexpr uint32_t kUnix = 1800000000;

// What outlives a power cut.
struct Media
{
    FakeFlash flash{FlashLayout::kReports.end()};
    MemStore store;
    uint32_t boots = 0;
    bool wiring = false;  // boot by the saved wiring, as the device does
};

// Counts every write of either kind; the one after `left` is cut.
struct Power
{
    enum class How : uint8_t
    {
        Before,  // nothing of it done
        Torn,    // half of it
        After,   // all of it, but nothing after
    };
    uint32_t left = UINT32_MAX;
    How how = How::Before;
    bool dead = false;
};

class CutFlash : public Flash
{
   public:
    CutFlash(FakeFlash& flash, Power& power) : mFlash(flash), mPower(power) {}
    bool read(uint32_t address, void* data, uint32_t size) override
    {
        return !mPower.dead && mFlash.read(address, data, size);
    }
    bool program(uint32_t address, const void* data, uint32_t size) override
    {
        if (mPower.dead) return false;
        if (mPower.left != 0)
        {
            --mPower.left;
            return mFlash.program(address, data, size);
        }
        mPower.dead = true;
        if (mPower.how == Power::How::After) mFlash.program(address, data, size);
        if (mPower.how == Power::How::Torn)
        {
            mFlash.cutAfter(size / 2);
            mFlash.program(address, data, size);
        }
        return false;
    }
    bool erase(uint32_t address) override
    {
        if (mPower.dead) return false;
        if (mPower.left != 0)
        {
            --mPower.left;
            return mFlash.erase(address);
        }
        mPower.dead = true;
        if (mPower.how == Power::How::After) mFlash.erase(address);
        if (mPower.how == Power::How::Torn)
        {
            mFlash.torn = FakeFlash::Torn::Speckled;
            mFlash.cutAfter(0);
            mFlash.erase(address);
        }
        return false;
    }

   private:
    FakeFlash& mFlash;
    Power& mPower;
};

class CutStore : public Store
{
   public:
    CutStore(MemStore& store, Power& power) : mStore(store), mPower(power) {}
    int32_t read(const char* key, uint8_t* to, uint32_t size) override
    {
        return mStore.read(key, to, size);
    }
    bool write(const char* key, const uint8_t* data, uint32_t size) override
    {
        if (mPower.dead) return false;
        if (mPower.left != 0)
        {
            --mPower.left;
            return mStore.write(key, data, size);
        }
        mPower.dead = true;
        if (mPower.how == Power::How::After) mStore.write(key, data, size);
        if (mPower.how == Power::How::Torn)
        {
            mStore.writesLeft = 0;
            mStore.write(key, data, size);
        }
        return false;
    }

   private:
    MemStore& mStore;
    Power& mPower;
};

struct Board : HistoryPort
{
    CutFlash flash;
    CutStore store;
    History history{flash};
    HistoryWorker worker{history};
    GrowStore grows_{flash, history, worker};
    WiringStore wiring;
    FakeSensor real{kRange};
    Control control{real, kRange};
    Persistence persistence{store};
    GrowLifecycle lifecycle{control, persistence, *this};
    HistoryRecorder recorder;
    uint32_t uptimeS = 0;
    uint32_t unixAtBoot = 0;  // 0: the clock is unknown
    bool noHistory = false;   // it cannot be opened

    Board(Media& media, Power& power)
        : flash(media.flash, power), store(media.store, power), wiring(store)
    {
        media.boots = history.mount(media.boots);
        if (media.wiring)
        {
            wiring.load();
            WiringSetup::apply(wiring, control);
        }
        if (control.wired) real.set(215, 800);
        persistence.restore(control);
        grows_.window(false);
    }

    History* acquire() override { return noHistory ? nullptr : &history; }
    void release() override {}
    GrowStore* grows() override { return &grows_; }
    bool clear() override { return false; }
    bool fill(uint32_t, uint32_t, uint32_t) override { return false; }
    bool working() override { return worker.working(); }
    uint32_t dropped() override { return 0; }
    uint32_t errors() override { return 0; }

    uint32_t unixNow() const { return unixAtBoot == 0 ? 0 : unixAtBoot + uptimeS; }
    GrowLifecycle::Now now() const { return {uptimeS, unixNow(), history.boot()}; }
    void clockKnown(uint32_t unixS)
    {
        unixAtBoot = unixS - uptimeS;
        history.clockKnown(unixS, uptimeS);
        grows_.clockKnown(history.boot(), history.offset());
    }

    // One turn of the loop and of the history task.
    void step(uint32_t seconds = 1, bool fans = false, bool mister = false,
              const SensorReading* reading = nullptr)
    {
        uptimeS += seconds;
        control.update(uptimeS * 1000);
        persistence.update(control, {uptimeS, unixNow(), history.boot(), 0});
        lifecycle.update(uptimeS);
        persistence.save(control);
        SensorReading none;
        recorder.update(uptimeS * 1000ULL, reading != nullptr ? *reading : none, false, fans,
                        mister, [&](Tier tier, uint32_t startS, const Sample& sample)
                        { history.append(tier, startS, sample); });
        if (!noHistory) grows_.window(worker.window());
    }

    void idle(uint32_t steps = 8)
    {
        for (uint32_t i = 0; i < steps; ++i) step();
    }
    // False if it is still finishing after plenty of turns.
    bool run(uint32_t steps = 400)
    {
        for (uint32_t i = 0; i < steps; ++i)
        {
            step();
            if (!lifecycle.finishing()) return true;
        }
        return false;
    }

    const char* add(DiaryType type, const char* text, uint32_t grams = 0, uint32_t unixS = 0)
    {
        DiaryOp op;
        op.type = type;
        std::strcpy(op.text, text);
        op.grams = grams;
        op.unixS = unixS;
        op.boot = history.boot();
        op.uptimeS = uptimeS;
        const char* error = grows_.edit(op);
        idle(2);
        return error != nullptr ? error : grows_.editError();
    }

    std::string csv(uint32_t seq)
    {
        ReportCsv reader(grows_.reports(), grows_.reports().find(seq));
        ReportCsv::Cursor cursor;
        std::string all;
        char chunk[64];
        for (uint32_t n; (n = reader.read(cursor, chunk, sizeof(chunk))) != 0;)
            all.append(chunk, n);
        return all;
    }
};

// A board that is there as long as the power is.
struct Rig
{
    Media media;
    Power power;
    std::unique_ptr<Board> board;

    Rig() { reboot(); }
    void reboot()
    {
        board.reset();
        media.flash.powerOn();
        media.store.powerOn();
        power = Power();
        board = std::make_unique<Board>(media, power);
    }
};
}  // namespace GrowRig
