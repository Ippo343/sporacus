# Console: the grow, its diary and harvest reports

See [`console.md`](console.md). Dates are unix times; `-` means "not given" (now, when adding; unchanged, when
editing). Without a clock an entry is stored undated and dated once the clock is known.

| Command | Does |
|---|---|
| `grow start <name>`, `grow on` | starts a grow, now, with an empty diary |
| `grow stop`, `grow off` | abandons it without a report; with diary entries only with `yes` |
| `grow finish [replace] [note]` | finishes it: report, then clearing. `replace` confirms that with 10 reports the oldest goes |
| `grow` | also `finishing`, `stage`, `step` while at it, and `error` if the last finishing was given up |
| `note add <text> [unix]`, `note set <id> <text> [unix]` | a note; `-` as text keeps it |
| `picking add <g> [unix] [flush]`, `picking set <id> <g> [unix] [flush]` | a picking; `-` keeps grams or date |
| `diary [after-id]` | entries as `[id, "note"\|"picking"\|"final", unix, flush, grams, "text"]`, with `next` and `end` |
| `diary delete <id>` | removes an entry |
| `flushes` | `[flush, grams, days since the start or previous flush]`, `total_g` and the `suggested` flush |
| `report [list [after]]` | `[n, "name", start, end, grams]`, oldest first |
| `report read <n> [row offset]` | a chunk of the report as CSV, with the `row` and `offset` to continue from and `end` |
| `report delete <n> yes` | deletes one |

A change (`note`, `picking`, `delete`) is queued and written when the sensor is next quiet; `diary` shows `busy`
until then, and `failed` if it could not be written. One at a time.

## Limits

- A note is up to 240 bytes of UTF-8 (the console types ASCII only, and its lines are shorter). 100 notes with
  8 KB of text together, 128 pickings, flushes 1 to 99: a full diary always fits in a report.
- The diary area is only ever appended to, so edits and deletions use it up (roughly 300 edits of a short note on
  top of a full diary). It then refuses new and changed entries, keeping room for deletions and the final note.

## Flushes

A new picking joins the flush of the latest one, or starts the next when it is more than 5 days after it. A flush
number given with the picking wins.

## Finishing

Misting and fans stop at once. The report is written and read back, and only then are the readings, events and
diary cleared and the grow ended; a power cut resumes where it was. If the report cannot be written, finishing is
given up and the grow (with misting and fans) goes on. So it is after 5 minutes without a history (flash layout,
memory); if the report is already written and that is saved, the grow ends instead, readings and events not yet cleared stay,
and the diary is emptied once there is a history again. Settings, WiFi and Telegram stay.

## Reports

The last 10, in 11 slots of 16 KB, so the oldest is removed only once the new one is safe. Daily lines are 24 h
from the grow's start; time whose day is unknown is one `undated` line. Past 100 days neighbouring lines merge.
They are summed from the 10-minute tier, so the last unfinished 10 minutes are missing, a grow longer than about
6 months loses its first days, and faults and setting changes go back only as far as the event log (60 busy days).

### Format 1

Little endian. A slot's 32-byte header, written last: `SREP`, version 1, 3 zeros, number (u32), body length (u32),
body CRC-16, zeros, header CRC-16. The body is described in `include/report.h`.

### CSV

Sections, each with a heading row, the first column naming the row: `grow`, `started`, `ended`, `final note`,
`total grams`, `flush`, `picking`, `note`, `days` (`day`, `undated`, `total`), `setting`, `change`, `fault`. Dates are
UTC. Text is quoted; one starting with `= + - @`, a tab or a return gets a leading apostrophe.
