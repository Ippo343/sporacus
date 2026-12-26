# Serial console: climate control

The commands of [`console.md`](console.md) that drive the climate controller. Nothing happens by itself until
a grow is started.

| Command | Does |
|---|---|
| `climate` | the whole decision: what is asked of the fans and the mister, why, and the numbers behind it |
| `explain` | the same in plain words: `say`, `why`, `next`, and a short line for `fans` and `mister` |
| `rules`, `rules <1-7>` | how Sporacus decides: the section titles, or one section's rows and sentences |
| `grow` | whether a grow is on; if so its `name`, `grow_id`, `day`, `day_exact` (false: this day or later) and `start` (unix time, `null` while unknown) |
| `grow start <name>`, `grow stop` | starts a grow (name of 1 to 32 characters; refused while one is on) or abandons it ([`console-grow.md`](console-grow.md)) |
| `grow on`, `grow off` | the same without a name; `on` does nothing while one is on |
| `override fans\|mister on <s>` | holds the output on for that long |
| `override fans\|mister off <s>` | holds the automatic request off for that long |
| `override fans\|mister auto` | back to automatic |
| `refilled` | clears a suspected empty water tank |
| `settings` | every setting and its value |
| `settings <name>` | one setting's unit, value, default, limits and step |
| `set <name> <value>`, `set defaults yes` | changes one, or resets them all (the `yes` confirms it) |

An override replaces what the climate controller asks. It does not withdraw a `fans on` or `mister on` request, and
`OutputGuard` still applies. The controller waits to settle after console misting, but
does not stop a `mister on` that runs into fresh air. `inject` readings drive the controller. `override` lasts at most `override_max` seconds.

A setting takes effect at once; a pulse or spread burst already running keeps its length. A value out of range, off
its step or at odds with another setting is rejected. `include/climate-settings.h` lists them.

`max_run` and `rest` are the guard's longest mist run and rest. A change never lengthens a run already going or
shortens a rest already owed. No pulse may be longer than `max_run`.

## After a restart

Settings, the grow and a suspected empty tank are saved in NVS when the sensor is next quiet, and before a `reboot`.
Overrides and running pulses are forgotten. Fresh air is due at once, under the usual humidity rules.

`status` also gives `crashes` (crash restarts in the last hour of running) and `crash_loop` (three of them),
`storage` (`ok`, or what neither saved copy could give: `settings-lost`, `grow-lost`, `all-lost`) and `outage`
(`none`, `unknown` while there is no clock, or `known` with `outage_s`). With the grow lost, one is assumed to be on:
`grow on`, `off` or `stop` settles that (`start` is refused while it is on). `set` settles lost settings.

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
| `fallback_every_s`, `fallback_from` | between blind pulses should the sensor fail now; `timer` (`fallback_interval`), `learned`, or bounded: `most` (10 s every 5 min), `least` (10 s an hour), both per 10 s of `fallback_pulse` |
| `learned_mist_s`, `learned_s` | the learner: misting in, and length of, the last 24 usable hours. 6 h of them are needed |

Time is usable during a grow with a working sensor, no empty tank, no injected reading and nothing switched by hand
(mister or fans), nor for `settle` after switching by hand, injecting or a sensor failure. The totals are saved once per usable hour.
