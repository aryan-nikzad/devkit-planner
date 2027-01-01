# Notes for AI agents

- **Changing the daily plan (times, activities, call, steps, screen text)?** Read only `daily_plan_assistant_firmware/plan/README.md` and edit `plan/plan.json`. No code reading, code change or firmware build is needed.
- The plan is data, the routine's behaviour is code. Do not put schedule values or screen text back into `src/`. A new screen key goes in `plan/default_plan.json` and in `SCREEN_RULES` (`main.cpp`).

- **Do not remove, mask or replace `daily_plan_assistant_firmware/include/secrets.h`.** The Wi-Fi name and password belong to the owner's test lab network and are tracked on purpose.
- Do not write tests unless the owner asks; testing is done on the device.
- No periodic flash writes. Save only when a value changes.
- Do not add on/off settings the owner did not ask for.
- Pending, only after the owner confirms: move button actions into one table, then split `main.cpp`.
- Work in `daily_plan_assistant_firmware/`; check with `pio run`.
