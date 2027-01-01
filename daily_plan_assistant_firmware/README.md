# Daily Plan Assistant — ESP32-S3 Firmware

## Prayer times, places and your day

**Install:** build and `upload` as usual. The city list is part of the firmware and prayer files are created on the device.

**Coming from a version without the plan file:** run `upload` and then `uploadfs` once. The partition table changed, so the filesystem starts empty and needs the music again. Settings and progress are kept.

Open the serial monitor (115200). If the screen is locked and nothing answers, keep USB connected to the computer and press a pad once.

| Command | What it does |
|---|---|
| `setup` | Menu: city, coordinates, method, Asr school, minute adjustments, travel |
| `city Berlin, DE` / `location 50.11 8.68` | Choose your place (time zone and daylight saving follow automatically) |
| `prayer 2027-03-21` / `prayer today` | All times for one date |
| `prayer send 2027` | Print the whole year as plain CSV, to copy from the terminal |
| `prayer files` / `prayer generate` | List / rebuild the yearly files |
| `prayer delete old` / `prayer delete generated` | Remove CSV files |
| `day` / `day 2027-01-05` | The day step by step, with every alarm |
| `times shower 15 25` | Your expected step length, used only by `day` |
| `days` | Last 10 dates the device was used |
| `travel on` / `travel off` | No alarms while travelling (also in Settings; Y on the travel screen exits) |

- Default place: Shahr-e Kord, method Tehran. Calculated times differ from the 2026 file by at most 1 minute.
- Five years of files (`/gen/YYYY.csv`) are kept; they are rebuilt when missing, outdated, or the place or method changes. If the file system fails, times are calculated directly.
- To use pre-made CSV files again: set `Config::USE_PREMADE_CSV = true`, copy them from `prayer_csv_backup/` to `data/`, then `uploadfs` and `upload`.
- At high latitudes twilight is limited with the angle-based rule. In polar day or night there are no times and the planner offers a manual start.
- Regenerate the city table on a PC with `tools/make_cities.py` (city CSV columns: country,state,county,name,lat,lng).
- The locked screen and clock are described below.
- Saved in flash: today's progress, place, settings and the 10 dates. Undo/redo history stays in RAM.

## Daily plan file

Times, durations, activities per weekday, extra steps and screen texts are in one JSON file that you send over USB, without rebuilding: see [plan/README.md](plan/README.md). It is kept as `/plan.json` on the device. The firmware holds a factory copy, used when the file is missing or invalid.

| Serial command | Does |
|---|---|
| `plan` | Which plan is active, and why a file was rejected |
| `plan get`, `plan factory` | Print the device's plan, or the built-in one |
| `plan reset` | Restore the built-in plan (also Settings > System > Reset plan) |
| `plan put`, `music put` | Used by `tools/device.py` to send files |
| `music info` | Size of the music and free space |

Times in the rest of this manual (16:05, 16:30, gym days and so on) are the defaults.

## Power saving

`powersave on|off` (experimental, **on** by default):

- Light sleep also during work, relax, call, gym and meal timers once the screen is locked. The chip wakes when the timer ends, on a touch, and at least every 60 s.
- Shorter awake time after each timed wake, and a slower loop while the screen is dark.

Sleeping needs `light sleep on` (default). It happens with the screen off, and also with a lit screen in always-dim and in the clock-only *dim* and *on* modes (5 s after the last touch). It does not happen while an alarm sounds, music plays, the torch is on, the Settings menu is open, no-sleep is on, or USB is connected to a computer.

`sleep debug on` reports `entering` / `woke` on the USB console and on UART0 (the board's UART port, 115200), and lets the chip sleep while USB is connected. It turns off after 30 minutes or a restart. USB disconnects during sleep, so use `sleep log` afterwards to see what happened. `powersave` shows the share of time asleep.

## Lock screen and clock

Pads under the screen, left to right: **Ctrl, Z, Y**. While locked, held pads are shown as filled circles.

| On the locked screen | Result |
|---|---|
| Hold Ctrl, add Z, add Y (keep all down) | Unlock |
| Tap any pad | 20 % glance for 5 s, showing the current task |
| During a glance: tap Y / Z / Ctrl | Big clock / unlock help / current task (5 s again) |
| Hold Ctrl, tap Y once | Clock stays until the next event (only when nothing is being asked). Repeat to release |
| Hold Ctrl, tap Y three times | Clock-only mode on or off |
| Hold Ctrl alone 5 s | Torch on or off (auto-off after 10 min) |
| Keep holding Ctrl to 10 s | Torch stays on until you switch it off (5 s hold again) |

**Clock-only mode** pauses the routine: nothing rings and no step advances. The screen can be dim (default), fully on, or off. It ends with Ctrl+Y+Y+Y, a restart, or (optional, default off) by itself 30 minutes before Fajr.

Unlocked or in clock-only mode: hold **Z+Y** 3 s for always dim, or **all three** 3 s for always on.

`clock big off` replaces the big digits with a plain clock.

Firmware for the V4 Daily Plan Assistant on an ESP32-S3-WROOM-1-N16R8 board.

## Agent workflow notes

- Work from `daily_plan_assistant_firmware/` and inspect `src/main.cpp` plus `include/config.h` before editing.
- Use `pio run` for a fast compile check; do not commit `.pio/` build output.
- Keep hardware pin definitions, persistent Preferences keys, UART commands, and README behavior notes synchronized.
- Prefer small changes in the existing state machine and button/display helpers instead of adding parallel subsystems.
- After firmware changes, run `git diff --check`, then flash with `pio upload` and automatic port detection when the device is connected.

## Hardware configuration

| Function | GPIO | Configuration |
|---|---:|---|
| LCD RS / EN | 17 / 18 | HD44780, 16x2 |
| LCD D4-D7 | 16 / 15 / 7 / 6 | 4-bit interface |
| LCD backlight | 5 | Active LOW. Direct on at 100 %; 36 kHz 8-bit PWM (RC_FAST clock) for dimming |
| LCD contrast | 4 | Unused; set by the external resistor |
| Button Y / Z / Ctrl | 12 / 13 / 14 | TTP223, HIGH while touched |
| Audio to amplifier AUX | 1 | LEDC tones, PDM for music and PC audio |
| Amplifier relay | 2 | Active LOW; on before audio; cut at once when audio is stopped |
| Wake light relay | 42 | Active LOW |

During normal operation, Y is yes/done/main and Z is no/alternate/back. Ctrl+Z requests undo and Ctrl+Y requests redo; holding Ctrl alone for 5 seconds toggles the light relay as a torch (blocked whenever Y or Z is also touched). Holding Y+Z+Ctrl for 3 seconds toggles no-sleep mode. If a future menu needs tab navigation, Ctrl alone acts as Tab, Y as OK/yes, and Z as Back. The persistent night guard (a development aid) is disabled by default; when enabled it limits audio to 1%.

### Amplifier startup-noise prevention

GPIO 1 is the PWM audio output and may be high-impedance during the ESP32-S3 reset/ROM boot period, before firmware starts. Connect a **10 kΩ pull-down resistor from GPIO 1 (amplifier AUX signal) to GND**, preferably near the amplifier AUX input. This holds the input quiet until firmware takes control. Firmware also drives GPIO 1 LOW as the first action in `setup()`, before the startup delay and peripheral initialization. Keep amplifier and ESP32 grounds common.

## LCD presentation

The display is a physical 16-column × 2-row HD44780. Character size is fixed by the LCD hardware; the firmware cannot enlarge the font while retaining two rows. Instead, routine screens use plain-language wording and clear button hints. Long explanatory wording is retained in the source and can be inspected with the UART `screen` command or mirrored with `verbose on`.

Each time the backlight comes on after being off, the LCD is initialised again and its text rewritten, which clears random characters caused by interference. If the screen is garbled while lit, let it go dark and touch a pad. It does not happen in modes that keep the backlight on (no sleep, always dim, clock-only dim or on).

The LCD no longer horizontally scrolls long prompts. Each row is fitted to 16 columns. Timer screens use a short activity title on row 1 and the remaining time on row 2.

## PC speaker mode

The device appears to the computer as a USB sound card (USB Audio Class 1, 48 kHz, 16-bit), so Linux needs no driver or script. Use the same USB socket as for the serial console.

| Mode | What the computer sees |
|---|---|
| Normal | Serial port |
| Clock-only | Serial port |
| PC speaker | USB sound card *Daily Plan Speaker*, no serial port |

**Enter and leave:** Settings > System > **PC speaker**. Each way restarts the device. The clock and the running step are handed over in RAM that survives the restart, so there is no "resume your day?" question. Undo/redo history does not survive. A power cycle, crash, watchdog or the reset button always starts in normal mode. Test mode (a simulated clock) must be ended with `debug reboot` first.

**Spk alarms** (Settings > System, or `speaker alarms on/off` over UART; saved, default on):

| | In speaker mode | After leaving |
|---|---|---|
| On | Routine and alarms run. Questions appear and are answered as usual. Alarms and device sounds interrupt the PC audio | Everything carries on |
| Off | Routine paused, nothing rings, the pads answer nothing | A paused Pomodoro work session starts again in full (or the day moves on if it no longer fits before the work cutoff). Other timers continue with the time they had left |

Changing the setting while in speaker mode follows the same rules.

**Sound:** the PC sends stereo and the device mixes it to mono. The PC's volume and mute work. The device's **Volume** setting (default 30 %) is the loudest the PC can get, and the night guard limits it to 1 % as usual. The amplifier relay switches on when sound arrives and off after 5 s of silence or mute, so the first fraction of a second after a pause is lost. Very short notification sounds may therefore be clipped or missed.

**Screen:** while a question or timer is shown, row 1 alternates with `PC spk: playing`, `quiet`, `muted` or `no PC`. A ringing alarm is shown alone. With alarms off the screen says `PC speaker mode` and whether audio is playing. The screen still locks as usual, so unlock before opening the menu.

Clock-only mode cannot be started in speaker mode, and entering speaker mode ends it. Light sleep is off, the CPU runs at 160 MHz, and the yearly prayer files are not rebuilt until you leave.

**Upload while in speaker mode:** there is no serial port, so tap the reset button first (normal mode returns) and upload as usual. If that does not work: hold **BOOT**, tap **RESET**, release BOOT, upload, then tap RESET.

**How the USB switch works:** the build keeps `ARDUINO_USB_MODE=1` (serial over USB Serial/JTAG). Speaker mode starts TinyUSB, which moves the single USB PHY to USB-OTG. That choice survives a software restart or crash, so `routeUsbToSerialPort()` in `src/speaker.inc` moves it back at every normal start. Keep that call first in `setup()`.

## Settings menu

Unlock, then hold **Ctrl+Z for 5 s** (a shorter Ctrl+Z is still undo). **Ctrl** = next, **Y** = select, **Z** = back. It closes after 30 s, or at once when an alarm starts. In the date editor, holding Ctrl repeats.

| Group | Items | UART |
|---|---|---|
| Screen | Timeout, brightness, big clock, always dim, button LED | `timeout`, `brightness`, `clock big on/off`, `dim on/off`, `button feedback on/off` |
| Clock | Date and time, sync now, city | `time set YYYY-MM-DD HH:MM`, `sync now`, `city <name>` |
| Clock only | Start, screen mode, auto end | `clockonly on/off`, `clockmode dim/on/off`, `clockauto on/off` |
| Alarms | Volume, wake order, reset order, music test, night guard | `volume`, `wake order ...`, `wake order reset`, `music play/stop`, `night guard on/off` |
| Soft audio | Alarm rise, rise from, rise to, rise time, soft start | `rise on/off`, `rise <min> <max> <seconds>`, `softstart on/off` |
| Day | Day ends, travel mode | `dayend islamic/00:00/fajr-2h/two-thirds`, `travel on/off` |
| System | PC speaker, speaker alarms, self test, light sleep, power save, WiFi | `speaker alarms on/off`, `selftest`, `light sleep on/off`, `powersave on/off`, `wifi shutdown on/off` |

The city item lists common cities; any other city is chosen with `city` over UART.

## Alarms

The Fajr alarm has five 5-minute steps: silent, light (steady), flash (1 s on / 1 s off), dididi, music. The order can be changed. Escalation only adds: flashing stays on, and a sound stays until another replaces it. A restart between Fajr and Fajr+25 min rings at the matching step if the day has not been started (the clock must be known).

Work, relax, call and gym alarms ring for 5 minutes, then stop and stay on the same question.

**Alarm rise** (default on) makes the morning dididi climb from 5 % to 30 % over 120 s; all three values are settable. When on, these replace the normal volume for dididi.

**Soft start** (default on) slides GPIO 1 between 0 V and 1.65 V over 0.5 s before and after music. Beeps are unaffected.

## When the day ends

Default: Islamic midnight (halfway from sunset to the next Fajr). Also 00:00, Fajr-2h, or two thirds of the night. If the time passes during the sleep routine, the day is kept until the routine ends, Fajr is under 1 hour away, or the routine has lasted over 1 hour.

## Music and the filesystem

Replace the track over USB, without a build (MP3, **6 MB** at most):

```bash
~/.platformio/penv/bin/python tools/device.py music push song.mp3
```

The new file goes to a temporary file first. It replaces the old one only after its size and CRC32 match, it reads back correctly from flash and it starts with valid MP3 frames; otherwise the old music stays. A few minutes is normal for a large file. Buttons do not respond during the transfer, and it is refused while an alarm rings.

The file partition is 12.4 MB and holds the music, the plan and the generated prayer files. To send the repository's `data/music.mp3` with a build instead (this **replaces the whole filesystem**, including your plan):

```bash
pio run -t uploadfs
```

This replaces the whole LittleFS partition. Settings and progress are in NVS and stay. The generated prayer files are rebuilt automatically. If you use pre-made CSV files, keep them in `data/` so they are uploaded again.

Playback is mono PDM on GPIO 1. Between GPIO 1 and the amplifier input fit: a 1 kOhm series resistor, 10 nF from the far side of it to GND (low-pass about 16 kHz), then 1 uF in series to the AUX input. Keep the 10 kOhm pull-down on GPIO 1. If the file is missing or cannot be decoded, the alarm uses dididi.

## Reliability

The amplifier is powered off before audio stops, to avoid a thump and current spike. `music` over UART shows why the board last restarted.

A watchdog restarts the device after a 30 s freeze. It comes back like after a power cut ("resume your day?"). Unconfirmed time is retried 3 times (after 5, 15 and 30 min); a confirmed clock is synced once each night between 01:00 and 04:00.

## Wi-Fi setup

1. Copy `include/secrets.example.h` to `include/secrets.h`.
2. Enter the Wi-Fi SSID and password in `include/secrets.h`.
3. This checkout intentionally tracks the test-lab `secrets.h` credentials requested for this device. Do not reuse them for personal networks. If `secrets.h` is absent, Wi-Fi is skipped and the firmware offers manual clock setup.

The time zone follows the chosen city (default Shahr-e Kord, UTC+03:30). NTP fallback groups include the Iran pool (0-2.ir.pool.ntp.org), Asia pool (0-2.asia.pool.ntp.org), Google, Cloudflare, Microsoft, Apple, Ubuntu and the global pool. The Iran country pool can be sparse, so the Asia group is an intentional fallback. At boot, Wi-Fi is retried three times per batch; after a failed batch, press Y to retry or Z to continue offline. NTP tries all server groups for three rounds before the same Y/Z choice appears. If no Wi-Fi credentials are configured, network setup is skipped.

## Build and upload on Ubuntu

From the project directory:

```bash
pio run
pio run -t upload
pio run -t uploadfs
pio device monitor -b 115200
```

The custom 16 MB partition table labels the LittleFS partition `spiffs`. This label is required by the Arduino-ESP32 LittleFS default mount lookup; the filesystem itself remains LittleFS. The PlatformIO configuration declares 16 MB flash and 8 MB OPI PSRAM for the N16R8 module.

## UART debug console

Open the serial monitor at **115200 baud**. Enter one command per line. The console is non-blocking and does not use a blocking serial read in the application loop.

### Routine and state inspection

| Command | Purpose |
|---|---|
| `help` | Show all commands |
| `buttons` | Explain Y/Z/Ctrl meanings, gestures and history controls |
| `status` | Current state, location, progress flags, counters, memory and debug mode |
| `clock` | Show local date/time, clock source and speed |
| `prayers` | Show today's Fajr, Dhuhr and Maghrib times, plus arrived/done state |
| `screen` | Print the full unshortened text currently assigned to the LCD |
| `verbose on` / `verbose off` | Mirror each full LCD message to UART |
| `csv reload` | Reload all CSV files from LittleFS root |

### Time-travel testing

The debug clock is virtual, RAM-only, and never written to NVS or the system clock.

| Command | Purpose |
|---|---|
| `clock set 2026-01-01 05:00:00` | Set a simulated local date and time |
| `clock advance 15` | Advance simulated time by 15 minutes |
| `test start` | Clear the RAM-only test day and show the start screen at the current simulated time |
| `speed 1` | Normal speed |
| `speed 2`, `5`, `10`, `30`, `60`, `300` | Accelerate virtual time and application countdowns |
| `clock real` | Leave simulation and return to the ESP32 system/NTP clock at 1×; test state stays volatile |
| `debug reboot` | Discard RAM-only test state and reboot to the last real NVS progress |
| `next` | Finish the active countdown, advance a wake-up stage, acknowledge an active alarm, or jump to the next supported clock gate |
| `button Y` / `button Z` | Inject a simulated button press into the same handler used by the physical buttons |

Example test session (Flow A):

```text
clock set 2026-01-01 05:00:00
test start
prayers
button Y
status
```

For Flow B or C, set the simulated clock to `16:25:00` or `19:00:00`, run `test start`, then `button Y`. To test the Fajr wake alarm, set the clock to one minute before Fajr, run `test start`, then `next`.

`speed 60` means one simulated minute passes in approximately one real second. It accelerates both the virtual clock and countdown timers. The 0.5-second relay blink and short user-interface debounce remain real-time.

`next` advances timers and known clock gates; ordinary yes/no prompts should be answered with `button Z` or `button Y`. On a meal stopwatch, `next` simulates Y to finish the manual meal step.

### Hardware diagnostics

Run **Settings > System > Self test** (or `selftest`). It checks the three pads, LCD, backlight, audio and, after its own confirmation, the relays.

Other available commands:

| Command | Purpose |
|---|---|
| `lcd HELLO|WORLD` | Display two custom LCD test rows |
| `contrast 40` | Set contrast duty to 40% |
| `backlight mode direct` / `backlight mode pwm` | Select and persist direct or PWM backlight mode |
| `backlight on` / `backlight off` | Turn the backlight on/off using the selected mode |
| `brightness <5..100>` | Set and save the brightness |
| `volume 30` | Set speaker/AUX signal amplitude (0–100%) |
| `beep 1000 250 30` | Generate a 1 kHz tone for 250 ms at 30% signal amplitude |
| `dididi` | Play the configured DIDIDI pattern |
| `stop` | Stop a running debug audio test |
| `freq` / `duty` / `pwm` / `on` / `off` | Legacy contrast PWM commands retained but inactive; contrast is external |
| `ts 0.5 1000` | Legacy speaker-test syntax at the current volume |
| `relay pulse 300` | Pulse the light relay for 300 ms |
| `tr 300` | Legacy relay-test alias; pulses the light relay |

Safety notes:

- `beep`, `dididi` and `ts` are refused while an application alarm/audio pattern or another debug audio test is active.
- `volume` changes the PWM signal amplitude sent to the amplifier AUX input; it is not a hardware power limiter. Keep amplifier gain low and verify the actual speaker level.
- `relay pulse` and `tr` are allowed only on the sleep or start screen, with application outputs idle. The boot diagnostic separately asks before testing relays and then activates each output individually.
- Debug clock, speed, UART button presses and the temporary screen test are not persisted.


## Audio notes

The default volume is 30 % and is now saved. It attenuates the signal only; keep the amplifier gain low. `beep`, `dididi` and `ts` are refused while an alarm sounds.

## Validation

The firmware builds with the PlatformIO ESP32-S3 toolchain and has been flashed successfully to the connected board with `pio run -t upload`. Verify the three button inputs, LCD text/contrast, backlight polarity, audio attenuation, relay behavior, Wi-Fi retry prompts and NTP synchronization on the physical hardware.

## LCD text layout

The physical display is a fixed 16-column by 2-row HD44780. Character size cannot be enlarged through software on this module, so routine prompts are converted to short two-row labels rather than horizontally scrolled. Each row is constrained to 16 characters. The full original wording remains available through `screen` or `verbose on` in UART. Meal stopwatches show elapsed/recommended time (for example `12m/25m`), countdowns show whole minutes left, and call breaks show both the remaining time and the Y-to-end action. When the backlight is dark, all buttons are consumed by the lock screen until the Ctrl, +Z, +Y hold is made (see "Screen lock, peek, no-sleep and timeout").

## Safe simulation session

The first command that changes simulated time, speed, or routine state enters a RAM-only UART test session. During that session, routine checkpoints are **not written to NVS**, and the real saved timestamp is not replaced by a simulated timestamp. This prevents test runs from corrupting the real day's saved progress. `clock real` returns to the real system clock but keeps the current test progress volatile. Use `debug reboot` (or physically reset the board) to discard the simulated session and reload the last real saved state from NVS.

## UART terminal editing (V3 update)

The serial console now behaves like a small interactive terminal at 115200 baud:

- Characters are echoed immediately as they are typed.
- Backspace deletes the last character.
- **Arrow Up** recalls the previous command; repeated presses move further back through the last 10 commands.
- **Arrow Down** moves forward through history and restores the draft that was being typed.
- **Arrow Left / Right** moves the cursor within the current line. Typing inserts at the cursor instead of always appending.
- Enter executes the command and displays a new `> ` prompt.
- `Ctrl+U` clears the current input line.

Command history is held in RAM and is cleared on reset. The line editor recognizes ANSI/VT100 arrow-key sequences (CSI and SS3 forms). Use a terminal monitor that forwards those sequences, such as PlatformIO Device Monitor.

The `buttons` command prints the global button rules. Y means yes/done/continue and Z means no/alternate/back. The food question follows that same rule: Y means food is already available; Z means cooking is required.

## LCD wording

Buttons are always labelled Y and Z. Countdowns show whole minutes left.

Timers use understandable activity names (for example `Focus on work`, `Take a break`, `Phone call`, `Do your workout`, and `Read your book`) rather than internal state names. Meal stopwatches show elapsed time against the recommended target. The full original instruction remains available using `screen` and `verbose on`.

## Later

Add a DS3231 clock module for correct time through power cuts without Wi-Fi.
