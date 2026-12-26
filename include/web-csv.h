#pragma once

// CSV downloads, a chunk at a time: a tier or the events of the history, or one report. The same
// for the web server and the development server. Every read takes the history, copies a little and
// lets go, so that nothing is held while the network is slow.

#include <cinttypes>
#include <cstdint>
#include <cstring>
#include <optional>

#include "console.h"
#include "report-csv.h"

class CsvDownload
{
   public:
    static constexpr int32_t kBusy = -1;
    static constexpr uint32_t kSteps = 16;  // per read, of LogWalker::kSlotsPerStep slots each

    // `what`: "fine", "medium", "coarse", "events" or "report"; `report` is its number.
    // False if there is no such download.
    bool open(HistoryPort& port, const char* what, uint32_t report = 0)
    {
        mPort = &port;
        mTier.reset();
        mEvents.reset();
        mCursor = ReportCsv::Cursor();
        mLine.clear();
        mAt = 0;
        mHeading = false;
        mEnd = false;
        mReport = 0;
        for (uint32_t i = 0; i < kLogs; ++i)
            if (std::strcmp(what, HistoryConsole::kLogNames[i]) == 0)
            {
                mLog = i;
                return true;
            }
        mLog = kLogs;
        mReport = report;
        if (std::strcmp(what, "report") != 0 || report == 0) return false;
        if (port.acquire() == nullptr) return true;  // read() will tell
        GrowStore* const store = port.grows();
        const bool there =
            store != nullptr && store->mounted() && store->reports().find(report) != kUnknown;
        port.release();
        return there;
    }

    // Up to `size` more bytes; 0 at the end, kBusy if nothing could be had yet.
    int32_t read(char* out, uint32_t size)
    {
        History* const history = mPort->acquire();
        if (history == nullptr) return kBusy;
        uint32_t used = 0;
        if (mLog == kLogs)
            used = report(out, size);
        else
            used = log(*history, out, size);
        mPort->release();
        if (used > 0) return static_cast<int32_t>(used);
        return mEnd ? 0 : kBusy;
    }

    // Gives up on what is left.
    uint32_t abandon(char* out, uint32_t size) { return mEnd ? 0 : incomplete(out, size); }

   private:
    // The last line of a file that is not whole, which would else look it.
    uint32_t incomplete(char* out, uint32_t size)
    {
        mEnd = true;
        mAt = mLine.length();
        constexpr char kNote[] = "\r\n\"incomplete: the rest could not be read\"\r\n";
        const uint32_t length = sizeof(kNote) - 1 < size ? sizeof(kNote) - 1 : size;
        std::memcpy(out, kNote, length);
        return length;
    }

    uint32_t report(char* out, uint32_t size)
    {
        if (mEnd) return 0;
        GrowStore* const store = mPort->grows();
        if (store == nullptr || !store->mounted()) return 0;
        const uint32_t slot = store->reports().find(mReport);
        if (slot == kUnknown)  // deleted meanwhile
        {
            return incomplete(out, size);  // deleted meanwhile
        }
        ReportCsv csv(store->reports(), slot);
        const uint32_t used = csv.read(mCursor, out, size);
        mEnd = used == 0;
        return used;
    }

    uint32_t log(const History& history, char* out, uint32_t size)
    {
        uint32_t used = 0;
        for (uint32_t steps = 0; used < size;)
        {
            if (mAt < mLine.length())
            {
                const uint32_t left = mLine.length() - mAt;
                const uint32_t n = left < size - used ? left : size - used;
                std::memcpy(out + used, mLine.data() + mAt, n);
                used += n;
                mAt += n;
                continue;
            }
            if (mEnd) break;
            mLine.clear();
            mAt = 0;
            const LogWalker::Step step = next(history);
            if (step == LogWalker::Step::End) mEnd = true;
            if (step == LogWalker::Step::More && ++steps == kSteps) break;
        }
        return used;
    }

    // Fills mLine with the heading or an entry's row.
    LogWalker::Step next(const History& history)
    {
        if (!mHeading)
        {
            mHeading = true;
            if (mLog == kTiers)
                heading({"time_utc", "boot", "uptime_s", "event", "detail", "value", "before",
                         "after", "by", "who", "fake"});
            else
                heading({"time_utc", "boot", "uptime_s", "temperature_c", "temperature_min",
                         "temperature_max", "humidity", "humidity_min", "humidity_max", "fans_s",
                         "mist_s", "out_of_range", "gap"});
            return LogWalker::Step::Entry;
        }
        if (mLog == kTiers)
        {
            if (!mEvents) mEvents.emplace(history);
            EventEntry e;
            const LogWalker::Step step = mEvents->next(e);
            if (step == LogWalker::Step::Entry) event(e);
            return step;
        }
        if (!mTier) mTier.emplace(history, static_cast<Tier>(mLog));
        HistoryEntry e;
        const LogWalker::Step step = mTier->next(e);
        if (step == LogWalker::Step::Entry) sample(e);
        return step;
    }

    void heading(std::initializer_list<const char*> names)
    {
        for (const char* name : names) mLine.text(name);
        mLine.end();
    }

    void start(uint32_t unixS, uint32_t boot, uint32_t uptimeS)
    {
        mLine.date(unixS);
        mLine.number("%" PRIu32, boot);
        mLine.number("%" PRIu32, uptimeS);
    }

    void sample(const HistoryEntry& e)
    {
        const Sample& s = e.sample;
        start(e.unixS, e.boot, e.uptimeS);
        if (!s.valid)
            for (uint32_t i = 0; i < 6; ++i) mLine.empty();
        else
            for (const int32_t value :
                 {int32_t{s.temperature}, int32_t{s.temperatureMin}, int32_t{s.temperatureMax},
                  int32_t{s.humidity}, int32_t{s.humidityMin}, int32_t{s.humidityMax}})
                mLine.tenths(value);
        mLine.number("%u", s.fansS);
        mLine.number("%u", s.misterS);
        mLine.text(s.above ? "above" : s.below ? "below" : "");
        mLine.number("%d", e.gap ? 1 : 0);
        mLine.end();
    }

    void event(const EventEntry& e)
    {
        const Event& v = e.event;
        start(e.unixS, e.boot, v.uptimeS);
        mLine.text(HistoryConsole::kindName(v.kind));
        if (v.kind == EventKind::Setting)
        {
            const bool known = v.code < kSettingsCount;
            mLine.text(known ? kSettings[v.code].name : "?");
            mLine.empty();
            for (const int16_t value : {v.before, v.after})
                if (known && Console::detail::inTenths(kSettings[v.code].unit))
                    mLine.tenths(value);
                else
                    mLine.number("%d", value);
            mLine.text(sourceName(v.source));
            mLine.text(v.who);
        }
        else
        {
            mLine.number("%u", v.code);
            mLine.number("%u", v.value);
            for (uint32_t i = 0; i < 4; ++i) mLine.empty();
        }
        mLine.number("%d", v.fake ? 1 : 0);
        mLine.end();
    }

    HistoryPort* mPort = nullptr;
    std::optional<HistoryReader> mTier;
    std::optional<EventReader> mEvents;
    ReportCsv::Cursor mCursor;
    CsvLine mLine;
    uint32_t mAt = 0;  // of mLine, already given out
    uint32_t mLog = 0;
    uint32_t mReport = 0;
    bool mHeading = false;
    bool mEnd = false;
};
