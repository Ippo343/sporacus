# Console: history

See [`console.md`](console.md) for how commands and replies work.

| Command | Does |
|---|---|
| `history`, `history status` | boot number, clock offset (0: unknown), whether a clear or fill is under way, dropped records, flash errors, and per log `[oldest sector, newest sector, slots used in it]` |
| `history read <log> [from]` | one page of `fine`, `medium`, `coarse` or `events`, oldest first |
| `history fill <log> <1-10000>` | made-up records, for tests. They push out the oldest real ones |
| `history clear yes` | **forgets all readings and events** |

A page is `{"entries":[...],"next":"...","end":false}`. Pass `next` as `from` for the following page, until `end`;
it also works later, to read what was written since. A page may be empty and not yet the end.

Reads never wait: the console only tries the history's lock, and answers `history is busy or unavailable` while the
history task is writing flash (try again). A page reads about 320 slots, at most a sector more. `clear` and `fill` are queued to that
task and go on over several sensor reads: wait for `"working":false`.

Tier entries: `[boot, uptime_s, unix, gap, temperature, humidity, fans_s, mister_s]`, temperature and humidity in
tenths and `null` without a reading; `coarse` adds `temperature_min, temperature_max, humidity_min, humidity_max`.

Event entries: `[boot, uptime_s, unix, fake, kind, code, value]`. `unix` is 0 while the time is unknown, `fake` is 1
if a fake sensor was injected.

| Kind | Code | Value |
|---|---|---|
| `pulse` | why it misted: 0 console, else `MisterReason` (2 override, 3 pulse, 4 test, 5 fallback) | seconds on, ending at `uptime_s` |
| `fan-run` | 0 console, else `FanReason` (3 override, 4 cooling, 5 spread, 6 fresh air) | the same |
| `override` | 0 fans, 1 mister; plus 2 if forced on | seconds asked for |
| `override-end` | 0 fans, 1 mister | |
| `fault`, `fault-end` | 0 sensor failed, 1 tank empty, 2 too cold, 3 too hot, 4 too dry, 5 crash loop, 6 saved state lost | `fault` of a failed sensor during a grow: minutes between blind pulses, plus 32768 if learned; else 0 |
| `boot` | the chip's reset reason (`esp_reset_reason_t`); it also ends every fault before it | |
| `clock`, `refilled`, `grow-start`, `grow-finish` | | |
| `outage` | 0 seconds, 1 minutes | how long the box was off; logged once the clock is known |

A settings change is `[boot, uptime_s, unix, fake, "setting", name, before, after, by]`, the values as held (humidity
and temperature in tenths). `by` is `"console"`, `"web"`, or `"telegram"` followed by the sender's first name.
