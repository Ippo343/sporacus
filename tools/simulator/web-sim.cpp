// The firmware's core behind the app's interface, on the box model: the program behind
// web-server.py (see README.md). The core is the firmware's own; only the box, the radio,
// Telegram's answers and the flash are made up. With "telegram" the answers are real: the jobs go
// out through web-server.py, on the real clock.
//
// In, one command a line:        Out, any number of lines, then "."
//   tick <ms>                      send <client|*> <json>      advances the box
//   conn <id> <host> <origin|->    ok | no
//   msg <id> <hex>                 send ...
//   gone <id>
//   host <host>                    ok | no
//   cached <hex> <etag>            ok | no  (If-None-Match)
//   csv <what> <report>            csv <hex> ..., or no
//   origin <host> <origin|->       ok | no
//   sim <what> <value>             state <json>, after `restart` for a power cut
//   tgr <job> ok|fail|date <hex>   what came of a job
// and with "telegram", before any ".": tg <job> <seconds> <hex request>

#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <deque>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>

#include "box-model.h"
#include "dht11-decoder.h"
#include "event-recorder.h"
#include "fake-flash.h"
#include "history-recorder.h"
#include "http-conditional.h"
#include "keeper.h"
#include "mem-store.h"
#include "sim-sensor.h"
#include "telegram-commands.h"
#include "web-csv.h"
#include "web-hub.h"
#include "web-state.h"

namespace
{
constexpr uint64_t kHourMs = 3600000;

// Telegram's clock when it is real: the box's may run faster.
uint32_t steadyMs()
{
    using namespace std::chrono;
    return static_cast<uint32_t>(
        duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

// What web-server.py got over the wire, for the firmware's own exchange() to read.
class Replay : public TelegramWire::Transport
{
   public:
    Replay(const std::string& opened, const std::string& reply) : mOpened(opened), mReply(reply) {}
    Open open(uint32_t) override
    {
        return mOpened == "ok" ? Open::Ok : mOpened == "date" ? Open::BadDate : Open::Failed;
    }
    bool write(const char*, uint32_t) override { return true; }
    uint32_t read(char* to, uint32_t size) override
    {
        const uint32_t n = static_cast<uint32_t>(mReply.copy(to, size, mAt));
        mAt += n;
        return n;
    }
    void close() override {}

   private:
    const std::string mOpened, mReply;
    size_t mAt = 0;
};

struct Scenario
{
    const char* name;
    uint32_t hours;  // of history before it starts
    bool grow;
};
constexpr Scenario kScenarios[] = {
    {"normal", 30, true},      {"dry", 8, true},      {"tank", 8, true},
    {"dead-sensor", 30, true}, {"no-grow", 4, false}, {"reports", 12, true},
    {"wifi-setup", 2, true},
};

// What a power cut leaves alone: the flash, the box, the sensor's element and the time of day.
struct World
{
    FakeFlash flash{FlashLayout::kReports.end()};
    MemStore store;
    BoxModel box;
    SensorElement element{1};
    uint64_t unixMs = 0;
    uint32_t speed = 1;
    bool wifiLost = false;
    const char* sensor = "auto";  // as chosen on the control page
    bool realTelegram = false;
    bool newBox = false;  // without a wiring
    uint32_t jobs = 0;    // given out, so that no reply from before a restart is taken
    // What the board keeps in flash and this model does not.
    WifiNetworks networks;
    std::string name, zone;
    CrashLog::Note crashNote{};  // in the board's RTC memory
};

class Sim : public HistoryPort
{
   public:
    // The board after a power cut, or else after a restart it asked for.
    Sim(World& world, bool powerLost) : mWorld(world)
    {
        mHistory.mount(0);
        mGrows.window(false);
        wire();
        mKeeper.begin(mControl, mWorld.crashNote, false, false, powerLost);
        mTelegram.load(mStore);
        mNet.networks = world.networks;
        if (!world.name.empty()) mNet.setName(world.name.c_str());
        if (!world.zone.empty()) mNet.setZone(world.zone.c_str());
        mPast = pastTime(mHistory);
        Event started;
        started.code = powerLost ? 1 : 3;  // ESP_RST_POWERON, ESP_RST_SW
        mHistory.append(started);
        run(1000, 100);
    }

    // Keeps what the next boot reads and a real board would have saved.
    void cut()
    {
        mWorld.networks = mNet.networks;
        mWorld.name = mNet.name();
        mWorld.zone = mNet.zone();
    }

    Sim(World& world, const Scenario& scenario, uint32_t unixNow) : mWorld(world)
    {
        const std::string which = scenario.name;
        mHistory.mount(0);
        mGrows.window(false);
        mBox.refill();
        mBox.room = which == "dry" ? AirState{30, 21} : AirState{55, 21};
        mWorld.unixMs =
            1000ULL * (unixNow - scenario.hours * 3600 - (which == "reports" ? 6 * 86400 : 0));
        if (!world.newBox)
        {
            Wiring wired;
            wired.onLevel = 0;
            mWiring.save(wired);
        }
        wire();
        mKeeper.begin(mControl, mWorld.crashNote, false, false, false);
        mTelegram.load(mStore);
        if (which != "wifi-setup")
        {
            mNet.addNetwork("Home WiFi", "password-of-home");
            mNet.setZone("Europe/Berlin");
        }
        run(1000, 1000);
        if (which == "reports") pastGrows();
        if (scenario.grow)
        {
            mGrowsDo.start("Shiitake Happens");
            run(5000, 1000);
        }
        if (which == "tank") mBox.tankLeftSeconds = 60;
        const uint64_t history = scenario.hours * kHourMs;
        run(history / 2, 1000);
        if (scenario.grow)
        {
            add(DiaryType::Note, "First pins, left side of the block", 0);
            run(10000, 1000);
            add(DiaryType::Picking, "First flush", 410);
        }
        run(history / 2 - 2 * kHourMs / 3, 1000);
        if (which == "dead-sensor") set("sensor", "dead");
        run(2 * kHourMs / 3, 500);
    }

    // HistoryPort
    History* acquire() override { return &mHistory; }
    void release() override {}
    GrowStore* grows() override { return &mGrows; }
    bool clear() override
    {
        mWorker.startClear();
        return true;
    }
    bool fill(uint32_t, uint32_t, uint32_t) override { return false; }
    bool working() override { return mWorker.working(); }
    uint32_t dropped() override { return 0; }
    uint32_t errors() override { return 0; }

    void run(uint64_t ms, uint32_t stepMs)
    {
        while (ms > 0)
        {
            const uint32_t step = ms < stepMs ? static_cast<uint32_t>(ms) : stepMs;
            ms -= step;
            loop(step);
        }
    }

    bool connect(uint32_t id, const char* host, const char* origin)
    {
        if (!mClients.connect(id, host, origin, us(), millis())) return false;
        mPush.changed();
        return true;
    }
    void gone(uint32_t id)
    {
        mClients.disconnect(id);
        mApi.gone(id);
    }
    static WebGuard::Us us() { return {{0, 0, 0}, "sporacus", true}; }
    bool hostAllowed(const char* host) const { return WebGuard::hostAllowed(host, us()); }

    void message(uint32_t id, const std::string& text)
    {
        const char* refused = mClients.accept(id, text.size(), mRealMs);
        if (refused == nullptr && mQueue.size() >= 4) refused = "busy, try again";
        if (refused != nullptr)
        {
            char answer[kRefusalSize];
            refusal(text.data(), text.size(), refused, answer);
            std::printf("send %u %s\n", id, answer);
        }
        else
            mQueue.push_back({id, text});
        serve();
    }

    bool restartAsked() const { return mRestart; }

    // What the board's loop does for the web after each pass.
    void serve()
    {
        const WebApi::Now now = apiNow();
        uint32_t client = 0;
        for (uint32_t i = 0; i < 10000; ++i)
        {
            if (mApi.busy())
            {
                if (mApi.work(now, client)) reply(client);
                continue;
            }
            if (mQueue.empty()) break;
            client = mQueue.front().first;
            std::string text = mQueue.front().second;
            mQueue.pop_front();
            WebApi::Now at = now;
            // The code runs out on Telegram's clock.
            if (mWorld.realTelegram && text.find("telegram_code") != std::string::npos)
                at.nowMs = steadyMs();
            const WebApi::Action action = mApi.handle(client, &text[0], at);
            if (!mApi.busy()) reply(client);
            if (action == WebApi::Action::Restart)
            {
                mRestart = true;  // main() does it
                return;
            }
            mPush.changed();
            loop(10);  // the command takes effect
        }
        if (mClients.count() > 0 && mPush.due(mRealMs)) state();
    }

    void advance(uint32_t realMs)
    {
        mRealMs += realMs;
        run(static_cast<uint64_t>(realMs) * mWorld.speed, mWorld.speed > 1 ? 500 : 20);
        serve();
    }

    // One control of the page; anything not known changes nothing.
    void set(const std::string& what, const std::string& value)
    {
        const double number = std::strtod(value.c_str(), nullptr);
        SensorElement& e = mElement;
        const auto holdWhatItReads = [&]
        {
            const SensorReading& r = mControl.sensor.reading();
            if (e.held) return;
            e.hold = r.state == SensorState::Ok
                         ? AirState{r.humidityTenths / 10.0, r.temperatureTenths / 10.0}
                         : e.felt;
        };
        if (what == "sensor")
        {
            if (value != "auto") holdWhatItReads();
            e.held = value == "hand" || value == "stuck" || value == "high";
            e.dead = value == "dead";
            if (value == "high") e.hold.humidity = e.saturationRh;
            mWorld.sensor = value == "hand"    ? "hand"
                            : value == "stuck" ? "stuck"
                            : value == "high"  ? "high"
                            : value == "dead"  ? "dead"
                                               : "auto";
        }
        else if (what == "humidity" || what == "temperature")
        {
            holdWhatItReads();
            e.held = true;
            e.dead = false;
            mWorld.sensor = "hand";
            (what == "humidity" ? e.hold.humidity : e.hold.temperature) = number;
        }
        else if (what == "tank")
        {
            if (value == "full")
                mBox.refill();
            else
                mBox.tankLeftSeconds = 0;
        }
        else if (what == "room_humidity")
            mBox.room.humidity = number;
        else if (what == "room_temperature")
            mBox.room.temperature = number;
        else if (what == "speed")
            mWorld.speed = static_cast<uint32_t>(number);
        else if (what == "wifi")
            mWorld.wifiLost = value == "off";
        else
            return;
        // Only for the sensor's own controls: each read of a dead one counts towards giving up.
        if (what == "sensor" || what == "humidity" || what == "temperature") mSensor.readNow();
        loop(10);
        mPush.changed();
        serve();
    }

    void report() const
    {
        const SensorReading& r = mControl.sensor.reading();
        const char* state = r.state == SensorState::Ok       ? "ok"
                            : r.state == SensorState::Failed ? "failed"
                                                             : "waiting";
        const char* range = r.range == HumidityRange::Below   ? "below"
                            : r.range == HumidityRange::Above ? "above"
                                                              : "within";
        const AirState& held = mElement.held ? mElement.hold : mElement.felt;
        std::printf(
            "state {\"mode\":\"%s\",\"held_humidity\":%.1f,\"held_temperature\":%.1f,"
            "\"air_humidity\":%.1f,\"air_temperature\":%.1f,\"sensor\":\"%s\",\"range\":\"%s\","
            "\"sensor_humidity\":%.1f,\"sensor_temperature\":%.1f,\"mister\":%s,\"fans\":%s,"
            "\"tank_s\":%.0f,\"tank_full_s\":%.0f,\"room_humidity\":%.1f,"
            "\"room_temperature\":%.1f,\"speed\":%u,\"wifi\":%s,\"uptime_s\":%u,"
            "\"telegram_real\":%s}\n",
            mWorld.sensor, held.humidity, held.temperature, mBox.air.humidity, mBox.air.temperature,
            state, range, r.humidityTenths / 10.0, r.temperatureTenths / 10.0,
            mControl.outputs().mister ? "true" : "false",
            mControl.outputs().fans ? "true" : "false", mBox.tankLeftSeconds,
            mBox.constants.tankSeconds, mBox.room.humidity, mBox.room.temperature,
            static_cast<unsigned>(mWorld.speed), mWorld.wifiLost ? "false" : "true",
            static_cast<unsigned>(uptimeS()), mWorld.realTelegram ? "true" : "false");
    }

    // What came of a job; one from before a restart is dropped.
    void telegramReply(uint32_t job, const std::string& opened, const std::string& reply)
    {
        if (job != mJobId) return;
        mJobId = 0;
        Replay transport(opened, reply);
        static char request[TelegramWire::kRequestSize];
        static char body[TelegramWire::kBodySize];
        mTelegram.done(TelegramWire::exchange(transport, mJob, request, body), steadyMs(),
                       mControl.alerts);
        mPush.changed();
        loop(10);
        serve();
    }

    void csv(const char* what, uint32_t report)
    {
        CsvDownload download;
        if (!download.open(*this, what, report))
        {
            std::puts("no");
            return;
        }
        char chunk[512];
        for (;;)
        {
            const int32_t n = download.read(chunk, sizeof(chunk));
            if (n == 0) break;
            if (n < 0) continue;
            std::printf("csv ");
            for (int32_t i = 0; i < n; ++i) std::printf("%02x", static_cast<uint8_t>(chunk[i]));
            std::puts("");
        }
    }

   private:
    void wire()
    {
        mWiring.load();
        WiringSetup::apply(mWiring, mControl);
        mSensor.connected = mControl.wired;
    }

    uint32_t millis() const { return static_cast<uint32_t>(mMs); }
    uint32_t uptimeS() const { return static_cast<uint32_t>(mMs / 1000); }
    GrowLifecycle::Now growNow() const { return {uptimeS(), mNet.unixNow(), mHistory.boot()}; }
    WebApi::Now apiNow()
    {
        mSeed = mSeed * 1103515245 + 12345;
        return {millis(), mSeed >> 8, growNow()};
    }

    void reply(uint32_t client)
    {
        if (mApi.reply()[0] != '\0') std::printf("send %u %s\n", client, mApi.reply());
    }
    void state()
    {
        static char text[WebState::kSize];
        Telegram* const onBoxClock = mWorld.realTelegram ? nullptr : &mTelegram;
        mState.build({mControl, mNet, onBoxClock, mGrowsDo, "sim"}, millis(), growNow(), text,
                     sizeof(text));
        std::string out = text;
        if (mWorld.realTelegram)  // in place of the closing "null}"
        {
            char part[256];
            Explain::Text telegram(part);
            TelegramConsole::telegram(nullptr, 0, steadyMs(), 0, mTelegram, telegram);
            out.replace(out.rfind("null}"), 5, std::string("{\"ok\":true") + part + "}}");
        }
        std::printf("send * %s\n", out.c_str());
    }

    void loop(uint32_t stepMs)
    {
        const double seconds = stepMs / 1000.0;
        mMs += stepMs;
        mWorld.unixMs += stepMs;
        mBox.step(seconds, mControl.outputs().fans, mControl.outputs().mister);
        mElement.step(seconds, mBox.air);
        radio();
        mControl.update(millis());
        mKeeper.update(mControl, uptimeS(), mNet.unixNow(), mHistory.boot(), &mPast);
        mGrowsDo.update(uptimeS());
        mKeeper.persistence.save(
            mControl);  // writes only what changed, as the board at a quiet moment
        mTelegram.save(mStore);
        mRecorder.update(mMs, mControl.sensor.reading(), mControl.sensor.injected(),
                         mControl.outputs().fans, mControl.outputs().mister,
                         [&](Tier tier, uint32_t startS, const Sample& sample)
                         { mHistory.append(tier, startS, sample); });
        mEvents.update(mMs, mControl, [&](const Event& event) { mHistory.append(event); });
        mGrows.window(mWorker.window());
        if (mWorld.realTelegram)
            realTelegram();
        else
            telegram();
    }

    // As TelegramTask::update and TelegramCommands::next, but on the real clock.
    void realTelegram()
    {
        const ClimateSettings limits =
            Climate::sanitized(mControl.settings, mControl.sensorTopTenths);
        const AlertText::Facts facts{mControl.alerts, limits, mNet.localSeconds()};
        const uint32_t unixS = mNet.unixNow() != 0 ? static_cast<uint32_t>(std::time(nullptr)) : 0;
        TelegramWire::Job job;
        if (!mTelegram.next(
                steadyMs(), mNet.status().connected, unixS, facts, job,
                [&](Telegram::Command& command, uint32_t part, Explain::Text& out) {
                    return TelegramCommands::answer(command, mControl, mNet.localSeconds(), part,
                                                    out);
                },
                [&](Explain::Text& out)
                { TelegramCommands::live(mControl, mNet.localSeconds(), out); }))
            return;
        mJob = job;
        mJobId = ++mWorld.jobs;
        char request[TelegramWire::kRequestSize];
        const uint32_t length = TelegramWire::request(job, request, sizeof(request));
        std::printf("tg %u %u ", mJobId, job.waitS + TelegramWire::kReplySeconds);
        for (uint32_t i = 0; i < length; ++i) std::printf("%02x", static_cast<uint8_t>(request[i]));
        std::puts("");
    }

    // The network core, with a radio that joins any password but "wrong-password".
    void radio()
    {
        mNet.simulateLoss(mWorld.wifiLost ? NetCore::kMaxLossS : 0);
        if (mWorld.wifiLost) mJoining = -1;
        const NetCore::Orders orders = mNet.tick(millis(), uptimeS());
        if (orders.leave) mNet.radio.linked = false;
        if (orders.join >= 0)
        {
            mJoining = orders.join;
            mJoinMs = mMs;
        }
        if (mJoining >= 0 && mMs - mJoinMs >= 3000)
        {
            const WifiNetwork& network = mNet.networks.list[mJoining];
            mJoining = -1;
            if (std::strcmp(network.password, "wrong-password") == 0)
                mNet.radio.reason = 15;
            else
            {
                mNet.radio.linked = true;
                mNet.radio.ip = 0x3201A8C0;  // 192.168.1.50
                mNet.radio.rssi = -58;
                std::snprintf(mNet.radio.ssid, sizeof(mNet.radio.ssid), "%s", network.ssid);
            }
        }
        if (orders.accessPoint) mNet.radio.apIp = 0x0104A8C0;
        if (orders.scan)
        {
            const NetCore::Found found[] = {
                {"Home WiFi", -55, false}, {"Neighbour", -78, false}, {"Cafe \"free\"", -81, true}};
            mNet.scanDone(found, 3);
        }
        if (mNet.radio.linked) mNet.ntpTime(static_cast<uint32_t>(mWorld.unixMs / 1000));
        if (mNet.clockDirty)
        {
            mNet.clockDirty = false;
            mHistory.clockKnown(mNet.unixNow(), uptimeS());
            mGrows.clockKnown(mHistory.boot(), mHistory.offset());
        }
    }

    // Telegram as far as the app can see it: a bot, and /connect from a chat five seconds after a
    // code was asked for.
    void telegram()
    {
        TelegramWire::Job job;
        if (!TelegramCommands::next(mTelegram, mControl, mNet, millis(), job)) return;
        TelegramWire::Result result;
        result.net = TelegramWire::Result::Net::Replied;
        result.epoch = job.epoch;
        result.status = 200;
        result.ok = true;
        if (job.kind == TelegramWire::Job::Kind::GetMe) std::strcpy(result.bot, "sporacus_sim_bot");
        const char* code = mTelegram.code(millis());
        if (job.kind == TelegramWire::Job::Kind::Poll && code != nullptr &&
            Telegram::kCodeMs - mTelegram.codeLeftMs(millis()) >= 5000)
        {
            result.hasUpdate = true;
            result.update.id = ++mUpdate;
            result.update.chat = -1001;
            result.update.date = mNet.unixNow();
            std::snprintf(result.update.text, sizeof(result.update.text), "/connect %s", code);
        }
        mTelegram.done(result, millis(), mControl.alerts);
    }

    void add(DiaryType type, const char* text, uint32_t grams)
    {
        DiaryOp op;
        op.type = type;
        std::snprintf(op.text, sizeof(op.text), "%s", text);
        op.grams = grams;
        op.boot = mHistory.boot();
        op.uptimeS = uptimeS();
        mGrows.edit(op);
        run(3000, 1000);
    }

    void pastGrows()
    {
        for (const char* name : {"Henry's Revenge", "The Fungus Among Us"})
        {
            mGrowsDo.start(name);
            run(24 * kHourMs, 1000);
            add(DiaryType::Note, "First pins", 0);
            add(DiaryType::Picking, "First flush", 520);
            mControl.change(kSettings[0], 880);
            run(24 * kHourMs, 1000);
            add(DiaryType::Picking, "Second flush", 260);
            mControl.change(kSettings[0], 900);
            run(24 * kHourMs, 1000);
            mGrowsDo.finish("Good block.", false, growNow());
            run(30000, 500);
        }
    }

    World& mWorld;
    FakeFlash& mFlash = mWorld.flash;
    MemStore& mStore = mWorld.store;
    BoxModel& mBox = mWorld.box;
    SensorElement& mElement = mWorld.element;
    History mHistory{mFlash};
    HistoryWorker mWorker{mHistory};
    GrowStore mGrows{mFlash, mHistory, mWorker};
    PastTime mPast;
    SimDht11 mSensor{mElement};
    Control mControl{mSensor, Dht11Decoder::kTrustedRange};
    Keeper mKeeper{mStore};
    GrowLifecycle mGrowsDo{mControl, mKeeper.persistence, *this};
    WiringStore mWiring{mStore};
    NetCore mNet;
    Telegram mTelegram;
    TelegramWire::Job mJob;  // the one that is out
    uint32_t mJobId = 0;     // 0: none
    HistoryRecorder mRecorder;
    EventRecorder mEvents;
    WebClients mClients;
    StatePush mPush;
    WebState mState;
    WebApi mApi{{mControl, mNet, &mTelegram, mGrowsDo, *this, mWiring}};
    std::deque<std::pair<uint32_t, std::string>> mQueue;
    uint64_t mMs = 0;
    uint64_t mJoinMs = 0;
    int32_t mJoining = -1;
    uint32_t mRealMs = 0;
    uint32_t mSeed = 7;
    int64_t mUpdate = 0;
    bool mRestart = false;
};

// With the power off for that long the box goes on, with nothing running it; 0: a restart.
void restart(World& world, std::unique_ptr<Sim>& sim, uint32_t offSeconds)
{
    sim->cut();
    sim.reset();
    const bool powerLost = offSeconds > 0;
    for (; offSeconds > 0; --offSeconds)
    {
        world.box.step(1, false, false);
        world.element.step(1, world.box.air);
        world.unixMs += 1000;
    }
    std::puts("restart");  // first: the new board's jobs come after it
    sim = std::make_unique<Sim>(world, powerLost);
}

std::string unhex(const std::string& hex)
{
    std::string out;
    for (size_t i = 0; i + 1 < hex.size(); i += 2)
        out += static_cast<char>(std::strtoul(hex.substr(i, 2).c_str(), nullptr, 16));
    return out;
}
}  // namespace

// web-sim <scenario> <unix now> [speed] [telegram] [new]
int main(int argc, char** argv)
{
    const Scenario* scenario = nullptr;
    for (const Scenario& s : kScenarios)
        if (argc > 2 && std::strcmp(argv[1], s.name) == 0) scenario = &s;
    if (scenario == nullptr)
    {
        for (const Scenario& s : kScenarios) std::puts(s.name);
        return 1;
    }
    const uint32_t speed = argc > 3 ? static_cast<uint32_t>(std::strtoul(argv[3], nullptr, 10)) : 1;
    const auto world = std::make_unique<World>();
    world->speed = speed;
    for (int i = 4; i < argc; ++i)
    {
        if (std::strcmp(argv[i], "telegram") == 0) world->realTelegram = true;
        if (std::strcmp(argv[i], "new") == 0) world->newBox = true;
    }
    auto sim = std::make_unique<Sim>(*world, *scenario,
                                     static_cast<uint32_t>(std::strtoul(argv[2], nullptr, 10)));
    std::puts("ready");
    std::fflush(stdout);
    std::string line;
    while (std::getline(std::cin, line))
    {
        std::istringstream in(line);
        std::string verb, a, b, c;
        in >> verb >> a >> b >> c;
        const uint32_t id = static_cast<uint32_t>(std::strtoul(a.c_str(), nullptr, 10));
        if (verb == "tick")
            sim->advance(id);
        else if (verb == "conn")
            std::puts(sim->connect(id, b.c_str(), c == "-" ? "" : c.c_str()) ? "ok" : "no");
        else if (verb == "msg")
            sim->message(id, unhex(b));
        else if (verb == "tgr")
            sim->telegramReply(id, b, unhex(c));
        else if (verb == "gone")
            sim->gone(id);
        else if (verb == "host")
            std::puts(sim->hostAllowed(a.c_str()) ? "ok" : "no");
        else if (verb == "origin")
            std::puts(WebGuard::originAllowed(b == "-" ? "" : b.c_str(), a.c_str(), Sim::us())
                          ? "ok"
                          : "no");
        else if (verb == "sim")
        {
            if (a == "power_cut")
                restart(*world, sim, static_cast<uint32_t>(std::strtoul(b.c_str(), nullptr, 10)));
            else if (a == "wiring")
            {
                // Both saved copies spoiled, then a restart, which is when the box reads them.
                for (const char* key : {"wira", "wirb"}) world->store.blobs[key].assign(8, 0xA5);
                restart(*world, sim, 0);
            }
            else if (a != "state")
                sim->set(a, b);
            sim->report();
        }
        else if (verb == "cached")
            std::puts(HttpConditional::ifNoneMatch(unhex(a).c_str(), b.c_str()) ? "ok" : "no");
        else if (verb == "csv")
            sim->csv(a.c_str(), static_cast<uint32_t>(std::strtoul(b.c_str(), nullptr, 10)));
        if (sim->restartAsked()) restart(*world, sim, 0);
        std::puts(".");
        std::fflush(stdout);
    }
}
