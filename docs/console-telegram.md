# Console: Telegram

Alerts go to one Telegram chat, which can be a group. The box only asks Telegram, so the router needs no change.

## Setting it up

1. In Telegram, open **@BotFather**, send `/newbot` and pick a name. It answers with a token like `123456789:AA...`.
2. Join the box to WiFi (`wifi add <ssid> <password>`, [`console-wifi.md`](console-wifi.md)).
3. `telegram token <the token>`. It is kept and never shown again. The serial monitor echoes what you type, so keep
   its window and logs to yourself.
4. Add the bot to the group (or open a chat with it).
5. `telegram code` shows a six-digit code. Within 10 minutes, send `/connect <code>` there (in a group,
   `/connect@yourbot <code>` also works). The bot answers that it is connected.
6. `telegram test` sends a test message.

## Commands

| Command | Does |
|---|---|
| `telegram` | the state, the bot's name, the code if one is on, the last HTTP status |
| `telegram token <token>` | saves a token; a different bot forgets the chat |
| `telegram code` | a new code (5 wrong tries end it); the chat that sends it replaces the one there was |
| `telegram test` | sends a test message |
| `telegram off` | forgets token and chat |

| State | Meaning |
|---|---|
| `off` | no token |
| `no-chat`, `connected` | token fine; without or with a chat |
| `waiting-wifi`, `waiting-clock` | a certificate cannot be judged without the time, so nothing is sent until it is known |
| `certificate-date` | the server's certificate is not valid at the box's time: check the clock |
| `token-rejected` | Telegram does not know the token; nothing is tried until a new one |
| `chat-refused` | the bot was removed or may not write; tried again every 10 min |
| `rate-limited` | waiting as long as Telegram asked |
| `unreachable` | no usable reply; retried after 5 s, doubling to 5 min. `last_status` 409: the bot has a webhook, or something else polls it |

## Behaviour

- A message counts as sent only when Telegram confirms it, so one whose reply is lost is sent twice rather than never.
- Without a chat or WiFi messages don't pile up: each fault is said later in at most one message, also one that
  has ended meanwhile. A newly connected chat hears of everything that is still on.
- `alerts test` sends real messages, marked TEST, to a connected chat; so does the board test harness.
- Telegram is polled only while a code is on. Messages from anyone else are ignored without an answer.
- A group that becomes a supergroup is followed to its new id.
- `telegram off` overwrites the saved token; NVS may keep the old bytes until it reuses the page. The flash is not
  encrypted: whoever has the board can read the token. Revoke it in @BotFather if the board is lost.
- TLS is checked against the Arduino core's root certificates and the host name. The prebuilt mbedTLS does not check
  dates, so the firmware checks those of the server's own certificate (not of the ones that signed it).
