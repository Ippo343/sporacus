# Console: network and clock

Put a value with spaces in double quotes. A password is never repeated by the board, but `pio device monitor` shows
what you type (`monitor_echo`), so mind who is watching.

| Command | Does |
|---|---|
| `wifi` | state (`connected`, `connecting`, `offline`), access point, network, address, signal, seconds to the next try, whether tries are held, saved networks and why each last failed |
| `wifi add <ssid> [password]` | saves a network (no password: open) and, if not connected, tries it at once; up to 5, the oldest drops out. WPA2 or newer, or open |
| `wifi remove <ssid>` | forgets one; a connection to it stays until lost |
| `wifi scan`, then `wifi scan results` | what is in range, strongest first; `found` is `null` while scanning |
| `wifi portal` | as if the setup page had just been used |
| `wifi loss <1-86400 s>`, `wifi loss off` | pretends the WiFi is gone, for tests; after it, the next scheduled try reconnects |
| `name [new]` | the device's name, up to 32 bytes; also the access point's name and `<name>.local` |
| `time`, `time set <unix>` | the clock and where it has it from; `set` is what a phone will do |
| `timezone [zone]` | an IANA name from `include/tz-table.h`, such as `Europe/Berlin` |

## How it behaves

- **Tries:** without a connection, the saved networks at once, then every minute for 10 minutes, then every 5 minutes.
  A try goes through them in turn, the last one joined first, 15 s each at most.
- **Access point:** open, named after the device. Up with nothing saved, after a first try that failed at start, and a
  minute after losing the connection; down only when connected. Every address a phone asks for there is the board's.
  While the setup page is in use, tries wait until it has been left alone for 5 minutes.
- **Clock:** unknown until NTP or a phone gives it. Once NTP has, a phone is ignored until the restart. A newer time
  replaces the old, forwards or back; control never uses it. After a crash or `reboot` it is kept if the chip's clock
  provably ran on (a checked note in RTC memory, at most 60 s old), else unknown; after a power cut always unknown.
- **Local time** needs a zone: until one is chosen, `local` is `null` and `explain` says "in 2 min", not "at 14:25".
- Networks, name and zone are saved within a few seconds, between two sensor reads.
