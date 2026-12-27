# Releasing

The ready-made firmware files, so that nobody has to build.

1. Tag the commit: `git tag v0.1.0` (or `v0.1.0-rc.1`), tree clean.
2. From PowerShell: `& "$env:USERPROFILE\.platformio\penv\Scripts\python.exe" tools/release/make_release.py`.
   It builds, writes `dist/` and checks what it wrote; `--dev` allows an untagged tree, for trying it out.
3. Attach everything in `dist/` to the release.

| File | For |
|---|---|
| `sporacus-<version>-install.bin` | a new board, at address `0x0`. **Blanks the settings, WiFi, wiring and grow** |
| `sporacus-<version>-update.bin` | a board that already runs Sporacus, at `0x30000`. Keeps everything saved |
| `licenses.zip` | the licenses of the firmware and of what is in it |
| `SHA256SUMS.txt` | checking the downloads |

Flashing with [esptool](https://docs.espressif.com/projects/esptool/), the board on USB:

```
esptool --chip esp32s3 write-flash 0x0 sporacus-<version>-install.bin
esptool --chip esp32s3 write-flash 0x30000 sporacus-<version>-update.bin
```

A release that changes `partitions/sporacus_4mb.csv` cannot be applied with the update file; say so in its notes.
