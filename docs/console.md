# Serial console (God mode)

USB serial, one command per line. `pio device monitor` shows what you type and sends it on Enter.

Each command gets one line of JSON back, `{"ok":true,"cmd":...}` or `{"ok":false,...,"error":"why"}`. Only replies
start with `{`; everything else is log. A command may start with `#<number>`, which the reply echoes as `id`. A
blank line gets no reply. Lines over 95 characters and non-ASCII bytes are rejected.

| Command | Does |
|---|---|
| `help` | lists the commands |
| `status` | version, uptime, reset reason, free heap, whether the sensor is injected and for how long |
| `banner` | prints the boot banner again |
| `sensor` | source, state, temperature, humidity, range, age, the real sensor's last read error |
| `outputs` | fans and mister: requested, on, guard reason, seconds left on the console's request |
| `fans on <1-600 s>`, `fans off` | requests the fans |
| `mister on <1-120 s>`, `mister off` | requests the mister; 60 s runs and 30 s rests still apply |
| `inject reading <C> <%RH> [1-600 s]` | a fake reading (default 600 s) |
| `inject fail [1-600 s]` | a failed sensor |
| `inject off` | back to the real sensor |
| `reboot` | restarts the board |

Requests go through `OutputGuard` and expire on their own. `off` withdraws the console's request; it does not forbid
the output to anyone else.

**Adding a verb:** a handler and a row in `kVerbs` (`include/console.h`), tests in `test_console.cpp`, a row here.
