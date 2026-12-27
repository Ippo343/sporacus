# Simulator

The firmware's real controller and OutputGuard against a model of the box, on a virtual clock.
The model's constants (`include/box-model.h`, `include/sim-sensor.h`) are **guesses**: use it to
check the rules and compare settings, not to predict a real box.

```
mkdir .pio   # if it is not there
g++ -std=c++17 -O2 -Wall -Wextra -Werror -static -I include tools/simulator/simulate.cpp -o .pio/simulate.exe
.pio\simulate.exe                          # lists the scenarios
.pio\simulate.exe dry 7 .pio\dry.csv 1     # scenario, days, CSV (a row every 10 s), seed
```

It prints a summary. The same scenarios are tested in `test/test_native_suite/test_simulator.cpp`.
The test scenarios also cut the power (`Simulation::powerCut`): the board then starts from what it had saved.

## The long random run

`soak.cpp` runs the whole box through random faults and power cuts and checks its invariants (`test/support/soak.h`):
`g++ -std=c++17 -O2 -Wno-stringop-truncation -static -I include -I test/support tools/simulator/soak.cpp -o .pio/soak.exe`, then `.pio\soak.exe <first seed> <days> <seeds>`.

## The app's development server

`web-sim.cpp` puts the same core behind [`docs/web-api.md`](../../docs/web-api.md), on `127.0.0.1`
only (needs g++ and Python, nothing to install):

```
python tools/simulator/web-server.py [scenario] [--speed 60] [--port 8080] [--static <web folder>] [--new-box]
```

The box's [wiring](../../docs/console.md#wiring) is set. `--new-box` starts without one, as after flashing: nothing
runs and no grow can start until `wiring_set`, on the app's Hardware page. `POST /sim/set` with
`{"wiring":"damaged"}` spoils the saved wiring and restarts the box.

| Scenario | What it shows |
|---|---|
| `normal` | a grow of 30 h with diary entries |
| `dry` | a very dry room |
| `tank` | the water tank is empty |
| `dead-sensor` | the sensor has failed |
| `no-grow` | nothing growing |
| `reports` | two finished grows, then a new one |
| `wifi-setup` | nothing saved: access point, no clock. The password `wrong-password` is refused |

A second tab, `http://127.0.0.1:8080/sim`, is the simulated box's control page: set the sensor by hand (or let
it freeze, read too high or die), empty the tank, change the room, the speed or the WiFi, and cut the power. It
is part of this server only.

Telegram answers by itself: any well-formed token, and `/connect` arrives 5 s after asking for a
code. Times are now; the box's history ends at start-up.

With `--telegram` it is real: paste a bot token into the app's Settings, get a code and send `/connect <code>` in
the chat. Messages go to `api.telegram.org`; the token stays in memory only, so paste it again after a restart of
the server. Telegram runs on the real clock and the speed is at most 60x.
