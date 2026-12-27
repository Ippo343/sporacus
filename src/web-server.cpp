#include "web-server.h"

#include <Arduino.h>
#include <AsyncTCP.h>
#include <ESPAsyncWebServer.h>
#include <WiFi.h>
#include <esp_random.h>
#include <freertos/semphr.h>

#include <atomic>
#include <cinttypes>
#include <memory>
#include <new>
#include <optional>
#include <vector>

#include "history-task.h"
#include "http-conditional.h"
#include "net.h"
#include "serial-console.h"
#include "telegram-task.h"
#include "ui-app.h"
#include "version.h"
#include "web-csv.h"
#include "web-hub.h"
#include "web-inbox.h"
#include "web-state.h"

namespace
{
// Below this nothing new is taken on: a TLS connection to Telegram needs about 50 KB.
constexpr uint32_t kMinHeap = 70000;
constexpr uint32_t kMinPushHeap = 40000;
constexpr uint32_t kGiveUpMs = 10000;  // on a reply that cannot be queued, or a busy history

AsyncWebServer server(80);
AsyncWebSocket socket("/ws");

// `lock` guards the next four, which both tasks use. Never held while calling into the server.
SemaphoreHandle_t lock = nullptr;
WebClients clients;
WebInbox inbox;
WebGuard::Us us{};
char label[DeviceName::kSize] = {};
uint32_t apIp = 0;

std::atomic<bool> quiet{false};
std::atomic<bool> portalUsed{false};
std::atomic<bool> downloading{false};

// The loop's own.
std::optional<WebApi> api;
std::optional<WebState> state;
StatePush push;
Control* control = nullptr;
GrowLifecycle* grows = nullptr;

struct Locked
{
    Locked() { xSemaphoreTake(lock, portMAX_DELAY); }
    ~Locked() { xSemaphoreGive(lock); }
};

WebGuard::Us snapshot(char* name)
{
    const Locked locked;
    std::memcpy(name, label, sizeof(label));
    WebGuard::Us copy = us;
    copy.label = name;
    return copy;
}

// Whether it reached us on the access point's address.
bool overAp(AsyncClient* connection)
{
    const Locked locked;
    return apIp != 0 && static_cast<uint32_t>(connection->localIP()) == apIp;
}

const char* origin(AsyncWebServerRequest* request)
{
    const AsyncWebHeader* header = request->getHeader("Origin");
    return header == nullptr ? nullptr : header->value().c_str();
}

bool mayOpenSocket(AsyncWebServerRequest* request)
{
    char name[sizeof(label)];
    if (!WebGuard::originAllowed(origin(request), request->host().c_str(), snapshot(name)))
        return false;
    const Locked locked;
    return clients.count() < WebClients::kMax && ESP.getFreeHeap() >= kMinHeap;
}

void refuse(AsyncWebSocketClient* client, const char* message, uint32_t length, const char* why)
{
    char answer[kRefusalSize];
    refusal(message, length, why, answer);
    client->text(answer);
}

// Never closes a socket with data on it: a close from inside this callback frees the client the
// library is still parsing for, and one from the loop can do so under its feet. Only a connection
// that has just been made is closed, on this task, before anything arrives.
void onData(AsyncWebSocketClient* client, const AwsFrameInfo& info, const uint8_t* data,
            uint32_t length)
{
    // Whole text frames of a bounded size only: the app sends nothing else.
    const bool first = info.num == 0 && info.index == 0 && info.opcode != WS_CONTINUATION;
    const bool text = info.final && info.num == 0 && info.opcode == WS_TEXT;
    const uint32_t total =
        info.len < WebApi::kMessageSize ? static_cast<uint32_t>(info.len) : WebApi::kMessageSize;
    const char* refused = nullptr;
    {
        const Locked locked;
        if (first) refused = clients.accept(client->id(), total, millis());
        if (first && refused == nullptr && !text) refused = "not a text message";
        if (refused == nullptr && text && total < WebApi::kMessageSize &&
            inbox.add(client->id(), static_cast<uint32_t>(info.index), total, data, length) ==
                WebInbox::Result::Busy)
            refused = "busy, try again";
        if (clients.overAp(client->id())) portalUsed = true;
    }
    if (refused != nullptr && first)
        refuse(client, reinterpret_cast<const char*>(data), length == total ? length : 0, refused);
}

void onSocket(AsyncWebSocket*, AsyncWebSocketClient* client, AwsEventType type, void* arg,
              uint8_t* data, size_t length)
{
    if (type == WS_EVT_CONNECT)
    {
        AsyncWebServerRequest* request = static_cast<AsyncWebServerRequest*>(arg);
        // The request has given its connection to the socket's client by now.
        const bool ap = overAp(client->client());
        char name[sizeof(label)];
        const WebGuard::Us snap = snapshot(name);
        bool taken;
        {
            const Locked locked;
            taken = clients.connect(client->id(), request->host().c_str(), origin(request), snap,
                                    millis(), ap);
        }
        client->setCloseClientOnQueueFull(false);  // a slow phone misses states, no more
        if (taken && ap) portalUsed = true;
        // One too many got past the filter: it is to try again. The last use of `client`.
        if (!taken) client->close(1013);
    }
    else if (type == WS_EVT_DISCONNECT)
    {
        const Locked locked;
        clients.disconnect(client->id());
        inbox.drop(client->id());
    }
    else if (type == WS_EVT_DATA)
        onData(client, *static_cast<const AwsFrameInfo*>(arg), data, static_cast<uint32_t>(length));
}

// Asked for again every time, answered 304 while the firmware's app is the same.
void sendPage(AsyncWebServerRequest* request)
{
    const AsyncWebHeader* had = request->getHeader("If-None-Match");
    const bool same = had != nullptr && HttpConditional::ifNoneMatch(had->value().c_str(), kWebTag);
    AsyncWebServerResponse* response =
        same ? request->beginResponse(304)
             : request->beginResponse(200, "text/html; charset=utf-8", kWebPage, sizeof(kWebPage));
    // A 304 carries the length of the 200 it stands for; the library's own default is 0.
    if (same)
        response->setContentLength(sizeof(kWebPage));
    else
        response->addHeader("Content-Encoding", "gzip");
    response->addHeader("Cache-Control", "no-cache");
    response->addHeader("ETag", kWebTag);
    response->addHeader("Vary", "Accept-Encoding");
    request->send(response);
}

void sendCsv(AsyncWebServerRequest* request, const char* what)
{
    if (ESP.getFreeHeap() < kMinHeap || downloading.exchange(true))
    {
        request->send(503, "text/plain", "busy, try again");
        return;
    }
    // Freed, and the next one let in, when the response goes.
    std::shared_ptr<CsvDownload> download(new (std::nothrow) CsvDownload,
                                          [](CsvDownload* done)
                                          {
                                              delete done;
                                              downloading = false;
                                          });
    const AsyncWebParameter* n = request->getParam("n");
    const uint32_t report = n == nullptr ? 0 : std::strtoul(n->value().c_str(), nullptr, 10);
    if (!download || !download->open(HistoryTask::port(), what, report))
    {
        request->send(404, "text/plain", "no such download");
        return;
    }
    AsyncWebServerResponse* response = request->beginChunkedResponse(
        "text/csv; charset=utf-8",
        [download, busyMs = uint32_t{0}](uint8_t* buffer, size_t size, size_t) mutable -> size_t
        {
            // A flash read during a sensor capture would spoil it.
            if (!quiet) return RESPONSE_TRY_AGAIN;
            char* const out = reinterpret_cast<char*>(buffer);
            int32_t read = download->read(out, static_cast<uint32_t>(size));
            if (read != CsvDownload::kBusy)
                busyMs = 0;
            else if (busyMs == 0)
                busyMs = millis() | 1U;
            else if (millis() - busyMs >= kGiveUpMs)  // there may be no history at all
                return download->abandon(out, static_cast<uint32_t>(size));
            return read == CsvDownload::kBusy ? RESPONSE_TRY_AGAIN : static_cast<size_t>(read);
        });
    char disposition[64];
    snprintf(disposition, sizeof(disposition), "attachment; filename=\"sporacus-%s.csv\"", what);
    response->addHeader("Content-Disposition", disposition);
    request->send(response);
}

void onRequest(AsyncWebServerRequest* request)
{
    char name[sizeof(label)];
    const WebGuard::Us snap = snapshot(name);
    const bool ap = overAp(request->client());
    const bool get = request->method() == HTTP_GET;
    const WebGuard::Route to = WebGuard::route(request->host().c_str(), snap, ap, get);
    if (to == WebGuard::Route::Portal)
    {
        char url[32];
        const IPAddress address = request->client()->localIP();
        snprintf(url, sizeof(url), "http://%s/", address.toString().c_str());
        request->redirect(url);
        return;
    }
    if (to == WebGuard::Route::Refuse || !get)
    {
        request->send(403, "text/plain", "refused");
        return;
    }
    if (ap) portalUsed = true;  // only our own page: a phone's probes do not hold off the router
    const char* path = request->url().c_str();
    if (std::strcmp(path, "/ws") == 0)
    {
        if (WebGuard::originAllowed(origin(request), request->host().c_str(), snap))
            request->send(503, "text/plain", "busy, try again");
        else
            request->send(403, "text/plain", "refused");
    }
    else if (std::strncmp(path, "/csv/", 5) == 0)
        sendCsv(request, path + 5);
    else if (std::strcmp(path, "/") == 0 || std::strcmp(path, "/index.html") == 0)
        sendPage(request);
    else
        request->send(404, "text/plain", "not found");
}

// Everything but the socket. A handler of its own, and "trivial": the library then skips a
// request's body instead of collecting a form's fields on the heap.
class Pages : public AsyncWebHandler
{
   public:
    bool canHandle(AsyncWebServerRequest*) const override { return true; }
    void handleRequest(AsyncWebServerRequest* request) override { onRequest(request); }
} pages;

WebApi::Now apiNow(const WebServer::Pass& pass) { return {pass.nowMs, esp_random(), pass.grow}; }
}  // namespace

void WebServer::begin(Control& box, GrowLifecycle& lifecycle, WiringStore& wiring)
{
    control = &box;
    grows = &lifecycle;
    lock = xSemaphoreCreateMutex();
    api.emplace(WebApi::Env{box, Net::core(), TelegramTask::core(), lifecycle, HistoryTask::port(),
                            wiring});
    state.emplace();
    socket.setFilter(mayOpenSocket);
    socket.onEvent(onSocket);
    server.addHandler(&socket);
    server.addHandler(&pages);
    server.begin();
}

bool WebServer::update(const Pass& pass)
{
    quiet = pass.quiet;
    if (portalUsed.exchange(false)) Net::core().portalActivity();
    {
        const Locked locked;
        const bool ap = Net::core().status().accessPoint;
        apIp = ap ? static_cast<uint32_t>(WiFi.softAPIP()) : 0;
        us = {{static_cast<uint32_t>(WiFi.localIP()), apIp, 0}, nullptr, false};
        DeviceName::hostLabel(Net::core().name(), label);
    }

    bool restart = false;
    uint32_t to = 0;
    bool answered = false;
    static uint32_t owed = 0;  // a client whose reply found its queue full
    static uint32_t owedMs = 0;
    if (owed != 0)
    {
        if (!socket.hasClient(owed) || pass.nowMs - owedMs >= kGiveUpMs ||
            (socket.availableForWrite(owed) && socket.text(owed, api->reply())))
            owed = 0;
    }
    else if (api->busy())
    {
        if (!socket.hasClient(api->client()))
            api->gone(api->client());
        else if (pass.quiet)
            answered = api->work(apiNow(pass), to);
    }
    else if (pass.quiet && pass.mayChange)
    {
        char* message;
        {
            const Locked locked;
            message = inbox.next(to);
        }
        if (message != nullptr)
        {
            restart = api->handle(to, message, apiNow(pass)) == WebApi::Action::Restart;
            answered = !api->busy();
            push.changed();
            const Locked locked;
            inbox.done();
        }
    }
    if (answered && !socket.text(to, api->reply()))
    {
        owed = to;
        owedMs = pass.nowMs;
    }

    uint32_t ids[WebClients::kMax];
    uint32_t count;
    {
        const Locked locked;
        count = clients.count();
        for (uint32_t i = 0; i < WebClients::kMax; ++i) ids[i] = clients.id(i);
    }
    if (count > 0 && push.due(pass.nowMs) && ESP.getFreeHeap() >= kMinPushHeap)
    {
        static char out[WebState::kSize];
        state->build({*control, Net::core(), TelegramTask::core(), *grows, VERSION}, pass.nowMs,
                     pass.grow, out, sizeof(out));
        // One copy for all of them, not one each every second.
        const auto message = std::make_shared<std::vector<uint8_t>>(out, out + std::strlen(out));
        for (const uint32_t id : ids)
            if (id != 0 && id != owed && socket.availableForWrite(id)) socket.text(id, message);
    }
    return restart;
}

void WebServer::printStatus()
{
    uint32_t count;
    {
        const Locked locked;
        count = clients.count();
    }
    SerialConsole::print("web: port 80, %" PRIu32 " clients", count);
}
