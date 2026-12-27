# Sporacus: plan

Status 2026-12-27: the software for our own box is complete, and nothing has run on real hardware yet. Hardware tests start in a few days: the
bench test and the dry run (section 8, steps 4 and 5). Published as open source with ready-made firmware, as a pre-release (section 8, step 6). Also left: the questions to the user in section 9. Items marked **(proposed)** have not been agreed yet; everything else has.

## 1. Scope

An ESP32-S3-Zero that keeps a fruiting box humid and ventilated, records what happened, and is run from a phone.

**Hardware**

| Part | Connection | Notes |
|---|---|---|
| Two fans | One shared 5 V relay | One blows in, one blows out, on opposite sides of the box |
| Ultrasonic mister | Its own 5 V relay | Inside the box, next to the incoming-air fan. Starts by itself when powered |
| Relay inputs | Through a level shifter | 3.3 V control signals are not a problem |
| DHT11 | 3.3 V, one data pin | To be replaced later, probably by an SHT31/SHT4x |
| Status light | Colour LED built into the board (GPIO21) | No extra part |

**Out of scope:** OTA updates, heating (separate mat with its own probe and controller), CO2 sensing, a colonisation
mode, venting for high humidity (the DHT11 can't be trusted there), a web app password.

## 2. Features

### Fans

One relay, several reasons to run. In priority order:

1. **Safety limits**
2. **Manual override**: on or off for a chosen time, then back to automatic.
3. **Emergency cooling**: a last resort, because it dries the box out. Vent above 35 °C, stop at 34 °C (both configurable). The heating mat's own controller handles normal temperature.
4. **Mist spread**: a burst of a few seconds, a set delay after each mist pulse. 0 disables it.
5. **Fresh air**: starting at 1 min every 30 min, run length adjustable in 10 s steps from 10 s to 5 min, but **humidity comes first** (see Mister). With
   a failed sensor it simply follows the timer. Needs no clock.

The UI always shows the current reason, see "Explaining itself".

### Mister

- **Target: 90 % or more at all times.** Mist, wait for the fan burst and for the air to settle, measure again.
- **The drier the box, the longer the pulse.** The wait is always 3 min: the DHT11 needs 6 to 30 s in moving air to
  show two thirds of a change, and longer in still air.

  The two lower band limits are absolute humidity settings (85 % and 75 %), kept below the target.

  | Reading, with a 90 % target | Band | Mist | Then wait |
  |---|---|---|---|
  | 90 % or more | Fine | - | - |
  | 85 to 90 % | Top-up | 10 s | 3 min |
  | 75 to 85 % | Dry | 20 s | 3 min |
  | under 75 % | Emergency | 60 s | 3 min |

- **Humidity comes far before fresh air.**
  - Fresh air only runs at 85 % or more. Below that it is put off until humidity has recovered.
  - A pulse that is due goes first, including its 3 min wait and the new measurement. At 85 % or more that is one pulse
    at most, then fresh air gets its turn. Otherwise a box hovering just under the target would never get any.
  - A fresh-air run stops early if humidity falls below 75 %.
  - After 2 hours without fresh air, one normal run (1 min) happens anyway, so an empty tank can't cut off the air for
    days.
- Never mists during a fresh-air cycle; one that comes due mid-pulse waits for the pulse to end. Emergency cooling
  does not block misting, otherwise a hot day would dry the box out. **(proposed)**
- Maximum run time (60 s, never above 120 s) and minimum rest (30 s, never below 10 s) apply always, including during a manual override. The mister also
  rests first after every restart, so a reboot loop can't keep it on. These limits are a backstop against bugs and
  soaking, chosen by judgement, not taken from the mister's specifications.
- **Sensor failure:** raises a fault and repeats what worked: the same amount of misting as in the last 24 hours with a
  working sensor, in evenly spread 10 s pulses. Details:
  - It is the same average duty cycle, not a replay: total mist seconds divided by usable hours, frozen when the sensor
    fails. Example: 15 min of mist in 24 h is 37.5 s an hour, so one 10 s pulse every 16 min.
  - Hours with a manual override, a suspected empty tank or no grow don't count.
  - With less than 6 usable hours, it uses the fixed timer instead: 10 s every 10 min (configurable).
  - Never less than 10 s an hour, never more than 10 s every 5 min, so one odd day can't flood or dry the box.
    The upper limit also applies to values set by hand; the lower one does not.
  - The learned amount is saved every hour, so it survives a restart, and is cleared when a grow is finished.
  - Known gap: it repeats yesterday even if today is drier.
- **Short dropouts are not a failure.** Until the sensor has been silent for the 3 min settle time, nothing new starts and
  whatever is running finishes. Only then does the failure mode begin. A cheap sensor on a long wire will miss readings.
  **(proposed)**

### Humidity out of sensor range

- The DHT11 has two published specifications: 20-90 % RH (older) and 5-95 % (2018), both around ±5 %. So a reading of
  85 % means roughly 80-90 %, and above the limit the number means only "very humid".
- Each sensor driver declares its own trusted range. DHT11 default: 20-90 %. Swapping the sensor changes the limits.
- **Outside the range:** the app shows "above 90 %, out of sensor range" instead of a precise figure, and charts shade
  that zone. Too humid also means no misting is needed, so control still works.
- It is a **warning in the app, not a Telegram alert**: right after misting it is normal and even desirable.
- **Stuck sensor: not detected automatically for now.** Hours above 90 % used to look suspicious, but with a 90 % target
  that is what a healthy box does. Reconsider with real data. **(proposed)**
- The target can be set up to 90 % with the DHT11, the last value it can confirm. The sensor can tell that 90 % has been
  reached, not how far above it the box is.

### Empty water tank (inferred from the sensor)

- 5 pulses in a row, or 2 minutes of misting in total, with no rise in humidity: raise "tank probably empty", stop
  misting, send an alert. The 2-minute rule matters in an emergency, when 5 pulses would mean 5 minutes of running dry.
- Only pulses below 85 % count. Close to the target the DHT11 may simply not show a rise.
- One test pulse per hour checks whether it has recovered, so a false alarm can't dry the box out. An "I refilled it"
  button resumes at once.
- Known gaps: it's a guess near 90 % humidity with the DHT11, and impossible while the sensor is dead.

### Without a grow in progress

Fans and mister stay off until a grow is started. Live readings and manual override still work.

### Settings

- Every number in the control rules is a setting with a default, not a constant. Changes apply at once, no restart.
- Each is defined once, with its default, limits and step. Validation, storage, console and web page all use that.
- The app shows the everyday ones (see the mockups). The rest, such as band limits and empty-tank limits, can be changed
  from the console. **(split proposed)**
- "Longest mist run" and rest are settings too, but `OutputGuard`'s absolute limits (120 s, 10 s) are fixed in code on
  purpose. A change during a run or rest can only make that one stricter.

### Wiring

Agreed 2026-12-27, so that others can use the box without editing code. The **Hardware** page in the app and the USB console set:

- the pins of the sensor, the fans' relay and the mister's relay, and whether a relay switches on with a high or a low signal
- the sensor type: only the DHT11 for now. Each type brings its own trusted range.

Rules:

- **A new box drives no pin until its wiring has been confirmed once**, so a wrong guess can't switch on a mister. Sensor 4, fans 5 and mister 6 are
  filled in as suggestions; the relay signal has no suggestion. Until then the app says so, and no grow can start.
- Saved on the board and applied by a restart, which saving triggers.
- Only pins that are safe on the ESP32-S3-Zero are accepted, each used once. Not those for boot mode, USB, flash or the status light.
- Refused while a grow is on, unless the wiring is unset or damaged: then nothing runs anyway. **(proposed)**
- Damaged wiring data counts as not set: relays untouched, a fault shown. It is never replaced by the suggestions. **(proposed)**
- "Reset settings" leaves the wiring alone, like WiFi. Not settable from Telegram. **(proposed)**

### After a power cut

The box picks up the grow by itself, with nobody there and without WiFi.

- **Saved within seconds of a change:** the active grow and its start date, settings, and "tank probably empty". The learned
  misting is saved every hour. A half-written value falls back to the last good one, never to "no grow".
- **At start:** relays off, wait for a first good reading, then normal control. The mister rests 30 s first. Fresh air
  counts as due at once, under the usual humidity rules, because the air has been standing.
- **Deliberately forgotten:** manual overrides and the pulse or fan run that was in progress.
- **Never blocked by WiFi:** a router often starts slower than the box. Without a connection, at start or later, it tries
  the saved networks every minute for 10 minutes, then every 5 minutes for as long as it takes, also while its own
  access point is up. A try can briefly drop a phone from that access point, so it waits while someone is using the
  setup page, for at most 5 minutes. **(the wait is proposed)**
- **Visible afterwards:** the outage is in the event list and leaves a gap in the charts. Its length comes from the last
  record and the time once known. Telegram message if it lasted more than 2 min (agreed).
- **Finishing a grow** is resumed if the power goes halfway: report first, then clear.
- **No WiFi, so no clock:** the board has no battery-backed clock, so after a power cut it doesn't know the time until
  WiFi or a phone tells it. Everything must work in that state, for days if need be:
  - Control never uses the time of day, only time since start. A clock that appears or jumps changes nothing.
  - The time is unknown until confirmed. It is never guessed and never shown as if it were real.
  - A phone that opens the app, also through the box's own access point, sets the clock without internet.
  - Texts switch from "checks again at 14:25" to "checks again in 2 min".
  - Records are kept in order by boot number and uptime, and dated later. The outage says "length unknown" until then.
  - The grow's day count shows "day 23 or later", from the last known time plus the time since start.
  - If the power fails again before the time is known, that stretch stays undated: it appears in order in the charts, marked
    "time unknown", and counts in the harvest report's totals.
  - Alerts wait for WiFi. The 2 min rule for the outage message is applied once the length is known; if it never is, the
    message says so.
  - A restart without losing power (crash, watchdog) should keep the clock. To check on the bench.
- **Repeated crashes** look different from power cuts (the board knows why it restarted): 3 crashes in an hour raise a fault.
- Known gap: while the power is out nothing works and nobody is told. That would need a battery or an outside monitor.
- Tests: the simulator cuts the power at random moments, with the clock back at once, days later or never; the board harness reboots mid-pulse and mid-write.

### Explaining itself

So nobody has to remember the rules, and friends can look them up instead of asking.

- **On the main page:** a short text saying what the box is doing, why, and what happens next and when. For example: "Letting
  the mist settle. Humidity is 87 %, just under the 90 % target. It misted at 14:22 and checks again at 14:25."
- **"How Sporacus decides" page:** all the rules in plain words, with the band that applies now highlighted.
- **Never written by hand twice:** the controller reports its decision as a reason plus the numbers behind it, and the
  text is built from that and the live settings. A test checks that every reason has a text.

### Alerts

- Banner in the web app, status light, and Telegram message when a fault starts and when it clears.
- Agreed 2026-12-26, all limits adjustable:

  | Fault | Default limit |
  |---|---|
  | Sensor failed | No good reading for the 3 min settle time |
  | Tank probably empty | See above |
  | Too cold | Below 25 °C (25 itself is fine) |
  | Too hot | Above 30 °C (30 itself is fine). Emergency cooling still starts at 35 °C |
  | Too dry | Below 75 % for 30 min |

- Telegram: one message at the start, a **reminder every hour** while it lasts, one when it clears, with sound at any hour.
  One chat, which can be a group.
- A fault whose condition is over stays on until its clearing time is up. Meanwhile the banner says what was ("Was too hot") and, where it can
  be told, how long is left, and looks calmer. The hourly reminder is held back.
- Only during a grow. Without one, the app still shows a failed sensor.
- **Commands from Telegram**, wanted by the user 2026-12-26. Built after the alerts, as a task of its own:
  - `/status` answers with the live status text and readings.
  - `/settings` lists the settings with their values; `/set <name> <value>` changes one, for example `/set target 88`. The same limits
    and checks as everywhere else, and the answer shows the old and the new value. `/help` lists the commands.
  - No manual mist or fan commands: the user finds them unnecessary. Not from Telegram either: WiFi, the bot's own connection,
    starting or finishing a grow. **(this last line proposed)**
  - The chat will be the user's friends' group: trusted people with the same rights as the user. All of them get the alerts and may
    use every command, `/set` included (agreed). Only the connected chat is answered; everyone else is ignored.
  - **(proposed)** Connecting: after pasting the bot's token, the app shows a one-time code, and the user sends `/connect <code>` in the
    chat.
  - Telegram can give a group a new id when it is upgraded: follow it, don't lose the connection.
  - The token is a secret: never shown again after saving, nor in logs, exports or the console.
  - Commands older than 2 min are not carried out, so nothing old runs after an outage. Each command gets an answer, and a change is logged as an event with the
    sender's first name.
  - The box asks Telegram for messages, so the router needs no change. Check that the memory for the open connection is there.
- No "too humid" alert, for the same reason there is no humidity venting.
- Known gap: with no power or no WiFi the box can't send anything. Messages queue until WiFi returns.

### Status light

"Lively", chosen 2026-12-26. The topmost line that applies wins **(order proposed)**:

| State | Light |
|---|---|
| Fault: tank probably empty, sensor failed | Red, blinking once a second |
| Needs attention: too hot, too cold, too dry | Amber, double blink every 3 s |
| WiFi setup, own access point up | Purple, breathing |
| Misting | Blue, breathing |
| Fans running | Teal, breathing |
| No grow | White, a short blip every 5 s |
| All good | Green, slow breathing (4 s) |

Misting and fans follow the real outputs, so an override shows too. Dim by default, with a brightness setting that can turn it
off; faults light up even then.

### History

- Charts: hour / day / week / whole grow, as in the approved mockups, with fan and mist activity marked.
- Event list, CSV download.

### The current grow

One grow at a time. There is no way to run several side by side.

- **Start:** give it a name; it starts now, the date can't be set in the past. **During:** add dated notes and harvests; both are marked on the charts.
- **Harvests are logged per flush.** A flush can have several pickings, each with a date and grams, which can be corrected or
  deleted. The app adds them up and suggests the current flush.
- **Finish:** the app offers the CSV download and asks for confirmation. The report is written and verified first; only
  then are the readings, events and diary cleared, so a power cut can't lose both. WiFi and settings stay.
- Full charts cover the whole grow in progress; see the tiers in section 3.

### Harvest reports

The last **10** finished grows, in detail (2 or 3 grows a year are expected). Each report holds:

- name, start and end dates, final note, and the dated diary notes
- every flush: its pickings (date, grams), its sum, days since the start or the previous flush, plus the total
- one line per day: lowest, average and highest temperature and humidity, misting time, fan time, share of time at or
  above the minimum humidity
- settings used, including changes made during the grow
- faults: what, when, how long

Daily figures are gathered as the grow runs, so they cover all of it even after detailed readings are overwritten.
When all 10 slots are full, finishing a grow replaces the oldest report, after a warning and an offer to download it.
Reports can be deleted one by one.

### Setup

Access point with captive page, WiFi setup, device name, `.local` address, time from the internet or the phone.
The full web app also works over the access point. The access point has no password and is up only when needed (no WiFi set up, or
connection lost), following andromeda's logic.

## 3. Architecture (proposed)

```
sensor driver --> ClimateController (pure logic) --> OutputGuard --> relays
                        |                              (max on, min rest, off at boot)
                        +--> history store --> charts / CSV
                        +--> alerts --> banner, LED, Telegram
web app <--> WebSocket commands + state broadcast
```

- **`ClimateController`** takes time, reading and settings, and returns outputs plus a reason. No Arduino code, so it
  is tested on the PC.
- **`OutputGuard`** is a separate last step that enforces the hard limits, so a control bug can't leave the mister on.
- **`SensorSource`** is a small interface: DHT11 now, SHT later, simulated on the PC.
- The control loop never waits for network or flash. A watchdog restarts a hung board, and relays start off.
- **Telegram** runs in its own task, because an encrypted connection can block for seconds.

### God mode

Andromeda's USB serial console (one JSON object per line) and its Python harness that runs tests on the real board.
Always compiled in, also in public releases: it needs a USB cable.

- **Fake sensor:** any reading, or a dead, stuck or out-of-range sensor.
- **Fast clock** for the control logic, to check a day of cycles in minutes. Needs a fake sensor reading. While it runs both relays stay off and nothing is
  saved, logged or sent, except for one small mark that it ran. It ends after 30 min at the latest. The board restarts to leave it, so it goes on
  from what was saved. **(proposed)**
- **Read everything:** outputs and reasons, controller state, settings, history, memory.
- **Faults:** empty tank, WiFi loss, full history, reboot in the middle of a write. **Fill the history** with made-up data.
- `OutputGuard` always runs on real time and can't be bypassed, so a test can't leave the mister running. **(proposed)**
- The harness refuses destructive tests while a grow is in progress, unless forced. **(proposed)**
- Fake readings never reach the history or the learned misting.
- Every later task adds its own commands and board tests.

### Data retention

Three tiers, each fed directly from the live readings. Sizes are coarse; exact record formats come at implementation.

| Tier | One record per | Kept for at least | Reserved | Used for |
|---|---|---|---|---|
| Fine | 5 s | 24 hours | 192 KB | Watching single mist pulses, tuning |
| Medium | 1 min | 14 days | 192 KB | Day and week charts |
| Coarse | 10 min, with min / average / max | about 6 months | 448 KB | Charts of the whole grow |
| Events | each pulse, vent, fault, change, reboot | 60 days at up to about 540 a day | 512 KB | Event list, chart markers |
| Current grow's diary | - | until the grow is finished | 64 KB | Notes and harvests |
| Harvest reports | one line per day, plus details | last 10 grows | 176 KB (16 KB each, one spare) | Past grows |

- 5 s is about as fast as is useful: the DHT11 takes 6 s or more to respond to a change.
- Coarse records keep the minimum and maximum so short spikes don't vanish in the average.
- Charts pick the finest tier that covers the visible period. CSV download lets you choose the tier.
- The oldest records in each tier are overwritten first. Total: 1.53 MB of the 1.88 MB data area.
- Ring buffers written straight to the data partition, with no file system: a power cut loses only
  the period being gathered (5 s, 1 min or 10 min, by tier) and a few seconds of records waiting to be written. Flash
  wear is negligible.
- **No long write buffer, on purpose:** wear comes from erasing, and buffering doesn't change how often a block is erased
  (the busiest tier about once a day, roughly 270 years to 100,000 erases). It would only lose more in a power cut. At
  most 1 min may be grouped.
- **Clearing:** each log opens a new sector whose header says that nothing older counts. One small
  write per log instead of a mass erase, and safe to repeat after a power cut.
- **Events:** the same ring log with 8-byte slots (16-byte ones would hold only 59 days). Runs are logged when they end, so one cut
  short by a power cut is missing.
- **Time:** records made before the clock is known are stored against a boot number and uptime, then dated once the
  time arrives. If the power goes again first, they stay undated.

### Flash layout (4 MB)

| Area | Size | Use |
|---|---|---|
| Boot | 36 KB | Bootloader and partition table, fixed by the chip |
| Settings (NVS) | 156 KB | WiFi, limits, Telegram token |
| App | 1.94 MB | Andromeda's S3 build is about 1.41 MB, including code we drop |
| Data | 1.88 MB | The tiers above |

No space is left over. The app must start on a 64 KB boundary, which is why boot and settings share the first 192 KB.
Flashing new firmware over USB leaves the history intact as long as this layout stays fixed.

## 4. What comes from andromeda

| Take almost as is | Take the pattern, rewrite the content | Leave |
|---|---|---|
| WiFi manager, recovery, saved networks, AP rejoin | Web server and WebSocket layer | Effects, geometry, FastLED rendering |
| Wall clock, time sync, timezone table | Command parser, state builder | OTA, release scripts, web installer |
| Write queue and settings helpers | Serial console | Battery, brightness, power |
| Log ring and loggers | mDNS (theirs is mostly multi-lamp logic) | Multi-lamp "constellation" |
| UI build into one gzipped page, WiFi and time views | Native simulator and Node bridge | Mutation and coverage tooling |
| `/prep-pr` scripts, `AGENTS.md` structure, on-board test harness | `/prep-pr` review checklist and test commands | `/release` |

- **New standalone repository, locally and on GitHub**, copying files rather than sharing a library: andromeda's web
  layer is tied to its render loop and OTA. Public since 2026-12-27.
- Same pinned toolchain: PlatformIO, Arduino core 3.3.12, C++17.
- **Simulator:** a simple box model (mist raises humidity, vents pull it toward room level) with sped-up time, so
  days of control can be watched in minutes.

## 5. How the work gets done

**Roles**

| Role | Model | Does | Does not |
|---|---|---|---|
| Coordinator | Opus | Splits the work, writes briefs, reviews finished PRs, reports to you | Write implementation code |
| Implementer | Sonnet subagent | One task on one branch, takes it through `/prep-pr` | Merge |
| Reviewer | A different, fresh Sonnet subagent | Reviews the branch without seeing the implementer's conversation | Edit the code |

**Each task**

1. The coordinator writes a brief: goal, files, which andromeda files to copy, tests expected, what done looks like.
2. The implementer builds it with tests, then starts `/prep-pr`.
3. A fresh reviewer returns findings and the implementer fixes them. **At most 3 rounds**, with a new reviewer each
   time. If round 3 still finds a real problem, work stops and the coordinator rethinks the task.
4. `/prep-pr` tidies the commits, runs all tests on every commit and opens the PR.
5. The coordinator reviews the cleared PR and sends problems back to the implementer.
6. The coordinator merges once the PR is reviewed and its full test sweep is green. Standing authorization given
   2026-12-26, until revoked; before that, and if revoked, you approve every merge.
7. The full sweep also runs on battery (`-AllowBattery`). Standing authorization given 2026-12-26, until revoked.

**Limits**

- One task at a time (since 2026-12-26, to stretch the usage limit; it was two). Each gets its own worktree, because `/prep-pr` checks out commits while testing.
- If a subagent can't start its own reviewer, the coordinator starts it and passes the findings back.

**Changes to andromeda's rules**

- Its `conventions.md` rule against weaker subagent models came from a trial of free OpenCode agents. It does not apply
  to Sonnet or Haiku and is not carried over.
- If a task fails its 3 rounds, the coordinator splits it smaller before retrying.
- `/prep-pr`'s interaction checklist is about lamps (render modes, brightness, OTA). Ours covers overrides, output
  limits, vent and mist overlap, sensor failure, clock changes, WiFi/AP changes, history writes and settings.
- Its rule that anything visual needs your sign-off before the PR stays. Exception (2026-12-26): the web app may be merged once the
  coordinator has compared every page with the approved mockups; screenshots are left for you to review afterwards.

## 6. GUI mockups first

**Approved 2026-12-26**, the reference for the web app. Includes the status explanation and
the "How Sporacus decides" page: https://claude.ai/artifact/LcwzYQmEAmtmDU5CqtKxG7

Clickable, phone-sized pages with made-up data, starting from andromeda's look:

1. Status: readings, what is running and why, next events, override, alert banner
2. History: charts and event list
3. Current grow, finishing it, and harvest reports
4. Settings: humidity, fresh air, cooling, alerts and Telegram
5. WiFi, time and device pages, adapted from andromeda

## 7. Open points

1. ~~Project name~~: Sporacus ("No, I'm Sporacus!"), successor to "Henry Il Selvaggio".
2. ~~Starting values for alert limits~~: agreed, see Alerts.
3. Relay signal: unknown whether high or low means on. Set on the Hardware page; first bench test with fans and mister
   unplugged. Also, at power-up: some level shifters pull their inputs high, which could switch a relay on for a moment while the
   board boots. Check on the bench.
4. Layout of the box, to check with a fog test: intake fan high on one side, exhaust fan low on the opposite side, mister
   a little downstream of the intake and not in front of the exhaust. Sensor at mushroom height, past the middle towards
   the exhaust, out of the direct fog path, or it reads wet.

## 8. Build order (proposed)

1. Repository, `AGENTS.md`, adapted `/prep-pr`, build and test setup. **Done 2026-12-26.**
2. Board bring-up, in two tasks: (a) relays, output guard, sensor, **done 2026-12-26**; (b) God mode console and board test harness, **done 2026-12-26**. Pins: sensor GPIO4, fans GPIO5, mister GPIO6.
3. The rest of the software, one task at a time, going through the rounds in order. A task starts when what it needs has been merged:

   | Round | Lane A: control | Lane B: platform |
   |---|---|---|
   | 1 | Control logic, then its board tests (**done 2026-12-26**) | History store: three tiers (**done 2026-12-26**), then events and clearing (**done 2026-12-26**) |
   | 2 | Explanation texts (**done 2026-12-26**), then simulator (**done 2026-12-26**) | WiFi, access point, clock (**done 2026-12-26**) |
   | 3 | Saved settings, grow state, power-cut recovery (**done 2026-12-26**) | Faults and status light (**done 2026-12-26**); Telegram alerts (**done 2026-12-26**); Telegram commands (**done 2026-12-26**) |
   | 4 | Grow lifecycle: diary, harvests, reports (**done 2026-12-26**); learned misting (**done 2026-12-26**) | Web server and its data interface (**done 2026-12-26**) |
   | 5 | Long simulated runs with random power cuts and lost clocks (**done 2026-12-26**) | Web app, from the approved mockups (**done 2026-12-26**) |

   If one lane is ahead, it may start its next task early when nothing it needs is missing.
4. First bench test, with fans and mister unplugged: relay signal, sensor, on-board tests, everything above. Decided
   2026-12-26: write all the software first, debug on hardware afterwards. Until then every PR says what is untested.
5. Run on the real box without mushrooms for a few days and tune.
6. **First public release**, the user's goal of 2026-12-27: open source under MIT, usable without building anything, with a short user manual.
   - Wiring settings (section 2): core, console and web interface, then the Hardware page.
   - MIT license, with notices for the libraries in the firmware (`THIRD-PARTY.md`). The time zone table was written for andromeda from public rules.
   - `README.md` is the user manual.
   - Ready-made firmware (`docs/releasing.md`): one file for a new board, one for updating, flashed from the browser with Espressif's own page.
   - `v0.1.0-beta.1` is a pre-release, marked untested on a real board.

   After the bench test and dry run: photos and confirmed values in the README, then `v0.1.0`. Open: temperature limits that suit other species. Nice to
   have: tests on GitHub, a changelog, a contributing guide, an SHT31/SHT4x driver, a web installer of our own.

Agreed 2026-12-26 for unattended work: the simulator's findings about default numbers are reported, not applied. Usage may be used up.

Order agreed with the user on 2026-12-26: long simulated runs, then the items below, then the consolidation rounds last, so that they
cover all the code. The goal set for today includes these nice-to-haves.

- A status message in the Telegram chat that updates itself. `/live` posts it and `/live off` stops it, so nobody gets one unasked. The box edits it at
  most once a minute, without a sound, and carries on with the same message after a restart. If someone deletes it, it stops. **Done 2026-12-26.**
- A control page for the simulated box, like Andromeda's simulator has. In a second tab the user sets humidity and temperature by hand,
  fails the sensor or empties the tank, and watches the app react. Simulator only, never in the firmware. **Done 2026-12-26**, at `/sim`; the
  user's look at it is still to come.
- God mode's fast clock (section 3), found missing in a check of this plan against the code. **Done 2026-12-26.**

When all that is merged: up to five consolidation rounds over the whole program, one after the other. Each looks
for bugs, streamlines the code, improves performance and removes duplication, and ends in a reviewed PR. Stop early if a round finds nothing
worth changing. This replaces the single bug hunt.

The rounds: (1) control logic, sensor, alerts, explanations and console, **done 2026-12-26**; (2) everything saved: settings, history, grows, reports, **done 2026-12-26**; (3) WiFi, web
server, web app and Telegram, **done 2026-12-26**; (4) the whole program, for duplication, speed and size, **done 2026-12-26**; (5) the whole program again, bugs only, with fresh eyes. **Done 2026-12-26.**

What they found (PRs 39 to 43): one serious bug, a bad flash sector could leave a finishing grow stuck with misting and fans off; eight or so small ones in saved
values, reports, dates and time zones. Actions that the app, the console and Telegram share now have one implementation, and the simulations run the
board's own restart code. By the end they found little: the next bugs will show on the real board.

Agreed for those rounds (the user, 2026-12-26):

- Restructure freely, as long as behaviour stays the same, all tests pass and an independent review agrees.
- Better behaviour: use judgement and list it, except for misting and fans, which are only reported.
- Stop cleanly when weekly usage reaches 75 %.

The web app loads as Andromeda's does: one gzipped page with everything inlined, revalidated by `ETag`, so that a repeat load is one empty 304.

The user tried the web app on the simulated box on 2026-12-26 and approved its look ("nearly perfect already"). The feedback from that (absolute
humidity and cooling thresholds, clearer settings, one chart, outlines and event colours, banners that say when a fault is only clearing) is
**done 2026-12-26**, and the user approved the new look.

The simulator can use the real Telegram (`--telegram`). The user tried it on 2026-12-26 and it worked; of Telegram, only the board's own
encrypted connection is untested.

The status light's look is agreed (see section 2). Colours and brightness on the real LED are checked on the bench.

## 9. Calls made while you were away

Choices the coordinator made without the user, to be confirmed or changed. Each says what the alternative was.

- **The control loop pauses for up to 0.4 s while a flash sector is erased (confirmed 2026-12-26).** The chip can't run code from flash meanwhile.
  It happens about 40 times a day, right after a sensor read, and can make a mister run at most 0.4 s longer. The
  alternative is moving much of the firmware into RAM.
- **A flash sector that won't erase stops only its own tier (closed 2026-12-26: too unlikely to spend more effort on; power cuts still matter)**, which keeps its older records. The alternative, skipping the sector,
  turned out to risk losing history after a brief failure.
- **Explainer wording:** the "How Sporacus decides" page already describes alerts, WiFi and power-cut recovery, which are still being
  built. The alternative was to leave them out and add them later.

- **Own access point stays up until the box is back on WiFi.** Andromeda switches it off after a while on lamps with a button to bring it
  back, but this box has no button.
- **Up to 5 saved WiFi networks**, the last one that worked tried first.
- **Time zone comes from the first phone that opens the app.** Until then texts say "in 2 min" instead of a clock time.
- **If the saved grow can't be read at all, the box assumes a grow is on** and says so, rather than doing nothing. Worst case it mists an empty box
  until someone stops it.
- **After a restart with a suspected empty tank**, the hourly test pulse runs at once.
- **Alerts wait a little before starting and ending:** temperature must be out of range for 5 min to raise one and back for 10 min to clear it, so a
  reading that wobbles around a limit doesn't send a stream of messages.
- **A fault that is only clearing** says so in the banner and gets no reminder. The empty tank gives no time, since it depends on the humidity
  staying up.
- **Status LED brightness:** 30 % by default, in steps of 10 %. Switched off, faults still show at 10 %.
- **A Telegram message may arrive twice, but is not dropped** when the connection breaks halfway through sending.
- **The connecting code** has 6 digits, lasts 10 min and allows 5 wrong tries.
- **A Telegram command never runs twice.** If the power fails at the wrong moment it is lost instead, without an answer.
- **Telegram commands keep a secure connection open** (about 50 KB of memory, estimated). `telegram commands off` on the console frees it; alerts still work.
- **A new flush is suggested** when the last picking was more than 5 days ago; it can always be changed.
- **Diary limits per grow:** 100 notes of up to 240 characters and 8 KB of text in all, 128 pickings.
- **The oldest harvest report goes only once the new one is safely written.** This uses 16 KB of spare flash.
- **If a harvest report can't be written, the grow goes on** and misting resumes, with an error shown.
- **Learned misting leaves out hours with fans or mister switched by hand**, since both change how much mist the box needs.
- **After a restart with a dead sensor**, the first mist pulse comes after half the usual wait, since nobody knows when it last misted.

- **Factory reset resets the settings only (confirmed 2026-12-26).** Grow, diary, reports, WiFi and Telegram stay, unlike in the mockup.
- **The access point stays 30 s after joining WiFi** if the setup page was in use, so the phone can show the box's new address.
- **At most 4 phones or tabs at once**, and one CSV download at a time, to keep memory for Telegram.
- **The web server library has three known bugs that our code can't fix.** Someone already on the WiFi with a purpose-made program (not a
  browser) could crash or restart the box. Accepted: everyone on that network is trusted, and the box recovers from restarts.
- **Shown in the mockups but left out, since the box doesn't record it:** humidity in each misting event, "% of time humid enough" for the
  current grow (finished reports have it), when a Telegram message was sent, a device log, and a Telegram switch per alert.

- **A mist asked for by hand during the mister's 30 s rest now runs its full time once the rest is over.** Before, a 10 or 20 s one could pass
  without any mist. All safety limits still apply.
- **The app's event list leaves out the fan burst after each mist**, which drowned everything else. The CSV download has it.
- **The note on a harvest isn't kept in the finished report**, and the field says so. Keeping it would change the report's format.

- **The live Telegram status starts with `/live`**, instead of appearing in the group by itself. It also ends when Telegram commands are switched
  off (nobody could stop it then) or when the group gets a new id.

**Public release** (the user, 2026-12-27: goal "open sourced with MIT license, usable by a tech-savvy user without any rebuild", with a short user
manual in the README; "don't block on me"):

- **This repository goes public with its history (decided).** The user is fine with the email address in the commits. The history was searched for secrets:
  only made-up test values.
- **The Hardware page is merged without the user's sign-off** once it matches the look of the approved pages; screenshots are left for them.
- **Ready-made firmware is published as a pre-release, marked untested on a real board**, until the bench test and dry run are done. The alternative
  was to hold the release until then.
- **The third review still found a medium problem** in the Hardware page: Cancel during a slow check still saved and restarted. The rule says stop and split,
  so the wiring part, found clean, was merged on its own and the fix became its own small task with its own review.
- The species in the tests' grow names are made up.

### Simulator findings, for the user to decide

From simulated weeks with guessed box and sensor constants. Nothing was changed.

- **Empty-tank check: 1 % is too small a rise.** That is one step of the DHT11, so sensor noise counts as "humidity rose" and clears
  the suspicion: 3818 s of misting with an empty tank in the 3-day run, against 1000 s without noise. It would also make alerts start and clear
  repeatedly. **Decided 2026-12-26:** raise the default `tank_rise` to 3 %, after testing it in the simulator.
  **Tested: it stays at 1 %.** At 2 or 3 % a box with a weak mister (0.3 %/s) in a dry room (30 %) got a false "tank empty" in 20 runs out of 20, and its
  average humidity fell from 83 % to 81 or 68 %. At 1 % there were none. An empty tank is found equally fast (20 to 30 min) at any value. The price of 1 %: noise
  keeps clearing the suspicion, so the mister runs dry for about 6,500 s in the 24 h after the tank empties, against about 1,550 s at 3 %. **For the user:**
  once the real mister's strength is known, 3 % is probably better if it is a strong one.
  **The user set 5 % on 2026-12-26**, to be checked on the bench with the real mister. In the
  simulator 5 % gives the weak mister in a dry room the same false "tank empty" as 2 or 3 %.
- **In a room already at 85 % an empty tank is never noticed**, since pulses at 85 % or more don't count. **For the user:** reported only.
- **A long `rest` setting can delay forced fresh air** by up to that rest. **For the user:** reported only.
- **Fresh air can start while the mister is switched on by hand.** Kept as it is: whoever switches it on is looking at the box.
- Defaults otherwise look sound: average humidity 93 % in a normal room (55 %) and 91 % in a very dry one (30 %), at or above 85 % for
  98 % and 95 % of the time, and never more than 34 min without fresh air.
- With a dead sensor for 3 days, learned misting keeps a normal room (55 %) at 91 % on average, lowest 81 %. The fixed timer gave 69 % and 63 %.
- In a very dry room (30 %) learned misting reaches 79 % on average, lowest 67 %, because "never more than 10 s every 5 min" holds it back:
  the healthy box mists 3463 s a day there and blind it may only do 2880 s. **Decided 2026-12-26:** the limit stays.
- The fixed timer (10 s every 20 min), used only in the first 6 hours of a grow, is too little in every simulated room but a humid one. **Decided 2026-12-26:** 10 s every 10 min (done). In a
  normal room (55 %) that gives 82 % on average instead of 69 %.
- **Found in the consolidation rounds. For the user:**
  - Fresh air can start during a mist asked for by hand. Reported only.
  - **Decided and done 2026-12-26:** a restart while finishing with "tank empty" suspected no longer passes the suspicion on to the next grow.
  - **Decided and done 2026-12-26:** after 5 min without a history, finishing is given up and the grow goes on (or ends, if its report is saved as written).
- **Long random runs** (8,652 simulated days, 122,828 power cuts, half of them in the middle of a write): no bug found in the firmware.
