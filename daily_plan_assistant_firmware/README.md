# Daily Plan Assistant — ESP32-S3 Firmware

## Prayer times, places and your day

**Install:** build and `upload` as usual. No `uploadfs` is needed: the city list is part of the firmware and prayer files are created on the device.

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
| `travel on` / `travel off` | No alarms while travelling (also asked at boot; Y on the travel screen exits) |

- Default place: Shahr-e Kord, method Tehran. Calculated times differ from the 2026 file by at most 1 minute.
- Five years of files (`/gen/YYYY.csv`) are kept; they are rebuilt when missing, outdated, or the place or method changes. If the file system fails, times are calculated directly.
- To use pre-made CSV files again: set `Config::USE_PREMADE_CSV = true`, copy them from `prayer_csv_backup/` to `data/`, then `uploadfs` and `upload`.
- At high latitudes twilight is limited with the angle-based rule. In polar day or night there are no times and the planner offers a manual start.
- Regenerate the city table on a PC with `tools/make_cities.py` (city CSV columns: country,state,county,name,lat,lng).
- The locked screen and clock are described below.
- Saved in flash: today's progress, place, settings and the 10 dates. Undo/redo history stays in RAM.

## Power saving

`powersave on|off` (experimental, **on** by default):

- Light sleep also during work, relax, call, gym and meal timers once the screen is locked. The chip wakes when the timer ends, on a touch, and at least every 60 s.
- Shorter awake time after each timed wake, and a slower loop while the screen is dark.

Sleeping needs `light sleep on` (default). It does not happen while the screen is lit, an alarm sounds, the torch is on, a clock is kept on screen, always-on/always-dim is active, or USB is connected to a computer. Over a long timer the chip's sleep clock may drift by a few seconds.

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
| Hold Ctrl alone 5 s | Torch |

**Clock-only mode** pauses the routine: nothing rings and no step advances. The screen timeout and glance still work, there is no lock, and it ends with Ctrl+Y+Y+Y or a restart. Timers continue where they stopped (relaxation still ends by 16:20).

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
| LCD RS / EN | 17 / 18 | HD44780, 16×2 |
| LCD D4–D7 | 16 / 15 / 7 / 6 | 4-bit interface |
| LCD backlight | 5 | Two direct-GPIO modes only: LOW = ON, HIGH = OFF; no PWM or dim mode |
| LCD contrast | 4 | Unused by firmware; contrast is set by the external resistor network |
| Button Y | 12 | Yes / main action |
| Button Z | 13 | No / alternate / back |
| Button Ctrl | 14 | Modifier; Ctrl+Z undo, Ctrl+Y redo, hold 5 seconds for torch (never while Y or Z is touched) |
| Audio / amplifier AUX | 1 | PWM tone output; amplifier input only |
| Amplifier relay | 2 | Active LOW; enabled before audio and held for 2 seconds after the last tone |
| Wake light relay | 42 | Active LOW |

During normal operation, Y is yes/done/main and Z is no/alternate/back. Ctrl+Z requests undo and Ctrl+Y requests redo; holding Ctrl alone for 5 seconds toggles the light relay as a torch (blocked whenever Y or Z is also touched). Holding Y+Z+Ctrl for 3 seconds toggles no-sleep mode. If a future menu needs tab navigation, Ctrl alone acts as Tab, Y as OK/yes, and Z as Back. The persistent night guard (a development aid) is disabled by default; when enabled it limits audio to 1%.

### Amplifier startup-noise prevention

GPIO 1 is the PWM audio output and may be high-impedance during the ESP32-S3 reset/ROM boot period, before firmware starts. Connect a **10 kΩ pull-down resistor from GPIO 1 (amplifier AUX signal) to GND**, preferably near the amplifier AUX input. This holds the input quiet until firmware takes control. Firmware also drives GPIO 1 LOW as the first action in `setup()`, before the startup delay and peripheral initialization. Keep amplifier and ESP32 grounds common.

## LCD presentation

The display is a physical 16-column × 2-row HD44780. Character size is fixed by the LCD hardware; the firmware cannot enlarge the font while retaining two rows. Instead, routine screens use plain-language wording and clear button hints. Long explanatory wording is retained in the source and can be inspected with the UART `screen` command or mirrored with `verbose on`.

The LCD no longer horizontally scrolls long prompts. Each row is fitted to 16 columns. Timer screens use a short activity title on row 1 and the remaining time on row 2.

## Screen lock, peek, no-sleep and timeout (V4 update)

- **Idle lock**: after the selected screen timeout with no key press, the backlight turns off and the screen locks. Any accepted key press (including undo/redo and plain Y/Z presses) restarts the timeout countdown.
- **Wake pattern**: the lock releases when Ctrl, then Z, then Y are held together.
- **Peek**: disabled. While locked, buttons do not turn the backlight on until the full wake pattern is completed.
- **No-sleep mode**: holding Y + Z + Ctrl together for at least 3 seconds toggles no-sleep mode, in which the backlight never auto-dims and a locked screen is re-lit immediately. The same 3-second chord toggles it off. Each toggle prints a UART message and shows a 4-second LCD notice (`NO-SLEEP ON` / `NO-SLEEP OFF`) that restores the previous screen afterwards. The three-button hold is fully suppressed: its releases never trigger undo/redo, single presses, the wake pattern, or the torch, and the torch can never fire while any other pad is touched, no matter how long the chord is held.
- **Boot timeout picker**: at every boot, after the hardware diagnostic, the screen prompts `SCREEN TIMEOUT` with the current value. Ctrl tabs through 5, 15, 30, 45, 60, 120 seconds, Y selects and saves the value to NVS (`lcd_idle_s`), and Z keeps the saved value and exits. While the picker is open the backlight stays on and the picker owns the buttons.

### ESP32 Light Sleep and power control

- Genuine ESP32-S3 Light Sleep is enabled by default and persisted in NVS as `light_sleep`.
- Light Sleep begins only after the LCD idle lock has turned the active-low backlight off. LCD text remains retained; no LCD contrast or backlight PWM peripheral is initialized.
- Y, Z, or Ctrl wakes the chip. A timer also wakes it at least every 60 seconds and exactly at prayer times, Fajr-30, 16:30 and midnight. The UART console does not wake it.
- Light Sleep is suppressed during alarms, active timers, the startup timeout picker, debug audio/relay tests, flashlight operation, no-sleep mode, or while a button is touched.
- The saved timeout controls startup-picker illumination too. With factory defaults, the picker backlight turns off after 15 seconds of inactivity; if the user selects another timeout, that value is persisted and used on future boots. Any button wakes the picker again.
- UART commands: `light sleep` reports the setting, `light sleep on` enables and saves it, and `light sleep off` disables and saves it. The setting survives reboot and defaults to enabled when no NVS value exists.
- After a button wake it stays awake for 5 seconds.

### Boot without anyone present, and the clock

Every boot question times out, so alarms keep working after a night-time power cut. Without NTP the saved time is only an estimate: confirm or edit it on the clock screen. If nobody confirms it, the device retries NTP every 5 minutes.

### RGB button feedback and LCD power

- The built-in ESP32-S3 RGB LED gives optional feedback while a touch input is held: green for Y, cyan for Z, and light blue for Ctrl. Feedback is disabled by default and persisted in NVS. Optional combo colors are also disabled by default. The new `button_rgb_v2` setting intentionally ignores the older enabled value after upgrade.
- UART commands: `button feedback`, `button feedback on|off`, and `button feedback combo on|off`.
- LCD backlight has two persistent UART-selectable modes: direct GPIO ON/OFF is the default, or the legacy PWM brightness mode. Use `backlight mode direct` or `backlight mode pwm`; the selected mode survives reboot. Contrast remains handled by the external resistor network and never uses PWM.

## Prayer database

The current 2026 CSV is placed directly in `data/prayer2026.csv`. PlatformIO packages files in `data/` into LittleFS root. The firmware scans that root for every `.csv` file and reads `Date`, `Fajr`, `Dhuhr`, and `Maghrib` by header name. All other columns are ignored.

To add a later year, place another CSV directly in `data/`, for example `data/prayer2027.csv`, then run `pio run -t uploadfs`. Do not put yearly CSV files in a nested directory.

The root-level layout is intentional: it avoids the nested-path error observed with the earlier filesystem upload.

## Wi-Fi setup

1. Copy `include/secrets.example.h` to `include/secrets.h`.
2. Enter the Wi-Fi SSID and password in `include/secrets.h`.
3. This checkout intentionally tracks the test-lab `secrets.h` credentials requested for this device. Do not reuse them for personal networks. If `secrets.h` is absent, Wi-Fi is skipped and the firmware offers manual clock setup.

Timezone is Iran Standard Time (UTC+03:30). NTP fallback groups include the Iran pool (0-2.ir.pool.ntp.org), Asia pool (0-2.asia.pool.ntp.org), Google, Cloudflare, Microsoft, Apple, Ubuntu and the global pool. The Iran country pool can be sparse, so the Asia group is an intentional fallback. At boot, Wi-Fi is retried three times per batch; after a failed batch, press Y to retry or Z to continue offline. NTP tries all server groups for three rounds before the same Y/Z choice appears. If no Wi-Fi credentials are configured, network setup is skipped.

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

At every boot, immediately after hardware/preferences initialization and before Wi-Fi/NTP setup, the LCD asks whether to run the hardware diagnostic. Touch Y to run or Z to skip. The question waits for all touch buttons to be released, then requires a fresh touch so a button held during reset cannot silently select an option.

The comprehensive diagnostic checks:

1. TTP223 touch button Y on GPIO 12, Z on GPIO 13, and Ctrl on GPIO 14. Each input must be touched separately and released; simultaneous inputs are rejected and each check has a 15-second timeout. TTP223 OUT is LOW at rest and HIGH while touched, so power each module from 3.3 V and connect its OUT and GND to the ESP32-S3.
2. LCD text across both rows, including digits, lowercase, uppercase, punctuation, and the final character position.
3. LCD contrast PWM at 15%, 30%, 45%, 60%, 75%, 90%, and 100%, then restores the configured 60%.
4. Backlight direct ON/OFF and PWM levels of 15%, 40%, 70%, and 100%, then restores direct ON.
5. The configured DIDIDI audio pattern at the configured frequency and guarded volume.
6. Left relay (three 250 ms flashes), a 500 ms gap, right relay (three 250 ms flashes), then both relays together (two flashes); these are the amplifier and light relays. The relay phase has its own confirmation prompt because it energizes connected loads.

For visual and audible checks, touch Y to mark the result good, Z to mark it failed, or Ctrl (GPIO 14) to skip that manual confirmation. A lack of confirmation is recorded as a failure. The final LCD/UART summary reports passed, failed, and skipped checks. The diagnostic restores normal contrast, backlight, speaker, and relay states before handing control to the daily planner.

The hardware has no feedback sensors for LCD visibility, contrast quality, backlight output, speaker audibility, or relay contact movement. Those checks require visual/audible inspection and user confirmation; the firmware verifies GPIO input and output sequencing, not the physical result.

Other available commands:

| Command | Purpose |
|---|---|
| `lcd HELLO|WORLD` | Display two custom LCD test rows |
| `contrast 40` | Set contrast duty to 40% |
| `backlight mode direct` / `backlight mode pwm` | Select and persist direct or PWM backlight mode |
| `backlight on` / `backlight off` | Turn the backlight on/off using the selected mode |
| `backlight pwm` / `backlight <percent>` | Select PWM output or set PWM brightness |
| `volume 20` | Set speaker/AUX signal amplitude (0–100%) |
| `beep 1000 250 20` | Generate a 1 kHz tone for 250 ms at 20% signal amplitude |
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

GPIO 1 provides a PWM tone output to the amplifier AUX/line input. The default firmware amplitude is 30%; use `volume 0..100` to change it. `beep <hz> <ms>` tests a single tone and `dididi <ms>` repeats four short beeps followed by a short pause. The volume control attenuates the signal entering the amplifier; it cannot guarantee that the downstream speaker stays below its wattage rating because amplifier gain, supply voltage and speaker impedance still determine output power. Start at a low setting. The final wake-up stage currently uses a generated melody; it does not play a recorded audio file because no file player or audio decoder was supplied.

## First-use checklist

1. Verify the LCD text fits and the contrast is readable. At the boot `SCREEN TIMEOUT` prompt, Ctrl tabs 5–120 seconds, Y saves, Z keeps the saved value.
2. Run the boot hardware diagnostic and touch Y (GPIO 12), Z (GPIO 13), and Ctrl (GPIO 14) when prompted.
3. Use `status` and `prayers` to inspect clock and CSV data.
4. Use `beep 1000 250` to verify the amplifier path.
5. Keep real relay loads disconnected during initial diagnostics. Use `relay pulse 300` to confirm the light relay works.
6. Use virtual clock tests before trusting the daily schedule unattended.

The firmware asks at boot whether to run the hardware diagnostic. Audio plays only after the user selects Run. Relay outputs have an additional separate confirmation before they are energized.

The project uses the custom `daily-plan-n16r8` PlatformIO board profile for the stated ESP32-S3-WROOM-1-N16R8 hardware. The factory application partition is 8 MiB and LittleFS occupies the remaining flash. GPIO 42 is used for the right relay, so external JTAG is unavailable while that relay wiring is attached.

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

## LCD wording (V3 update)

The LCD still uses exactly 16 columns × 2 rows, but routine prompts now use plain words rather than internal shorthand. Each prompt identifies the real-world action or question on the first row and explains the required button choice or completion action on the second row. Examples:

| First row | Second row |
|---|---|
| `Tidy your room?` | `Z=Yes Y=No` |
| `Have your plan?` | `Y=Review Z=Make` |
| `Are you at home?` | `Y=Home Z=Outside` |
| `Food ready?` | `Y=Have Z=Cook` |
| `Can you pray?` | `Y=Pray Z=Ghusl` |
| `Pray Dhuhr, Asr` | `D when finished` |
| `Start eating now` | `D = Started` |
| `Focus on work` | `Time left 25:00` |

Timers use understandable activity names (for example `Focus on work`, `Take a break`, `Phone call`, `Do your workout`, and `Read your book`) rather than internal state names. Meal stopwatches show elapsed time against the recommended target. The full original instruction remains available using `screen` and `verbose on`.
