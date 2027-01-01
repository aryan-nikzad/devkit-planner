# The daily plan file

**AI agents: to change what is in the day (times, activities, durations, steps, screen text), edit only `plan/plan.json` using this page. You do not need to read `src/`.**

| File | What it is |
|---|---|
| `plan/plan.json` | The owner's plan. Edit this one |
| `plan/default_plan.json` | Factory default, built into the firmware. Leave it alone |
| `/plan.json` on the device | The plan in use |

## Apply a change (no rebuild, no upload)

The device may hold a newer plan than your copy, so pull first (the old copy is kept as `plan.json.bak`):

```bash
cd daily_plan_assistant_firmware
PY=~/.platformio/penv/bin/python    # has pyserial
$PY tools/device.py plan pull
# edit plan/plan.json
$PY tools/device.py plan check      # works without the device
$PY tools/device.py plan push
```

Close the serial monitor first. The device checks the whole file and keeps the old plan if anything is wrong. A new plan is used at once; running timers keep their length.

**Undo everything:** `device.py plan reset`, or on the device Settings > System > Reset plan (press Y twice).

## How a day runs

Start → shower → dress → Fajr → *morning list* → grass and relaxation → home → tidy room → life plan → *before_work list* → work sessions → prepare → gate → call → activity sessions → home → *evening list* → prayer → dinner → *bedtime list*.

Due prayers and lunch are fitted in between steps by the firmware. This order is code.

## `times`

Each is `"HH:MM"`, or an anchor with an optional offset: `fajr`, `sunrise`, `dhuhr`, `asr`, `maghrib`, `isha`, `wake`.
Examples: `"06:30"`, `"fajr-1h"`, `"fajr+15"`, `"maghrib-1h30m"`, `"wake-0:45"` (offset at most 12 h).

| Key | Default | Meaning |
|---|---|---|
| `wake` | `fajr` | Wake-up alarm (before 12:00; later values are cut to 12:00). Cannot use `wake` |
| `start_from` | `wake-30` | "Y = Start day" appears from here |
| `work_end` | `16:05` | No work session or lunch may run past this |
| `relax_end` | `16:20` | Latest end of morning relaxation |
| `afternoon` | `16:20` | A restart after this goes straight to preparing to go out |
| `gate` | `16:30` | Call and activity open |
| `evening` | `18:30` | A restart after this goes to the evening steps |

Prayer steps always follow the real prayer times. If `wake` is not Fajr, also edit the screens `sleeping` and `start_soon`, which say "Fajr".

## `minutes` and `blocks`

`minutes` (1-600): `relax`, `work`, `session` (one activity session), `short_break`, `long_break`, `long_break_every` (a count of sessions), `meal` (recommended), `call`, `call_break`, `home_trip` (come home after relaxing only if there is this much time before `work_end`).

`blocks` (true/false) switches parts off: `shower`, `relax` (the whole morning outing), `organize`, `masterplan`, `work`, `lunch`, `call`, `dinner`.

`call`: `who` (up to 5 characters, shown as `{who}`), `limit` (calls per day, 1-9).

## `activities` and `week`

`week` picks one activity id for each of `sun mon tue wed thu fri sat` (all seven).
An activity needs `id` (1-11) and `name` (1-10). `sport: true` adds the gym-clothes questions.
Screens are optional and are made from the name when missing: `wear`, `ask_clothes`, `change`, `go`, `enter`, `doing` (timer title), `done`.

**Example, fishing instead of gym:** add this to `activities`, then set the gym days in `week` to `"fishing"`. Keep `gym` in the list to switch back later.

```json
{ "id": "fishing", "name": "FISHING", "go": ["Go to the lake", "Y on arrival"] }
```

When you give `activities`, give `week` too.

## `lists`: your own steps

`morning`, `before_work`, `evening`, `bedtime`; at most 16 steps each. Each step shows two rows until Y is pressed.

```json
{ "text": ["Take vitamins", "Y when finished"], "name": "Vitamins", "days": ["mon", "thu"] }
```

`name` (16) is shown after a power cut. `days` is optional (default: every day).

## `screens`

The two LCD rows of each built-in step, and optionally a short name: `"shower": ["Take a shower", "Y when finished", "Shower"]`. Keys are those in `default_plan.json`; new keys are rejected.

- At most 16 plain ASCII characters per row (the LCD cannot show Persian or accented letters). A row with a `{...}` may be 24 in the file and is cut at 16 on screen.
- Placeholders work only where the default uses them: `{min} {left} {now} {gate} {progress} {next} {who} {wear}`.
- Changing a row changes the text, not what the buttons do. Keep `Y=... Z=...` true to the step.

## Other rules

- `"version": 1` is required. Keys starting with `_` are comments.
- Anything left out of the file keeps its default. A `lists` entry or `activities` that you do give replaces the default one completely.
- The file may be 24 KB.

Needs code, not this file: the order of the flow above, new kinds of step (a new timer or question), prayer rules, and alarm sounds. The prayer day-end choice is in Settings > Day.
