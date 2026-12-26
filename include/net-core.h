#pragma once

// Everything about the network and the clock that needs no hardware. src/net.cpp does what tick()
// asks of the radio, saves what is marked dirty, and reports back through radio, scanDone() and
// ntpTime(). The console, and later the web server and status light, read and write it from loop().

#include <cstdint>
#include <cstring>

#include "control.h"
#include "device-name.h"
#include "local-time.h"
#include "tz-table.h"
#include "wall-clock.h"
#include "wifi-connection.h"
#include "wifi-networks.h"

struct NetStatus
{
    bool connected;
    bool connecting;
    bool accessPoint;
    char network[33];  // joined or being joined, else the access point's
    uint32_t ip;       // 0 if neither
    int8_t rssi;       // 0 unless connected
    ClockSource clock;
    uint32_t unixS;  // 0 while unknown
};

class NetCore
{
   public:
    static_assert(WifiNetworks::kMax <= WifiConnection::kMaxNetworks);
    static constexpr uint32_t kMaxScan = 10;
    static constexpr uint32_t kScanTimeoutMs = 10000;
    static constexpr uint32_t kMaxLossS = 86400;

    struct Radio
    {
        bool linked = false;  // has an address
        uint16_t reason = 0;  // of the latest disconnect, taken by tick()
        uint32_t ip = 0;
        uint32_t apIp = 0;
        int8_t rssi = 0;
        char ssid[33] = {};
    };

    struct Found
    {
        char ssid[33];
        int8_t rssi;
        bool open;
    };

    struct Orders
    {
        bool leave;
        int8_t join;  // index into networks.list, or -1
        bool scan;
        bool accessPoint;
    };

    enum class Scan : uint8_t
    {
        None,
        Running,
        Done,
    };

    NetCore() { std::strcpy(mName, "Sporacus"); }

    Radio radio;
    WifiNetworks networks;
    bool networksDirty = false;
    bool nameDirty = false;
    bool zoneDirty = false;
    bool nameChanged = false;  // the access point and .local name need renewing
    bool clockDirty = false;   // the history has yet to hear the time

    Orders tick(uint32_t nowMs, uint32_t uptimeS)
    {
        mNowMs = nowMs;
        mUptimeS = uptimeS;
        mLoss.update(nowMs);
        const bool lost = mLoss.running();
        const bool linked = radio.linked && !lost;
        JoinFailure failure = joinFailure(radio.reason);
        radio.reason = 0;
        if (mFakeFailure) failure = JoinFailure::NotFound;
        mFakeFailure = false;
        if (mScan == Scan::Running && !mScanWanted && nowMs - mScanMs >= kScanTimeoutMs)
            scanDone(nullptr, 0);

        const WifiConnection::Step step =
            mConnection.tick(nowMs, networks.count, linked, failure, mScan != Scan::Running);
        if (mConnection.online() && !mWasOnline && mConnection.joined() >= 0 &&
            networks.promote(static_cast<uint32_t>(mConnection.joined())))
            networksDirty = true;
        mWasOnline = mConnection.online();

        Orders orders{step.leave || (lost && !mWasLost), step.join, false,
                      mConnection.accessPoint()};
        mWasLost = lost;
        if (lost && orders.join >= 0)
        {
            orders.join = -1;
            mFakeFailure = true;
        }
        if (mScanWanted && mConnection.joining() < 0)
        {
            mScanWanted = false;
            mScanMs = nowMs;
            orders.scan = true;
        }
        return orders;
    }

    // Saved networks.
    const char* addNetwork(const char* ssid, const char* password)
    {
        const char* error = networks.add(ssid, password);
        if (error == nullptr) changed();
        return error;
    }
    bool removeNetwork(const char* ssid)
    {
        const bool removed = networks.remove(ssid);
        if (removed) changed();
        return removed;
    }

    // The web server calls this for every request that comes over the access point.
    void portalActivity() { mConnection.portalActivity(mNowMs); }
    // As if the WiFi were gone, for tests. 0 ends it.
    void simulateLoss(uint32_t seconds)
    {
        if (seconds == 0)
            mLoss.stop();
        else
            mLoss.start(mNowMs, seconds * 1000);
    }

    void startScan()
    {
        if (mScan == Scan::Running) return;
        mScan = Scan::Running;
        mScanWanted = true;
    }
    void scanDone(const Found* found, uint32_t count)
    {
        mFound = count < kMaxScan ? count : kMaxScan;
        for (uint32_t i = 0; i < mFound; ++i) mScanList[i] = found[i];
        mScan = Scan::Done;
        mScanWanted = false;
    }
    Scan scanState() const { return mScan; }
    uint32_t scanCount() const { return mFound; }
    const Found& scanned(uint32_t i) const { return mScanList[i]; }

    // Name.
    const char* name() const { return mName; }
    const char* setName(const char* name)
    {
        const char* error = DeviceName::check(name);
        if (error != nullptr || std::strcmp(name, mName) == 0) return error;
        std::strcpy(mName, name);
        nameDirty = nameChanged = true;
        return nullptr;
    }

    // Time zone: "" until one is chosen.
    const char* zone() const { return mZone == nullptr ? "" : mZone->iana; }
    bool setZone(const char* iana)
    {
        const TzTable::Entry* entry = TzTable::find(iana);
        if (entry == nullptr) return false;
        if (entry != mZone) zoneDirty = true;
        mZone = entry;
        return true;
    }

    // Clock.
    bool phoneTime(uint32_t unixS) { return setClock(ClockSource::Phone, unixS); }
    bool ntpTime(uint32_t unixS) { return setClock(ClockSource::Ntp, unixS); }
    bool restoreClock(const WallClock::Note& note, bool warm, uint32_t systemUnix, uint32_t uptimeS)
    {
        mUptimeS = uptimeS;
        if (!mClock.restore(note, warm, systemUnix, uptimeS)) return false;
        clockDirty = true;
        return true;
    }
    const WallClock& clock() const { return mClock; }
    uint32_t unixNow() const { return mClock.unixAt(mUptimeS); }
    // Local time of day in seconds, or -1: also without a zone, since UTC would pass for local.
    int32_t localSeconds() const
    {
        return mZone == nullptr || unixNow() == 0
                   ? -1
                   : LocalTime::secondsOfDay(mZone->posix, unixNow());
    }
    int32_t utcOffset() const
    {
        return mZone == nullptr || unixNow() == 0 ? 0 : LocalTime::offset(mZone->posix, unixNow());
    }

    NetStatus status() const
    {
        NetStatus s{};
        s.connected = mConnection.online();
        s.connecting = mConnection.joining() >= 0;
        s.accessPoint = mConnection.accessPoint();
        const char* network = s.accessPoint ? mName : "";
        if (s.connected)
            network = radio.ssid;
        else if (s.connecting)
            network = networks.list[mConnection.joining()].ssid;
        std::strncpy(s.network, network, sizeof(s.network) - 1);
        s.ip = s.connected ? radio.ip : s.accessPoint ? radio.apIp : 0;
        s.rssi = s.connected ? radio.rssi : 0;
        s.clock = mClock.source();
        s.unixS = unixNow();
        return s;
    }
    const WifiConnection& connection() const { return mConnection; }
    uint32_t nextTryMs() const { return mConnection.nextInMs(mNowMs); }

   private:
    void changed()
    {
        networksDirty = true;
        mConnection.restart(mNowMs);
    }

    bool setClock(ClockSource from, uint32_t unixS)
    {
        if (!mClock.set(from, unixS, mUptimeS)) return false;
        clockDirty = true;
        return true;
    }

    WifiConnection mConnection;
    WallClock mClock;
    Countdown mLoss;
    const TzTable::Entry* mZone = nullptr;
    char mName[DeviceName::kSize] = {};
    Found mScanList[kMaxScan] = {};
    uint32_t mFound = 0;
    uint32_t mScanMs = 0;
    uint32_t mNowMs = 0;
    uint32_t mUptimeS = 0;
    Scan mScan = Scan::None;
    bool mScanWanted = false;
    bool mWasOnline = false;
    bool mWasLost = false;
    bool mFakeFailure = false;
};
