# Serial console (God mode)

USB serial, one command per line. `pio device monitor` shows what you type and sends it on Enter.

Each command gets one line of JSON back, `{"ok":true,"cmd":...}` or `{"ok":false,...,"error":"why"}`. Only replies
start with `{`; everything else is log. A command may start with `#<number>`, which the reply echoes as `id`. A
blank line gets no reply. Lines over 159 characters and non-ASCII bytes are rejected. A word in double quotes may hold spaces, with
`\"` and `\\` inside it.

| Command | Does |
|---|---|
| `help` | lists the commands |
| `status` | version, uptime, reset reason, free heap, injection, crashes, lost storage, the last outage |
| `banner` | prints the boot banner again |
| `sensor` | source, state, temperature, humidity, range, age, the real sensor's last read error |
| `outputs` | fans and mister: requested, on, guard reason, seconds left on the console's request |
| `fans on <1-600 s>`, `fans off` | requests the fans |
| `mister on <1-120 s>`, `mister off` | requests the mister; 60 s runs and 30 s rests still apply |
| `inject reading <C> <%RH> [1-600 s]` | a fake reading (default 600 s) |
| `inject fail [1-600 s]` | a failed sensor |
| `inject off` | back to the real sensor |
| `reboot` | restarts the board |

The climate controller's commands (`climate`, `explain`, `rules`, `grow`, `override`, `refilled`, `settings`,
`set`) are in
[`console-climate.md`](console-climate.md), `alerts` and `light` in [`console-alerts.md`](console-alerts.md), and
`history` in [`console-history.md`](console-history.md), `telegram` in [`console-telegram.md`](console-telegram.md). The
grow's diary and reports (`grow`, `note`, `picking`, `diary`, `flushes`, `report`) are in
[`console-grow.md`](console-grow.md).

The network and clock commands (`wifi`, `name`, `time`, `timezone`) are in [`console-wifi.md`](console-wifi.md).

Requests go through `OutputGuard` and expire on their own. `off` withdraws the console's request; it does not forbid
the output to anyone else.

**Adding a verb:** a handler and a row in `kVerbs` (`include/console.h`), tests in `test_console.cpp`, a row here and,
if it needs the board, a case in `tools/hardware-tests/cases.py`.

## Board tests

**Unplug the mister and the fans until the polarity check has passed:** if the polarity is wrong, "off" is on.

```
$py = "$env:USERPROFILE\.platformio\penv\Scripts\python.exe"   # it has pyserial
& $py tools/hardware-tests/run.py --polarity        # guided relay check, first
& $py tools/hardware-tests/run.py                   # all cases but the mister's
& $py tools/hardware-tests/run.py fans banner       # by name (--list)
& $py tools/hardware-tests/run.py --allow-mister    # also runs the mister: water in the tank, about 5 min
& $py tools/hardware-tests/run.py --allow-erase     # also the cases that wipe the recorded history
& $py tools/hardware-tests/run.py --upload          # flash first; never without this flag
& $py tools/hardware-tests/run.py --force           # end an active grow and run anyway
```

`--port COMx` picks the port. Close the serial monitor first. Exit code: 0 passed, 1 a case or check failed, 2 nothing
could be run or a polarity answer came too late, 130 interrupted. `--polarity` does not upload: flash first, with
everything unplugged.

A run would end a grow, so with one active the harness touches nothing and stops, unless given `--force`. So does
`--upload` when the board answers but will not say; one that answers nothing at all is flashed. A run also lifts any `override` without asking. Settings survive its reboots and uploads and are left as they were;
cases that count on default values are skipped where the board's differ. The
`web-*` cases are skipped unless the board is on a network; this computer must then be able to reach it.

Every case ends by switching everything off, ending the grow and lifting the overrides, and Ctrl+C waits for that. If
the board does not confirm, a warning says what may still be on; "off" is confirmed by reading the state back. A killed harness (window closed, Ctrl+Break) says nothing: the requests then expire on the board, but a grow does not, not even on a restart (`grow stop`), and a setting a case had changed stays.

The harness's own tests need no board: `& $py -m unittest discover -s tools/hardware-tests`. They run the cases against
`firmware-sim.cpp`, the real console and guard on a virtual clock, built with the machine's `g++`.
