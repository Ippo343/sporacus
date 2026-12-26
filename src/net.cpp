#include "net.h"

#include <Arduino.h>
#include <DNSServer.h>
#include <ESPmDNS.h>
#include <Preferences.h>
#include <WiFi.h>
#include <esp_netif.h>
#include <esp_sntp.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <sys/time.h>

#include <atomic>
#include <cinttypes>
#include <ctime>

#include "history-task.h"
#include "serial-console.h"

namespace
{
constexpr char kNamespace[] = "net";
constexpr char kNetworksKey[] = "wifi";
constexpr char kNameKey[] = "name";
constexpr char kZoneKey[] = "zone";
constexpr uint8_t kApChannel = 1;
constexpr uint32_t kLeaveMs = 100;  // the driver refuses a new network or a scan until it has left

NetCore net;
DNSServer dns;
RTC_NOINIT_ATTR WallClock::Note clockNote;  // outlives a restart that keeps power
std::atomic<uint16_t> disconnectReason{0};  // from the WiFi event task
std::atomic<uint32_t> ntpUnix{0};           // from the network task
bool apUp = false;
bool sntpStarted = false;
bool scanning = false;
bool pendingScan = false;
uint32_t secondMs = 0;
uint32_t leftMs = 0;
int8_t pendingJoin = -1;
uint32_t beginTookMs = 0;

uint32_t uptimeS() { return static_cast<uint32_t>(esp_timer_get_time() / 1000000); }

bool warmReset()
{
    const esp_reset_reason_t reason = esp_reset_reason();
    return reason == ESP_RST_SW || reason == ESP_RST_PANIC || reason == ESP_RST_INT_WDT ||
           reason == ESP_RST_TASK_WDT || reason == ESP_RST_WDT;
}

void load()
{
    Preferences preferences;
    if (!preferences.begin(kNamespace)) return;
    WifiNetworks stored;
    if (preferences.getBytesLength(kNetworksKey) == sizeof(stored) &&
        preferences.getBytes(kNetworksKey, &stored, sizeof(stored)) == sizeof(stored) &&
        stored.sound())
        net.networks = stored;
    char text[64];
    if (preferences.isKey(kNameKey) && preferences.getString(kNameKey, text, sizeof(text)) > 0)
        net.setName(text);
    if (preferences.isKey(kZoneKey) && preferences.getString(kZoneKey, text, sizeof(text)) > 0)
        net.setZone(text);
    net.nameDirty = net.zoneDirty = net.nameChanged = false;
    preferences.end();
}

// A failed write is reported once; the value then lasts until the restart.
void save()
{
    if (!net.networksDirty && !net.nameDirty && !net.zoneDirty) return;
    Preferences preferences;
    bool ok = preferences.begin(kNamespace);
    if (ok && net.networksDirty)
        ok = preferences.putBytes(kNetworksKey, &net.networks, sizeof(net.networks)) ==
             sizeof(net.networks);
    if (ok && net.nameDirty) ok = preferences.putString(kNameKey, net.name()) > 0;
    if (ok && net.zoneDirty) ok = preferences.putString(kZoneKey, net.zone()) > 0;
    preferences.end();
    net.networksDirty = net.nameDirty = net.zoneDirty = false;
    if (!ok) SerialConsole::print("net: could not save");
}

// Without the DNS offer a phone never asks us, so never opens the setup page by itself.
void offerDns()
{
    esp_netif_t* netif = esp_netif_get_handle_from_ifkey("WIFI_AP_DEF");
    if (netif == nullptr) return;
    esp_netif_dns_info_t info = {};
    info.ip.type = ESP_IPADDR_TYPE_V4;
    info.ip.u_addr.ip4.addr = static_cast<uint32_t>(WiFi.softAPIP());
    esp_netif_dhcps_stop(netif);
    esp_netif_set_dns_info(netif, ESP_NETIF_DNS_MAIN, &info);
    esp_netif_dhcps_start(netif);
}

void startAp()
{
    if (!WiFi.softAP(net.name(), nullptr, kApChannel))
        SerialConsole::print("wifi: access point failed");
    WiFi.softAPbandwidth(WIFI_BW_HT20);  // HT40 drops phones in a crowded band
    offerDns();
}

void setAp(bool on)
{
    const uint32_t startMs = millis();
    if (on)
    {
        WiFi.mode(WIFI_AP_STA);
        startAp();
        dns.start(53, "*", WiFi.softAPIP());
        net.radio.apIp = static_cast<uint32_t>(WiFi.softAPIP());
    }
    else
    {
        dns.stop();
        WiFi.softAPdisconnect(true);
    }
    apUp = on;
    SerialConsole::print("wifi: access point %s (%" PRIu32 " ms)", on ? "up" : "down",
                         static_cast<uint32_t>(millis() - startMs));
}

void startMdns()
{
    char label[DeviceName::kSize];
    DeviceName::hostLabel(net.name(), label);
    WiFi.setHostname(label);  // the DHCP name, from the next restart
    MDNS.end();
    if (!MDNS.begin(label)) SerialConsole::print("net: mDNS failed");
}

void collectScan()
{
    const int16_t count = WiFi.scanComplete();
    if (count == WIFI_SCAN_RUNNING) return;
    scanning = false;
    static NetCore::Found found[NetCore::kMaxScan];
    uint32_t kept = 0;
    // The driver lists the strongest first.
    for (int16_t i = 0; i < count && kept < NetCore::kMaxScan; ++i)
    {
        const String ssid = WiFi.SSID(i);
        bool listed = ssid.length() == 0;
        for (uint32_t k = 0; k < kept && !listed; ++k) listed = ssid == found[k].ssid;
        if (listed) continue;
        strlcpy(found[kept].ssid, ssid.c_str(), sizeof(found[kept].ssid));
        found[kept].rssi = static_cast<int8_t>(WiFi.RSSI(i));
        found[kept].open = WiFi.encryptionType(i) == WIFI_AUTH_OPEN;
        ++kept;
    }
    WiFi.scanDelete();
    net.scanDone(found, kept);
}

void updateClock(uint32_t nowMs)
{
    const uint32_t synced = ntpUnix.exchange(0);
    if (synced != 0) net.ntpTime(synced);
    if (net.clockDirty)
    {
        if (net.clock().source() == ClockSource::Phone)
        {
            const timeval now = {static_cast<time_t>(net.unixNow()), 0};
            settimeofday(&now, nullptr);
        }
        net.clockDirty = !HistoryTask::clockKnown(net.unixNow());
        secondMs = nowMs - 1000;  // note it now
    }
}
}  // namespace

NetCore& Net::core() { return net; }

void Net::flush() { save(); }

void Net::begin()
{
    const uint32_t startMs = millis();
    load();
    net.restoreClock(clockNote, warmReset(), static_cast<uint32_t>(time(nullptr)), uptimeS());
    WiFi.persistent(false);  // the driver keeps no copy of a password
    WiFi.setAutoReconnect(false);
    WiFi.onEvent([](arduino_event_id_t, arduino_event_info_t info)
                 { disconnectReason = info.wifi_sta_disconnected.reason; },
                 ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
    sntp_set_time_sync_notification_cb([](timeval* now)
                                       { ntpUnix = static_cast<uint32_t>(now->tv_sec); });
    char label[DeviceName::kSize];
    DeviceName::hostLabel(net.name(), label);
    WiFi.setHostname(label);  // before the interface exists
    WiFi.mode(WIFI_STA);
    startMdns();
    beginTookMs = millis() - startMs;
}

void Net::update(uint32_t nowMs, bool quiet)
{
    static bool wasLinked = false;
    const bool linked = WiFi.STA.hasIP();
    if (linked != wasLinked || (linked && nowMs - secondMs >= 1000))
    {
        net.radio.ip = static_cast<uint32_t>(WiFi.localIP());
        net.radio.rssi = static_cast<int8_t>(WiFi.RSSI());
        strlcpy(net.radio.ssid, WiFi.SSID().c_str(), sizeof(net.radio.ssid));
    }
    net.radio.linked = linked;
    const uint16_t reason = disconnectReason.exchange(0);
    // While a join waits, a reason is about the network just left.
    if (reason != 0 && pendingJoin < 0) net.radio.reason = reason;
    if (linked) pendingJoin = -1;  // WiFi.begin() would drop the link, and wait for that

    const NetCore::Orders orders = net.tick(nowMs, uptimeS());
    if (orders.leave)
    {
        WiFi.STA.disconnect(false, 0);
        leftMs = nowMs;
        pendingJoin = -1;
    }
    if (orders.accessPoint != apUp) setAp(orders.accessPoint);
    if (orders.join >= 0) pendingJoin = orders.join;
    if (pendingJoin >= 0 && nowMs - leftMs >= kLeaveMs)
    {
        const WifiNetwork& network = net.networks.list[pendingJoin];
        pendingJoin = -1;
        disconnectReason = 0;
        WiFi.begin(network.ssid, network.password[0] != '\0' ? network.password : nullptr);
    }
    if (orders.scan) pendingScan = true;
    if (pendingScan && nowMs - leftMs >= kLeaveMs)  // refused while still leaving, too
    {
        pendingScan = false;
        scanning = WiFi.scanNetworks(true) != WIFI_SCAN_FAILED;
        if (!scanning) net.scanDone(nullptr, 0);
    }
    if (scanning) collectScan();

    if (linked != wasLinked)
    {
        wasLinked = linked;
        if (linked)
            SerialConsole::print("wifi: connected to %s, %s", net.radio.ssid,
                                 WiFi.localIP().toString().c_str());
        else
            SerialConsole::print("wifi: disconnected");
    }
    if (linked && !sntpStarted)
    {
        configTime(0, 0, "pool.ntp.org", "time.nist.gov");
        sntpStarted = true;
    }
    if (net.nameChanged)
    {
        net.nameChanged = false;
        startMdns();
        if (apUp) startAp();
    }
    updateClock(nowMs);
    if (net.clock().source() != ClockSource::Unknown && nowMs - secondMs >= 1000)
        clockNote = net.clock().note(static_cast<uint32_t>(time(nullptr)));
    if (nowMs - secondMs >= 1000) secondMs = nowMs;
    if (quiet) save();
}

void Net::printStatus()
{
    SerialConsole::print("net: %s, %u saved networks, started in %" PRIu32 " ms", net.name(),
                         static_cast<unsigned>(net.networks.count), beginTookMs);
}
