# DevKit Planner: a daily plan assistant on an ESP32-S3

A small desk device that walks you through your day, one step at a time. It shows the next thing to do on a 16x2 LCD, you answer with three touch pads, and it handles the timers, alarms and prayer times.

```
+----------------+      +----------------+
|Wake up: Shower |      |Focus on work   |
|Y=Done          |      |10 min left     |
+----------------+      +----------------+
```

It does not track what you actually do. It asks, you confirm, and it moves on. If you start late or the power goes out, it picks a sensible point to continue from.

## What it does

- **Guided day:** wake-up routine, relaxation, Pomodoro-style work sessions, meals, gym or library, evening prayers and a sleep routine.
- **Fajr wake alarm:** five 5-minute steps (silent, light, flashing light, rising beeps, music) in any order you like.
- **Prayer times offline:** calculated on the device for your chosen city, with time zone and daylight saving.
- **Flexible day end:** Islamic midnight (default), 00:00, 2 hours before Fajr, or two thirds of the night.
- **MP3 playback** from the internal filesystem, plus a torch through the wake-light relay.
- **PC speaker mode:** the device becomes a USB speaker for your computer, with no driver or script.
- **Settings menu** on the device, and a full serial console.
- **Power saving:** light sleep with the screen off or dimmed, and a clock-only mode.
- **Recovery:** saves progress, has a watchdog, and resumes after a restart.

## Hardware

| Part | Notes |
|---|---|
| ESP32-S3-WROOM-1-N16R8 | 16 MB flash, 8 MB PSRAM |
| HD44780 16x2 LCD | 4-bit interface |
| 3 x TTP223 touch pads | Y, Z and Ctrl |
| 2-channel relay module | Active LOW: amplifier power and wake light |
| Audio amplifier and speaker | AUX input. Use a speaker rated for the amplifier's output |

| Signal | GPIO |
|---|---:|
| LCD RS, EN | 17, 18 |
| LCD D4, D5, D6, D7 | 16, 15, 7, 6 |
| LCD backlight | 5 |
| Pads Y, Z, Ctrl | 12, 13, 14 |
| Audio | 1 |
| Amplifier relay | 2 |
| Wake light relay | 42 |

Recommended audio circuit:

```
GPIO 1 --+--[1k]--+--||1uF||-- AUX signal
         |        |
       [10k]    [10nF]
         |        |
GND -----+--------+----------- AUX ground
```

A noisy DC-DC booster can cause hiss, and a weak one can cause resets when the amplifier starts. Give the amplifier solid power and put a capacitor close to it.

## Quick start

You need [PlatformIO](https://platformio.org/) and a USB cable.

```bash
cd daily_plan_assistant_firmware
cp include/secrets.example.h include/secrets.h   # only if secrets.h is missing
pio run -t upload      # firmware
pio run -t uploadfs    # music file
pio device monitor     # serial console, 115200
```

- Put your Wi-Fi name and password in `include/secrets.h`. **Never publish real credentials.** Without them, you set the clock by hand.
- Put your track at `data/music.mp3` (128 kbit/s, about 5 MB at most is recommended). If it is missing, the alarm beeps instead.
- The default city is Shahr-e Kord, Iran. Change it with `city Berlin, DE` or in the settings menu.
- `uploadfs` replaces the whole filesystem, including your plan file (run `device.py plan push` again). Settings and progress are kept, and generated prayer files are rebuilt.
- Upgrading from a version without the plan file needs `uploadfs` once, because the partition table changed.

## Controls

Pads under the screen, left to right: **Ctrl, Z, Y**.

| Action | Result |
|---|---|
| Y | Yes, done |
| Z | No, back, alternative |
| Ctrl + Z / Ctrl + Y | Undo / redo |
| Hold Ctrl + Z for 5 s | Settings (Ctrl next, Y select, Z back) |
| Hold Ctrl for 5 s | Torch on or off |
| Keep holding Ctrl to 10 s | Torch stays on |
| Locked screen: hold Ctrl, add Z, add Y | Unlock |
| Hold Ctrl, tap Y three times | Clock-only mode |
| Hold Z + Y for 3 s | Always dim |
| Hold all three for 3 s | No sleep |

## Your day is a file

What is in the day (times, activities, steps, screen text) is `daily_plan_assistant_firmware/plan/plan.json`. Edit it and run `tools/device.py plan push`; no rebuild. The [guide](daily_plan_assistant_firmware/plan/README.md) is written so an AI agent can make the change without reading code. The same tool replaces the music.

## PC speaker mode

Unlock, hold Ctrl+Z for 5 s, then **System > PC speaker**. The device restarts and the computer sees a sound card called *Daily Plan Speaker* (choose it as the output device). **The serial port is gone while in this mode.**

To leave, use the same menu item. A press of the reset button or a power cycle also returns to normal mode.

**Spk alarms** (same menu group) decides what happens to your day meanwhile: on (default), alarms ring as usual and interrupt the PC audio; off, the routine is paused. Details are in the [manual](daily_plan_assistant_firmware/README.md#pc-speaker-mode).

## Serial console

Type `help` for everything. Some favourites:

| Command | What it does |
|---|---|
| `day` | Today's plan with every alarm |
| `prayer today` | Today's prayer times |
| `setup` | City, coordinates and calculation method |
| `dayend islamic` | Choose when the day ends |
| `rise 5 30 120` | Morning beeps: start %, end %, seconds |
| `music play` / `music stop` | Test the speaker |
| `selftest` | Check pads, LCD, audio and relays |

## Project layout

```
daily_plan_assistant_firmware/
  src/        firmware
  include/    configuration and headers
  lib/        bundled LiquidCrystal
  data/       files for the device filesystem
  tools/      city table generator
  README.md   detailed manual
daily_plan_assistant_v4_clean.md   original routine specification
```

The routine and its times (for example the 16:05 work cutoff) are personal. Change them in `include/config.h` and the screen texts in `src/`.

## Ideas for later

- A DS3231 clock module, for correct time through power cuts without Wi-Fi.
- All screen texts and button actions in one table, with `main.cpp` split up.

## License and credits

Project code is under the [MIT License](LICENSE). Bundled third-party code keeps its own license:

- [LiquidCrystal](https://github.com/arduino-libraries/LiquidCrystal): LGPL 2.1 or later
- [minimp3](https://github.com/lieff/minimp3): CC0

Any music file is not covered by the MIT License; check that you have the right to share it.
