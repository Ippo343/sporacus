# Web API

The contract between the firmware and the web app. The board and the development server
([`tools/simulator`](../tools/simulator/README.md)) run the same code.

## Connecting

- `ws://<box>/ws`: one JSON object per text message, both ways. All commands and all data but CSV.
- `GET /csv/fine|medium|coarse|events` and `GET /csv/report?n=<n>`: downloads. 404 if there is no such report. A file that could
  not be read to its end has a last line saying it is incomplete.
- **Who may:** the `Host` must be the box's own (its IP address, `<name>.local`, or the access
  point's address), and an `Origin`, if sent, must be `http://<that host>`. No CORS headers.
- **Limits:** 4 sockets; a message of over 1023 bytes is not taken (an error, or the socket closes); 40 messages at once,
  then 20 a second. Send the next request when the last is answered.

The app is one gzipped page at `/` (and `/index.html`), its style and scripts inlined from `web/` by
`build-scripts/web_bundle.py`. It is sent with `Cache-Control: no-cache` and an `ETag` of its content:
`If-None-Match` naming it gets an empty 304, so a repeat load is one request.

On the board also: 503 to a new socket or download while memory is low, or a second download at a
time; only whole text messages are taken. Over the access point, a `GET` for any other host is
redirected to the box's page (the captive portal), and the access point stays 30 s after the box
has joined a network, so that the phone learns the new address from the state. No HTTP request
changes anything.

Over the access point every request and message counts as the page being in use, which holds
the retries of the home network back (for 5 minutes): the app must not poll on a timer.

## Messages

Request: `{"id":7,"cmd":"set","name":"target","value":88.5}`. Flat: strings, numbers, booleans, null.
Reply: `{"type":"reply","id":7,"ok":true,...}` or `{"type":"reply","id":7,"ok":false,"error":"why"}`
(no `id` if it could not be read). Times are unix seconds, 0 = unknown.

A field of the wrong kind or out of range is refused. A command is `ok` once taken. The diary and reports are written a moment later.
On God mode's [fast clock](console.md#fast-clock) every command but `restart` is refused.

## State

Sent once a second and soon after any command, unasked. `{"type":"state", ...}`:

| Field | Content |
|---|---|
| `version`, `uptime_s`, `time`, `utc_offset_s` | firmware, running time, clock |
| `wiring` | `set`, `unset` or `damaged`. Unless set, no pin is driven, the sensor stays `waiting`, and override, `refilled` and `grow_start` are refused |
| `sensor` | `state` waiting/ok/failed, `humidity`, `temperature_c`, `range` below/within/above (or null), `trusted_min`, `trusted_max`, `fake` |
| `fans`, `mister` | `on` (the relay), `guard`, `reason`, `override`: null or `{on, left_s}` |
| `status` | `say`, `why`, `next`, `fans`, `mister` (texts), `band`, `check_in_s`, `fresh_in_s`, `pulse_left_s`, `tank_empty` |
| `banners[]` | `fault` (sensor, tank, cold, hot, dry, crashes, storage), `title`, `text`, `fake`, and `clearing` (true, else absent) once the condition is over and only the clearing time runs. `text` is left out if the state would not fit |
| `grow` | `on`, `finishing` (+`stage`, `step`), `error`; if on: `name`, `day`, `day_exact`, `start`, `flush`, `grams` |
| `reports`, `settings_rev` | number of reports; goes up when a setting changes (ask for `settings` again) |
| `net` | `state` connected/connecting/offline, `ap`, `network`, `ip`, `rssi`, `clock` unknown/phone/ntp, `saved`, `name`, `host`, `zone` |
| `telegram` | null without Telegram, else `ok` (always true), `state`, `token` (whether one is saved), `bot`, `chat`, `code`+`code_s` while connecting, `commands`, `live` (a status message is being updated), `test_pending`, `last_status` |

## Reads

Lists that do not fit one reply have `next` (or `before`): send the request again with it.

| `cmd` | Fields | Reply |
|---|---|---|
| `settings` | `from?` | `settings[]`: `name`, `group`, `unit`, `value`, `default`, `min`, `max`, `step`, `meaning`; `next` |
| `rules` | `section?` (0) | `sections`, `title`, `items[]`: `kind` text/bullet/band, `text`; a band also `name`, `does`, `now` |
| `wiring` | | `state`; `sensor`, `sensor_pin`, `fans_pin`, `mister_pin`, `relay_on` high/low (null unless set); `suggested` (the first four); `sensors[]`, `allowed_pins[]` |
| `wifi` | | `state`, `ap`, `network`, `ip`, `rssi`, `next_try_s`, `held`, `saved[]` (`ssid`, `open`, `failed`), `scanning`, `found` (null or `ssid`, `rssi`, `open`) |
| `history` | see below | |
| `events` | `filter?` all/faults/yours, `before?` | `events[]` newest first, `before` |
| `diary` | `after?` | `entries[]`: `entry`, `type` note/picking/final, `date`, `text`, pickings `flush`, `grams`; `next`. The first page also `flushes` [n, g, days], `total_g`, `suggested_flush` |
| `reports` | | `max`, `reports[]`: `n`, `name`, `start`, `end`, `days`, `grams`, `flushes` |
| `report` | `n`, `part?`, `from?` | below |

### History

`{"cmd":"history", "span":86400}`: optional `span` s (86400; 0 = all), `from`, `to`, `points` (300,
at most 600), `tier` (auto, fine, medium, coarse), `next`. `auto` is the finest tier that covers the
range: with a clock, the finest that still holds `from`. Reply: `tier`, `bucket` s, `from`, `to`,
`points[]`, `next`. For the next page send the same request again with `tier`, `from`, `to` and
`next` from the reply.

A point: `[time, uptime_s, t_min, t, t_max, rh_min, rh, rh_max, fans_s, mist_s, flags]`.
Temperature and humidity are in **tenths**, null without a reading. Flags: 1 no reading, 2 below the
sensor's range, 4 above, 8 a gap before. `time` 0 = undated (power came back without a clock);
without a clock `span` counts this boot's uptime. A page may be empty and still have a `next`.

### Events

`t`, `boot`, `up` (uptime s), `kind`, `fake` if from injected readings, and:

| `kind` | Fields |
|---|---|
| `pulse`, `fan-run` | `reason` ("console" = asked for by hand on USB), `seconds` |
| `override`, `override-end` | `output`; `override` also `on`, `seconds` |
| `fault`, `fault-end` | `fault` |
| `setting` | `name`, `before`, `after`, `by` console/telegram/web, `who?` |
| `harvest` | `flush`, `grams` |
| `outage` | `seconds` |
| `boot` | `reason` (the chip's code) |
| `clock`, `refilled`, `grow-start`, `grow-finish`, `note` | |

A note's text is in `diary`.

### A report

`part` (default `summary`): `name`, `start`, `start_approx`, `end`, `days`, `grams`, `flushes`,
`target`, `final_note`, and `total` and `undated`, each a day as below. Other parts have `items[]`,
`next`:

| `part` | An item |
|---|---|
| `flushes` | `[flush, grams, days_since_previous]` |
| `pickings` | `[date, grams, flush]` |
| `notes` | `[date, text]` |
| `days` (+`days_per_item`) | `[day, t_min, t, t_max, rh_min, rh, rh_max, mist_s, fan_s, at_target_pct, hours]`, tenths |
| `settings` | `[name, value]` |
| `changes` | `[date, name, before, after, by]` |
| `faults` | `[date, fault, seconds, ongoing]` |

`total` and `undated` are the same without `day`.

## Commands

Those marked ! need `"confirm":true`.

| `cmd` | Fields |
|---|---|
| `set` | `name`, `value` (as in `settings`) |
| `factory_reset` | `"confirm":"RESET"`. Settings only |
| `override` | `output` fans/mister, `mode` on/off/auto, `seconds` |
| `refilled` | |
| `grow_start` | `name` (1 to 32 bytes) |
| `grow_finish` ! | `note?`, `replace?` (needed when 10 reports are kept). Progress is in the state |
| `grow_abandon` ! | |
| `note_add`, `note_set` | `text`, `date?`; `_set` also `entry` |
| `picking_add`, `picking_set` | `grams`, `flush?`, `date?`, `text?`; `_set` also `entry` |
| `diary_delete` ! | `entry` |
| `report_delete` ! | `n` |
| `wifi_scan` | results in `wifi` |
| `wifi_add` | `ssid`, `password?` |
| `wifi_remove` ! | `ssid` |
| `name` | `name` |
| `timezone` | `zone` (IANA, e.g. the browser's) |
| `time` | `unix`: send it on connecting, it sets the clock without internet |
| `telegram_token` | `token` |
| `telegram_code`, `telegram_test` | |
| `telegram_commands` | `on` |
| `telegram_off` ! | |
| `alert_test` | `fault`, `seconds?` (60), or `off:true` |
| `wiring_set` ! | `sensor`, `sensor_pin`, `fans_pin`, `mister_pin`, `relay_on` high/low. Saves, then restarts. [Guards](console.md#wiring) |
| `restart` ! | |

Passwords and the token go in and never come out.
