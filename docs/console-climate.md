# Serial console: climate control

The commands of [`console.md`](console.md) that drive the climate controller. Nothing happens by itself until
`grow on`; the flag is in RAM, so a restart turns it off.

| Command | Does |
|---|---|
| `climate` | the whole decision: what is asked of the fans and the mister, why, and the numbers behind it |
| `explain` | the same in plain words: `say`, `why`, `next`, and a short line for `fans` and `mister` |
| `rules`, `rules <1-7>` | how Sporacus decides: the section titles, or one section's rows and sentences |
| `grow on`, `grow off` | starts (timers start afresh; nothing if one is on) or ends a grow |
| `override fans\|mister on <s>` | holds the output on for that long |
| `override fans\|mister off <s>` | holds the automatic request off for that long |
| `override fans\|mister auto` | back to automatic |
| `refilled` | clears a suspected empty water tank |
| `settings` | every setting and its value |
| `settings <name>` | one setting's unit, value, default, limits and step |
| `set <name> <value>`, `set defaults` | changes one, or restores them all; in RAM only |

An override replaces what the climate controller asks. It does not withdraw a `fans on` or `mister on` request, and
`OutputGuard` still applies. The controller waits to settle after console misting, but
does not stop a `mister on` that runs into fresh air. `inject` readings drive the controller. `override` lasts at most `override_max` seconds.

A setting takes effect at once; a pulse or spread burst already running keeps its length. A value out of range, off
its step or at odds with another setting is rejected. `include/climate-settings.h` lists them.

`explain` and `rules` come from `include/explain.h`. The console has no clock, so times are relative ("in 2 min").
A band row of `rules` is `range`, `name`, `does` and `now`, the last true for the band that applies.

## `climate`

Times are in seconds, `null` where they do not apply; `pulse_s`, `pulse_left_s` and `fresh_left_s` are 0 when
nothing is running.

| Field | Meaning |
|---|---|
| `sensor`, `band` | `waiting`/`ok`/`holding` (briefly unreadable)/`gone` (for the settle time or longer); `unknown`/`fine`/`top-up`/`dry`/`emergency` |
| `humidity`, `temperature_c`, `target` | the first two only while the sensor is `ok` |
| `fans`, `mister` | what the controller asks for |
| `fans_reason` | `idle`, `no-grow`, `sensor-waiting`, `override`, `cooling`, `spread`, `fresh-air` |
| `mister_reason` | `no-grow`, `sensor-waiting`, `override`, `pulse`, `test-pulse`, `fallback-pulse`, `fine`, `settling`, `awaiting-reading`, `fresh-air`, `fresh-air-turn`, `tank-empty`, `fallback-wait`, `dropout` |
| `fresh_hold` | why an owed fresh-air run has not started: `none`, `humidity`, `pulse`, `settling`, `awaiting-reading`, `override`, `cooling`, `dropout` |
| `forced` | the running or owed run ignores humidity: too long without one |
| `tank_empty`, `streak`, `streak_s` | suspicion; pulses and misting time without a rise |
| `pulse_s`, `pulse_left_s` | the pulse in progress |
| `last`, `last_s`, `last_ago_s` | kind, misting time and end of the last pulse |
| `check_in_s` | until misting can next be decided; it and the two below are `null` under a mister override |
| `fresh_in_s`, `fresh_left_s`, `forced_in_s` | fresh air: next due, left of this run, next forced |
| `test_in_s`, `fallback_in_s` | next test pulse, next fallback pulse |
| `fans_override_s`, `mister_override_s` | left on each override |
