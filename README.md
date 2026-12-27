# Sporacus

A controller for a mushroom **fruiting box**, on a small ESP32-S3 board. It keeps the air humid and fresh by itself, records
what happened, and is run from your phone.

- **Humidity first:** mists in short pulses, longer the drier it is, then waits and measures again.
- **Fresh air:** runs the fans on a timer, but holds them back while the box is too dry (never for more than 2 hours).
- **Tells you what it is doing and why**, in plain words.
- **Alerts** for an empty water tank, a failed sensor, and a box that is too hot, too cold or too dry: in the app, on the
  board's light and, if you like, on Telegram.
- **Grow diary:** charts, notes, harvests by flush, CSV download and reports of past grows.
- **No account and no cloud.** It keeps working without WiFi and picks up the grow by itself after a power cut.

<p>
<img src="docs/images/status.png" width="230" align="top" alt="Status page: humidity, temperature, what the box is doing and why">
<img src="docs/images/history.png" width="230" align="top" alt="History page: charts and events of a grow">
<img src="docs/images/hardware.png" width="230" align="top" alt="Hardware page: sensor, pins and relay signal">
</p>

> [!WARNING]
> **Early release.** The software is thoroughly tested on a PC and in a simulator, but **has not run on a real board yet**.
> Don't trust it with a grow you care about, and do the first start with the fans and mister unplugged.

# User manual

## 1. What you need

| Part | Notes |
|---|---|
| **Waveshare ESP32-S3-Zero** | The only board supported: the firmware is made for its 4 MB of memory, its pins and its light |
| **DHT11** sensor | The only sensor supported for now. Put it at mushroom height, out of the direct mist and fan stream |
| **2 relays** (a 2-channel relay board) | They must switch reliably with a 3.3 V signal, or go through a level shifter |
| **Fans** | One blowing in, one blowing out on the opposite side. Both on one relay |
| **Ultrasonic mister** | It must start by itself when it gets power. Near the incoming-air fan |
| **USB-C data cable** and a 5 V supply | Some cables only charge |

The box does **not** heat. If you need heat, use a separate mat with its own thermostat.

> [!CAUTION]
> Water and electricity: use low-voltage fans and misters, keep the power supplies, relays and board outside the box and
> above any water, and never switch mains voltage unless you know how to do it safely.

## 2. Wire it up

| ESP32-S3-Zero | Goes to |
|---|---|
| `3V3` | DHT11 `VCC` |
| `GND` | DHT11 `GND` and relay board `GND` |
| `5V` | Relay board `VCC` |
| `GPIO4` | DHT11 `DATA` |
| `GPIO5` | Relay input for the fans |
| `GPIO6` | Relay input for the mister |

These three pins are only suggestions: you tell the box in step 5 which ones you used. It accepts 1, 2, 4 to 18 and 38 to 42.
Some of these may be small solder pads on the board instead of pin holes.

Wire each device's own supply through the relay's `COM` and `NO` (normally open) contacts, so that it is off when the relay
is. **Leave the fans and mister unplugged until step 5 is done.**

## 3. Install the firmware

Nothing to build. You need Chrome or Edge on a computer.

1. Download `sporacus-<version>-install.bin` from the [latest release](https://github.com/Ippo343/sporacus/releases).
2. Hold the board's **BOOT** button while you plug it into the computer, then let go.
3. Open Espressif's [web flasher](https://espressif.github.io/esptool-js/), press **Connect** under *Program* and choose the
   board's port (often "USB JTAG/serial debug unit").
4. Set the flash address to **`0x0`**, choose the file, and press **Program**.
5. When it has finished, press the board's **RESET** button or plug it in again.

<details><summary>With esptool on the command line instead</summary>

```
pip install esptool
esptool --chip esp32s3 write-flash 0x0 sporacus-<version>-install.bin
```

</details>

**Updating later:** the same steps, but with `sporacus-<version>-update.bin` at address **`0x30000`**. Leave *Erase all* unticked.
That keeps everything you saved. The install file instead erases your settings, wiring, WiFi, Telegram and the grow in progress:
unplug the fans and mister first, then do steps 4 and 5 again.

## 4. Connect it to your WiFi

1. On your phone, join the open WiFi network **Sporacus**. The app should open by itself; if not, go to `http://192.168.4.1`.
2. Go to **Settings → WiFi and device**, choose your network and enter its password. It must be a 2.4 GHz network.
3. Put your phone back on your own WiFi and open **`http://sporacus.local`**, or the address the app showed you.

You can also skip this and always use the box's own network. Whenever the box has no WiFi, that network comes back.

## 5. Tell it how it is wired

Until you do this, the box doesn't touch any pin and no grow can start.

1. With **fans and mister unplugged**, open **Settings → Hardware**. Check the sensor and the three pins.
2. Choose whether your relays switch on with a **high** or a **low** signal. Most cheap relay boards use low.
3. Press **Save**. The box restarts. **Both relays must now be off.** If they are on, choose the other signal and save again.
4. On the **Status** page, use **Override** to switch the fans on and off, then the mister. Check that the right relay clicks.
   The mister may wait up to 30 seconds after a restart.
5. Plug in the fans and mister, fill the tank, and try both again.

## 6. Set it up for your mushrooms

The defaults suit a species that likes it **warm and very humid**. Look up yours and change these in **Settings**:

| Setting | Default |
|---|---|
| Target humidity | 90 %, the most a DHT11 can confirm |
| Fresh air | 1 min every 30 min |
| Alerts: colder than / hotter than | 25 °C / 30 °C |
| Cooling, start fans above | 35 °C |

If you grow something that likes it cool, change the two alert temperatures or you will get "too cold" all the time.

## 7. Grow

- **Start a grow** in the app and give it a name. Misting and fans only run by themselves during a grow.
- **Status** shows the readings, what the box is doing, why, and what comes next. **Override** switches the fans or mister by
  hand for a while; then they go back to automatic.
- **Refilled the tank?** After an "empty tank" alert, press **I refilled it** and misting resumes at once.
- Add **notes and harvests** as you go. Several pickings can belong to one flush.
- **Finish this grow** at the end. It is kept as a report. The box first offers you the readings (one every 10 minutes) and events
  as CSV, because they are then cleared. Finer readings are under **History → Download CSV**. The last 10 reports are kept.

*How Sporacus decides*, in the settings, explains every rule with your own numbers.

## 8. Telegram alerts (optional)

1. In Telegram, message **@BotFather**, send `/newbot`, and copy the token it gives you.
2. Paste it under **Settings → Telegram alerts**, press **Save token**, then **Get a code**.
3. Add the bot to your chat or group and send it `/connect` followed by the code.

`/status` answers with what is going on, `/live` posts a message that keeps itself up to date, `/settings` lists the settings
and `/set target 88` changes one. Everybody in that chat may use these.

## 9. What the light means

| Light | Meaning |
|---|---|
| Green, slow | All good |
| Blue / teal, breathing | Misting / fans running |
| White, a short blip | No grow |
| Purple, breathing | The box's own WiFi network is on |
| Amber, double blink | Too hot, too cold or too dry |
| Red, blinking | Empty tank, failed sensor or another fault |

## 10. If something is wrong

| Problem | Try |
|---|---|
| The computer doesn't see the board | Another cable (it must carry data), and hold BOOT while plugging in |
| `sporacus.local` doesn't open | Use the IP address the app showed when it joined your WiFi, or look for *sporacus* in your router |
| "Sensor failed" | Check its three wires, and the pin on the Hardware page (it can only be changed with no grow on). Keep the wire short |
| The relays do the opposite | Unplug the fans and mister, then choose the other signal on the Hardware page (only with no grow on) |
| "Tank probably empty" with a full tank | The mister may be too weak for the box. In the settings, under *Water tank*, lower *Rise that shows the mister works* |
| Anything else | [Open an issue](https://github.com/Ippo343/sporacus/issues). The [USB console](docs/console.md) shows more detail |

## Good to know

- **There is no password.** Anyone on your WiFi, or near the box while its own network is on, can control it,
  and could read a WiFi password or Telegram token while you type it in. Use it only on a
  network you trust and never open it to the internet.
- Your **WiFi password and Telegram token** are never shown again, but they are stored unencrypted on the board. Before
  giving it away, press *Erase Flash* in the web flasher.
- A **DHT11 is accurate to about ±5 %** and can't measure above 90 %. The box then says "above 90 %".
- "Empty tank" is a **guess** from the humidity not rising. There is no water sensor.
- With no power or no WiFi, the box can't warn you.

# For developers

Built with PlatformIO (C++17, Arduino core). [`AGENTS.md`](AGENTS.md) has the build and test commands, [`PLAN.md`](PLAN.md) the
design and its reasons, [`docs/web-api.md`](docs/web-api.md) the web interface. The [simulator](tools/simulator/README.md) runs the
whole app on a PC, without a board.

# License

[MIT](LICENSE). The firmware also contains libraries under the LGPL and Apache licenses: see [THIRD-PARTY.md](THIRD-PARTY.md).
