# Console: alerts and the status light

The rules are in `include/alerts.h` (when a fault raises and clears, what is queued) and `include/status-light.h`.

| Command | Does |
|---|---|
| `alerts` | the active faults (`since_s` null: on since before the last restart) and the messages queued for Telegram |
| `alerts <fault>` | that fault's banner and queued message as text |
| `alerts test <fault> [1-600 s]` | a test fault (default 60 s): banner, light, history and messages, all marked as a test |
| `alerts test off` | ends it |
| `light` | what the light shows, and the brightness |
| `light <state> [1-30 s]` | shows a state for a while (default 5 s) |
| `light auto` | ends that |

Faults: `sensor`, `tank`, `cold`, `hot`, `dry`, `crashes`, `storage`. Light states: `fault`, `attention`, `ap`,
`misting`, `fans`, `no-grow`, `good`.

Settings: `cold_limit`, `hot_limit`, `dry_limit`, `dry_time` and `light` (percent, in steps of 10; 0 leaves only red and amber, dimly).

`inject` raises faults of its own, `"fake":true`, which show but queue nothing.
