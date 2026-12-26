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

## Commands in the chat

Everyone in the connected chat may use these, with the same rights; nobody else is answered. In a group, write
`/status@yourbot` if another bot there answers the same words. Commands work while the box has WiFi and the time.

| Send | You get |
|---|---|
| `/status` | humidity, temperature, what the box is doing and why, what comes next, problems, the grow and the last fresh air |
| `/live` | a short status in one message, which the box then edits at most once a minute; `/live off` stops it |
| `/settings` | every setting with its value and meaning, in a few messages |
| `/set target 88` | changes one setting and shows the old and the new value |
| `/help` or `/start` | this list |

- Values can be written as `90` or `90%`, `25.5` or `25,5`, `10 min`, `30s`, `2 h`, `on`/`off`. Anything that could
  mean two things is refused, with the allowed range. The limits are those of the console's `set`.
- The history notes each change as made from Telegram, with the sender's first name (up to 20 bytes, without quotes,
  separators or a leading `=+-@`). Anonymous admins are "an admin".
- Edited, forwarded and captioned messages, channel posts and other bots' messages do nothing.
- A command older than 2 minutes (the box was off or offline) is not carried out; the box says so once.
- Nothing else can be done from the chat: no misting or fans, refill, WiFi, token or starting and finishing a grow.

### The live status

- The first message makes no sound; edits never do. "Updated 14:06" is left out while the box knows no time zone.
- `/live` again posts a fresh one at the bottom and leaves the old one as it is.
- It carries on with the same message after a restart, and is edited once when WiFi returns.
- It stops by itself if the message can no longer be edited (deleted, the bot removed), if the group gets a new id,
  and with `telegram off`, another chat or bot, or `telegram commands off` (nobody could send `/live off`).
- Alerts and answers go first. An edit that gets no reply is not repeated; the next one has the newer text.

## Console commands

| Command | Does |
|---|---|
| `telegram` | the state, whether a live status is running, the bot's name, the code if one is on, the last HTTP status |
| `telegram token <token>` | saves a token; a different bot forgets the chat |
| `telegram code` | a new code (5 wrong tries end it); the chat that sends it replaces the one there was |
| `telegram test` | sends a test message |
| `telegram commands on\|off` | whether the chat may command (on unless switched off); kept |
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
- With a chat connected and commands on, the box keeps a connection open and waits on it for up to 10 s at a time, so
  a command is answered within a second or two and an alert waits at most 10 s behind that. This holds about 50 KB of
  memory and a request every 10 s. With commands off Telegram is polled only while a code is on, and the connection
  closes 30 s after the last message.
- A command is acknowledged to Telegram before it is carried out, so no restart or lost reply runs it twice. If the
  power fails in between, nothing happens and no answer comes: send it again.
- One command is handled at a time, at most 12 replies a minute; the rest wait at Telegram and are dropped there
  once too old. Alerts go before replies.
- A group that becomes a supergroup is followed to its new id.
- `telegram off` overwrites the saved token; NVS may keep the old bytes until it reuses the page. The flash is not
  encrypted: whoever has the board can read the token. Revoke it in @BotFather if the board is lost.
- TLS is checked against the Arduino core's root certificates and the host name. The prebuilt mbedTLS does not check
  dates, so the firmware checks those of the server's own certificate (not of the ones that signed it).
