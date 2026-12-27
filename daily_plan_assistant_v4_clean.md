# Daily Plan Assistant — Functional Specification

> Current button rules (these replace any older C/D wording below): **Y = yes / done / continue**, **Z = no / the other answer**, on every screen without exception. For food: Y = food is ready, Z = I must cook. For room organization and horizon changes: Y = yes, Z = no.

**Version:** 4  
**Target device:** ESP32-S3  
**Document type:** Product behavior and implementation guidance

This document defines what the device must do and when it must do it. It is intended for the person or AI implementing the application. It describes the user's daily routine, the device's decisions, the messages shown, the timers and alarms, and the information that must survive a reboot.

It is not a source-code design. Section 8 contains implementation guidance; the hardware parts, pin assignments, display model, and audio details will be supplied separately by the owner.

---

## 1. Product definition

The Daily Plan Assistant is a personal daily coach. It does not detect or measure the user's real-world actions. Instead, it guides the user through a routine using short screen messages, button confirmations, timers, and alarms.

Its central interaction is:

1. The device displays the next instruction or question.
2. The user performs the activity in the real world.
3. The user presses a button to confirm or answer.
4. The device proceeds to the next instruction.

The device must remain useful at any point in the day. The user may start late, stop midway, or reboot the device. Whenever the device starts, or the user presses D on a start screen, it must select the appropriate route using the current time and the stages already recorded as complete. The goal is to provide the best valid version of the plan for the time remaining—not to abandon the plan simply because the day started late.

### 1.1 Hardware capabilities

The application uses the following hardware:

- **Display:** shows short instructions, questions, and timer values.
- **Buttons C and D:** receive answers and completion confirmations.
- **LED:** supports steady illumination and blinking at half-second intervals.
- **Buzzer:** plays the repeating `DI-DI-DI-DI` alarm.
- **Audio output:** plays loud music during the final wake-up alarm stage.
- **Wi-Fi:** obtains accurate time from internet time servers.

All hardware must be accessed through a thin hardware abstraction layer. The exact components, pins, display, and audio configuration are provided separately.

---

## 2. Global operating rules

These rules apply throughout the application unless a specific flow explicitly overrides them.

### 2.1 Button meanings

| Button | Default meaning |
|---|---|
| **D** | Yes, done, continue, or OK |
| **C** | No, or the alternative answer to the current question |

**Food-question exception:** when asked whether food is available or cooking is required:

- **C** = I have food.
- **D** = I must cook.

When a screen says `PRESS D WHEN DONE`, the device must wait indefinitely for D. It must not advance automatically.

An active `DI-DI-DI-DI` alarm continues until the user presses D, except where a specific alarm sequence defines a different transition.

### 2.2 Calendar-day boundary and daily reset

The device's day runs from **00:00 to 00:00**. It does not use a Fajr-to-Fajr day.

At **00:00**, regardless of the activity currently in progress, the device must:

- clear all prayer-completion flags;
- clear meal decisions and meal-completion records;
- clear all daily stage records;
- reset the daily call count and work-session count;
- clear the current-step record and other daily progress;
- show the sleep screen.

The clock itself is not reset.

### 2.3 Location state: HOME and OUTSIDE

The application maintains a location state with two values: **HOME** and **OUTSIDE**. The device does not detect location. It changes the state according to the routine step that sends the user out or brings the user home.

| Routine situation | Location state |
|---|---|
| Wake-up routine, including shower, wudu, and Fajr prayer | HOME |
| Going to nature and relaxation | OUTSIDE |
| After `GET BACK HOME, CHANGE CLOTHES` | HOME |
| Going to the park, making the call, or doing the gym/library session | OUTSIDE |
| After `GO BACK HOME, CHANGE YOUR CLOTHES` | HOME |
| Evening and sleep routine | HOME |

**Prayer and azan messages are normally shown only while HOME.** While OUTSIDE, prayer checks remain silent. If an azan arrives while the user is outside—for example, during relaxation, a call, or the gym/library session—the device waits until the user returns home. The prayer is then presented at the next applicable prayer check.

A user who has completed a call must continue to the gym/library session. The device must never send the user home between the call and that session.

**Flow B exception:** Flow B suppresses prayer messages before the gym/library session, even though its HOME preparation path begins at home. Any pending prayers are handled at the next prayer check after the user returns home.

### 2.4 Clothing rules

- At HOME, the user wears **home clothes**.
- Outside the home, the user wears the **formal outfit**, unless the gym exception applies.
- At the gym, the user wears the **gym suit**.
- On gym days, if the planned route does not include returning home before the gym, the device must instruct the user to put on the gym suit before leaving home.
- On library days, the formal outfit is already correct; no special clothing change is required before leaving.

The gym-day clothing prediction used by Flow A is defined in Section 4.4.

### 2.5 Prayer model

The user follows Shia practice: there are **three azan times** for **five prayers**, with Dhuhr and Asr, and Maghrib and Isha, prayed together.

| Prayer window | Prayers | Azan time used |
|---|---|---|
| Fajr | Fajr | Fajr azan |
| Dhuhr + Asr | Dhuhr, then Asr | Dhuhr azan |
| Maghrib + Isha | Maghrib, then Isha | Maghrib azan |

#### Prayer-time data

Prayer times are read from CSV files stored on the device. The supplied data covers **2026–2030**; the owner may add additional years, up to 2050.

Each date has one row. The application uses only the **Fajr, Dhuhr, and Maghrib** azan times. All other CSV columns are ignored.

Example test row:

| Fajr | Dhuhr | Maghrib |
|---|---|---|
| 05:34 | 11:59 | 17:11 |

#### Prayer-window state

Each of the three prayer windows has two distinct states:

- **Arrived:** the azan time has passed. This state is calculated from the current clock and is not stored.
- **Done:** the user confirmed completion by pressing D. This state is stored in flash and cleared at 00:00.

There is no expired-prayer state. A prayer window that has arrived and is not marked done remains pending until it is completed or the daily reset occurs.

### 2.6 Prayer-check behavior

An azan arriving does not interrupt the current activity and does not immediately produce a message. The device presents pending prayers at the next eligible activity boundary, provided the user is HOME and the current flow permits prayer checks.

Every prayer check examines the three windows in this order:

1. Fajr
2. Dhuhr + Asr
3. Maghrib + Isha

For each window that has arrived and is not done, display its message and wait for D:

- `DO FAJR PRAYER / PRESS D WHEN DONE`
- `DO DUHR PRAYER, THEN ASR / PRESS D WHEN DONE`
- `DO MAGHRIB PRAYER, THEN ISHA / PRESS D WHEN DONE`

Continue through the pending windows in order. Do not discard an arrived prayer because its usual time has passed.

#### When to run a prayer check

Run a prayer check at each of the following points, whenever the user is HOME and prayer checks are enabled:

- before every activity, including Organize Room and each work session;
- after every break;
- after returning home and changing clothes, before dinner;
- after dinner;
- between every step of the sleep routine;
- at the end of the sleep routine, immediately before sleeping.

A prayer must never interrupt an already-running work session, break, call, gym/library session, or meal timer.

If no prayer window has arrived, show nothing. Run the next check at the next applicable boundary.

#### Evening prayer eligibility question

In Flow C and the evening routine, the first question is:

`CAN YOU PRAY TONIGHT? PRESS D FOR YES, C IF YOU NEED A SHOWER (GHUSL) FIRST`

- **D:** prayer checks remain enabled for the rest of the night.
- **C:** skip all prayer messages for the rest of the night. The prayers remain undone; the user will shower the next morning.

This decision is held in RAM and cleared at 00:00.

### 2.7 Pomodoro timing

The standard Pomodoro cycle is:

- 25 minutes of activity;
- 5 minutes of break;
- repeat for three work sessions;
- after the fourth 25-minute session, take a **25-minute long break** instead of a 5-minute break;
- repeat the same pattern.

The break sequence is therefore: **5, 5, 5, 25, 5, 5, 5, 25 minutes**, and so on.

While a session or break is running, display the remaining time and refresh it every minute.

At the end of a 25-minute work session:

1. Play the `DI-DI-DI-DI` alarm.
2. Display `PRESS D TO STOP ALARM AND START BREAK`.
3. Wait for D, then begin the applicable break.

During a standard break, display:

`POMO BREAK !!! - STOP DOING ANYTHING`

Also display the remaining break time.

Meals are not part of the Pomodoro cycle and do not affect its session count.

**Gym/library sessions use a special rule:** each session is followed by a 5-minute break only. The long 25-minute break is never used there.

### 2.8 Work cutoff: 4:05 PM

The work cutoff is a fixed clock time, not a calculation of total available work hours. **A Pomodoro work session must never end later than 4:05 PM (16:05).**

Apply these rules to both Organize Room and Normal Work:

1. **Before starting a session:** start only if a full 25-minute session can finish by 16:05. Otherwise, work is over.
2. **When a session ends:** determine whether the next break plus another full 25-minute session can both fit before 16:05.
3. **If they cannot fit:** skip the break and end work immediately. The Pomodoro session that was already running must always be allowed to finish.
4. **If they fit:** run the scheduled break, then apply the full-session start check again.

When work ends, display:

`Well Done! Ok You've Worked Enough For Today! Your next activity is '$ACTIVITY' (GYM / LIBRARY)`

If no Pomodoro work session was completed that day, omit the congratulations sentence and show only:

`TIME FOR '$ACTIVITY'`

Then proceed to the gym/library routine in Section 6.10.

### 2.9 Meal timers

Cooking and eating are not Pomodoro sessions. They have:

- no Pomodoro alarm;
- no break;
- no effect on the Pomodoro session count.

A meal timer is a stopwatch that counts upward and displays elapsed time against a recommended duration, for example:

`EATING DINNER 12m/25m`

The recommendation is informational, not a time limit. The timer continues beyond the recommended duration, for example `35m/25m`, and ends only when the user presses D. Refresh the display every minute.

### 2.10 Fixed values and schedule

| Setting | Required value |
|---|---:|
| Pomodoro work session | 25 minutes |
| Standard short break | 5 minutes |
| Long break | 25 minutes, after every fourth session |
| Latest permitted work-session end | **16:05 (4:05 PM)** |
| Relaxation duration | 90 minutes, ending no later than **16:20** |
| Latest Flow A start | **16:20** |
| Flow B start window | **16:20–18:30** |
| Flow C start window | **18:30–00:00** |
| Minimum time remaining before 16:05 to justify returning home | 30 minutes |
| Wake-up alarm stage duration | Up to 5 minutes each |
| Start-screen threshold before Fajr | 30 minutes |
| Call/gym-library window opens | **16:30 (4:30 PM)** |
| Call duration | 25 minutes per call |
| Call break | 5 minutes after each call |
| Maximum calls per day | 2 |
| Recommended cooking duration | 25 minutes |
| Recommended lunch duration | 25 minutes |
| Recommended dinner duration | 25 minutes |
| Gym days | Monday, Thursday, Friday |
| Library days | All other days |

---

## 3. Daily lifecycle overview

The normal daily sequence is:

1. **Night:** from 00:00 until 30 minutes before Fajr, show the sleep screen.
2. **Start:** the user may press D from 30 minutes before Fajr onward. If the user does not start, the wake-up alarm begins when Fajr azan arrives.
3. **Flow A — normal day:** wake-up routine (shower, wudu, Fajr, and going to nature) → relaxation → return home if the clock allows → Organize Room if needed → masterplan review/update → Normal Work until the 16:05 cutoff, with optional lunch → gym/library.
4. **Gym/library:** prepare, go to the relevant park, optionally call from 16:30, complete the workout or reading session, return home, and change clothes.
5. **Evening:** answer the prayer-eligibility question, complete eligible pending prayers, decide about dinner, run the sleep routine, and show the sleep screen.
6. **At 00:00:** reset all daily progress and return to the sleep screen.

A late start uses Flow B or Flow C according to the time. A background prayer-time watcher operates throughout the day.

---

## 4. Starting, resuming, and selecting a daily flow

### 4.1 Start-selection principle

Every power-on and every press of D on a start screen must be evaluated using:

- the current local date and time;
- the progress already recorded for that calendar day.

The current time selects the flow. Recorded completed stages determine which parts of that flow are skipped.

### 4.2 Start screens

| Screen | Condition | Display | Behavior of D |
|---|---|---|---|
| **1 — Sleep** | From 00:00 until 30 minutes before Fajr, whether the device has just powered on or was already running | `SLEEP TILL FAJR / REMAINING: XXhYYm` (refresh every minute) | No action; the device instructs the user to sleep. |
| **2a — Ready to start** | Device is powered on at or after the 30-minute-before-Fajr threshold and before the next 00:00 | `PRESS D TO START YOUR DAY` | Starts the day using the current time (Section 4.3). |
| **2b — Start window reached** | Device was already on when the clock reaches 30 minutes before Fajr | `SLEEP TILL FAJR XXm / PRESS D TO START YOUR DAY` (refresh every minute) | Starts Flow A. Since Fajr has not arrived yet, the wake-up routine waits for the Fajr azan at its Fajr step. No wake-up alarm is played. |
| **3 — Wake-up alarm** | Fajr azan arrives while the device is on the start/sleep screen and the user has not pressed D to start the day | `WAKEUP!!! / PRESS D WHEN DONE` | D stops the alarm sequence and starts the day using Flow A. |

Additional rules:

- Screen 3 occurs only if D has not already been pressed. For example, if the user started the routine 20 minutes before Fajr, the wake-up alarm must not play.
- If all five wake-up alarm stages finish without a D press, return to Screen 2a. This is a failed wake-up attempt.
- If the device is powered on after Fajr azan, show Screen 2a. Do not play the wake-up alarm.
- At 00:00, always reset the day and return to Screen 1.
- If today's progress is already recorded, apply the reboot/resume procedure in Section 4.7 before showing a normal start screen.

### 4.3 Flow selection

The time when the user presses D determines the flow:

| D pressed at | Selected flow | Scope |
|---|---|---|
| 30 minutes before Fajr through 16:20 | **Flow A** | Full daily routine; relaxation may be shortened or skipped. |
| 16:20 through 18:30 | **Flow B** | Gym/library routine only. |
| 18:30 through 00:00 | **Flow C** | Evening routine only. |

Completed stages recorded for the current day are skipped in every flow.

### 4.4 Flow A — normal day

The user starts at HOME. The flow includes the full routine, subject to the relaxation and return-home time rules below.

#### Step 1 — Wake-up routine

Run the wake-up routine in Section 6.4: shower, prepare for prayer, wait for Fajr azan if necessary, pray Fajr, and go to nature. The user becomes OUTSIDE when leaving for nature.

#### Step 2 — Predict whether the user will return home before the gym/library

At the `WEAR OUTSIDE CLOTHES` step of the wake-up routine, calculate the planned relaxation end time:

`relaxation end = earlier of (current time + 90 minutes) and 16:20`

If fewer than 30 minutes would remain before 16:05 at that time—that is, if relaxation would end later than 15:35—the user will not return home before the gym/library session.

- **Gym day:** replace the normal clothing instruction with:

  `1. WEAR YOUR GYM SUIT (YOU WILL NOT COME BACK HOME BEFORE THE GYM) 2. GO TO BATH 3. GET WUDU / PRESS D WHEN READY`

- **Library day:** keep the normal instruction. The formal outfit is already correct.

#### Step 3 — Relaxation

Run the relaxation procedure in Section 6.5:

- target duration: 90 minutes;
- hard end time: 16:20;
- if the wake-up routine finishes after 16:20, skip relaxation entirely;
- otherwise, run until the earlier of 90 minutes after its start or 16:20.

#### Step 4 — Decide whether to return home

After relaxation:

- **At least 30 minutes remain before 16:05:** send the user home to change clothes. Set location to HOME. Then run Organize Room, Planning & Preparation, and Normal Work, including the 16:05 work cutoff and optional lunch. When work ends, continue to the gym/library routine.
- **Fewer than 30 minutes remain before 16:05:** do not send the user home. The user goes directly to the applicable park. The user must already be dressed correctly: gym suit on a gym day, formal outfit on a library day. Skip work and do not display prayer messages while OUTSIDE. Continue with the gym/library routine at Step D of Section 6.10: the 16:30 gate, call question, session, and return home. Pending prayers are handled at the next eligible prayer check at home.

### 4.5 Flow B — start between 16:20 and 18:30

Flow B skips the morning routine, relaxation, Organize Room, masterplan, Normal Work, and prayer messages. The user proceeds to the gym/library routine. Pending prayers are handled at the next prayer check after the user returns home.

First ask:

`ARE YOU HOME OR OUTSIDE? PRESS D FOR HOME, C FOR OUTSIDE`

#### If the user is OUTSIDE

- **Gym day:** ask `ARE YOU WEARING YOUR GYM CLOTHES? PRESS D FOR YES, C FOR NO`.
  - **D:** continue.
  - **C:** show `GO BACK HOME, CHANGE INTO YOUR GYM SUIT, THEN GO TO THE GRASS PARK NEAR THE GYM. PRESS D WHEN YOU REACHED THE GRASS`. This is a fallback path and should not normally be needed. Do not show a prayer message.
- **Library day:** do not ask a clothing question. The formal outfit is assumed to be correct.
- Then show `REMAIN THERE`. The user goes to the grass park near the gym or the library park and presses D when there.
- Continue with the 16:30 gate, call question, and session in Section 6.10, Steps D–F. Then send the user home to change clothes (Step G) and start the evening routine.

#### If the user is HOME

Run the preparation steps from Section 6.10, Step C: go to the bath, put on the gym suit or formal outfit, and go to the appropriate park. Then continue with the 16:30 gate, call question, session, return home, and evening routine.

If an azan arrives during the call or gym/library session, show no prayer message. The user is OUTSIDE; handle pending prayers after the user returns home.

### 4.6 Flow C — start after 18:30

Only the evening routine remains:

1. If the user is OUTSIDE, show `GO HOME. PRESS D WHEN HOME` and wait for D.
2. Ask the evening prayer-eligibility question (Section 2.6).
3. If the answer is D, run the prayer check for all arrived, not-done windows, in order. If the answer is C, suppress all prayer messages for the rest of the night.
4. Ask about dinner and run the meal timer if required, provided dinner has not already been decided.
5. Run another prayer check if prayer remains enabled.
6. Run the sleep routine, checking for prayers between steps if prayer remains enabled.
7. Show the sleep screen.

At 00:00, reset all daily state regardless of the current step and show the sleep screen.

### 4.7 Reboot, resume, and fresh start

#### What is recorded

The device saves the following daily progress to flash as each relevant stage is completed:

- wake-up routine, including shower;
- relaxation;
- Organize Room;
- masterplan review/update;
- work-over transition;
- lunch decision and completion;
- gym/library session;
- return-home stage;
- dinner decision and completion;
- sleep routine;
- the three prayer-window completion flags;
- number of calls made today (maximum two);
- number of Pomodoro work sessions completed today;
- the current step, for power-loss recovery.

All daily records are cleared at 00:00. Running timers are not saved.

#### Reboot when today's progress exists

If the device reboots during the day and progress is recorded for the current calendar day, after the Fajr-minus-30-minute threshold display:

`YOUR DAY IS IN PROGRESS. PRESS D TO CONTINUE, PRESS C FOR A FRESH START`

**D — Continue**

1. If power was lost while a step was in progress, ask:

   `POWER WAS LOST DURING: [STEP]. DID YOU FINISH IT? PRESS D FOR YES, C TO REPEAT IT`

2. If D is pressed, mark that step complete. If C is pressed, repeat the step.
3. Do not resume a timer from its previous value. A repeated Pomodoro starts again at 25 minutes.
4. Re-select the flow using the current time (Section 4.3).
5. Skip all stages already recorded as complete.
6. Restore the location state from the last recorded routine step. For example, nature, relaxation, the park, and the gym/library indicate OUTSIDE.

Example: if the device reboots at 10:00 and shower, Fajr, and relaxation are recorded as complete, continue with Organize Room or the masterplan, as appropriate. Do not repeat the shower or relaxation.

**C — Fresh start**

Erase all daily progress, including stage records, prayer flags, meal records, call count, work-session count, and the current step. Retain only the clock/time obtained from NTP. Then show start screen 2a.

If the user already completed a prayer or meal before choosing a fresh start, the device does not know that. The user can pass through the relevant prompt by pressing D.

#### When the reboot question is not shown

If no progress has been recorded, or the current time is before the Fajr-minus-30-minute threshold, show the normal start screen specified in Section 4.2.

### 4.8 Sleep screen

Display:

`SLEEP TILL FAJR / REMAINING: XXhYYm`

Refresh the remaining time every minute. When the clock reaches 30 minutes before Fajr, change to:

`SLEEP TILL FAJR XXm / PRESS D TO START YOUR DAY`

If the user does not press D, the wake-up alarm begins at Fajr azan (Section 6.3).

---

## 5. Device services and time handling

### 5.1 Power-on sequence

On power-up, perform these actions in order:

1. Load the last saved time so the clock is approximately correct before internet time is available.
2. Connect to Wi-Fi. The Wi-Fi name and password must be stored in a private configuration file and must not appear in this document or shared source code.
3. Synchronize the clock using internet time (NTP). Use a backup list of time servers if the primary server is unavailable.
4. Load saved daily records. If they belong to an earlier calendar date, clear them.
5. Determine whether to show the reboot/resume question or the normal start screen.
6. Start the prayer-time watcher. It operates alongside the main routine.

Accurate local time is essential because the routine depends on Fajr, the 16:05 work cutoff, the 16:20 Flow A/relaxation cutoff, the 16:30 call/gym-library gate, the 18:30 Flow C boundary, and the 00:00 reset.

### 5.2 Background prayer-time watcher

The prayer-time watcher runs continuously in the background. It:

- compares the current clock with that date's three azan times;
- keeps each prayer window's Arrived state current;
- does not interrupt the current activity;
- triggers the Fajr wake-up alarm when its conditions are met;
- triggers the 00:00 daily reset.

The watcher and the main routine must operate concurrently. The watcher must remain active while the main routine is waiting for a button press or running a timer.

---

## 6. Detailed activity behavior

### 6.1 General interaction pattern

Most routine steps follow the same interaction pattern: display an instruction, wait for the required button press, and then continue. A step that requires real-world completion must not be treated as complete until the user confirms it with D.

Timers, alarms, and prayer checks are layered onto this pattern according to the rules in Section 2.

### 6.2 Start screen

Implement the three start-screen states in Section 4.2. Pressing D on a start screen passes control to the flow-selection rules in Section 4.3.

### 6.3 Wake-up alarm

The wake-up alarm runs only when all of the following are true:

- the device is already on;
- Fajr azan arrives;
- the device is on the start/sleep screen;
- the user has not pressed D to start the day.

Throughout the sequence, display:

`WAKEUP!!! / PRESS D WHEN DONE`

Escalate through five stages. Each stage lasts up to five minutes:

| Stage | Output | Maximum duration |
|---|---|---:|
| 1 | Screen message only | 5 minutes |
| 2 | Turn on the wake-up LED | 5 minutes |
| 3 | Flash the LED on and off every 0.5 seconds | 5 minutes |
| 4 | Play the `DI-DI-DI-DI` buzzer alarm | 5 minutes |
| 5 | Stop the buzzer and play loud, forceful music | 5 minutes |

- If the user presses D at any point, stop all alarm outputs and start Flow A.
- If all five stages finish without a D press, treat the wake-up attempt as failed and return to start screen 2a.

### 6.4 Wake-up routine — HOME

Perform these steps in order:

1. **Shower**

   Display `SHOWER / COME BACK / GET DRY / PRESS D WHEN DONE`.

2. **Prepare clothing and wudu**

   Normally display:

   `1. WEAR OUTSIDE CLOTHES 2. GO TO BATH 3. GET WUDU / PRESS D WHEN READY`

   “Outside clothes” means the formal outfit. On a gym day when the user is predicted not to return home before the gym, replace the first instruction with `WEAR YOUR GYM SUIT` as specified in Section 4.4.

3. **Wait for Fajr, if required**

   If Fajr azan has not arrived, display `WAIT XXM FOR FAJR AZAN` and count down. Continue when Fajr arrives.

4. **Fajr prayer**

   Display `DO FAJR PRAYER / PRESS D WHEN DONE`. Pressing D marks the Fajr prayer window as done.

5. **Re-check gym clothing**

   On gym days only, re-evaluate whether the user will now skip the return-home trip. If so, and the user is not wearing the gym suit, display:

   `CHANGE INTO YOUR GYM SUIT NOW. YOU WILL NOT COME BACK HOME BEFORE THE GYM. PRESS D WHEN DONE`

6. **Go to nature**

   Display:

   `GO TO NATURE: 1. PUT ON YOUR SHOES 2. GO TO A GRASSY PLACE / PRESS D ONLY WHEN YOUR SHOES TOUCH THE GRASS`

   Set location to OUTSIDE when the user leaves for nature.

The purpose of this routine is to begin the day cleanly, complete Fajr, and then move into a calm outdoor period.

### 6.5 Relaxation — OUTSIDE

The planned duration is 90 minutes, but relaxation must end by 16:20 at the latest.

- Calculate the end time as the earlier of **start time + 90 minutes** and **16:20**.
- If the wake-up routine finishes after 16:20, skip relaxation.
- Example: if relaxation would start at 15:30, it runs for 50 minutes and ends at 16:20.

Display `RELAX FOR [minutes] MINS` with a countdown.

At the end:

1. Play the `DI-DI-DI-DI` alarm.
2. Display `RELAXED ENOUGH! PRESS D TO SILENCE THIS ALARM AND CONTINUE`.
3. Wait for D.
4. Apply the return-home decision in Section 4.4:
   - 30 minutes or more remain before 16:05: display `1. GET BACK HOME 2. CHANGE CLOTHES / PRESS D WHEN DONE`, set location to HOME, and continue to Organize Room.
   - Fewer than 30 minutes remain: do not send the user home; continue to the park and the gym/library routine.

Do not display prayer or azan messages during relaxation. The user is OUTSIDE.

### 6.6 Organize Room — HOME

1. Run a prayer check.
2. Ask:

   `DOES YOUR ROOM NEED ORGANIZATION? PRESS C FOR YES, D FOR NO`

3. **D — No:** continue to Planning & Preparation.
4. **C — Yes:** check whether a full 25-minute Pomodoro can finish by 16:05. If not, end work and continue to the gym/library routine.
5. Display:

   `1. START ORGANIZING 2. YOUR ROOM / PRESS D WHEN STARTED`

6. Run a 25-minute Pomodoro. During it, display `ORGANIZE FOR [minutes left] MINS - POMO RUNNING`. At the end, play the Pomodoro alarm, wait for D, and run the applicable short or long break unless the 16:05 rule requires work to end immediately.
7. After the break, ask the room-organization question again.
   - **C — Yes:** run a prayer check, then return to the full-session time check in Step 4.
   - **D — No:** continue to Planning & Preparation.

### 6.7 Planning & Preparation — paper masterplan

The user maintains a paper masterplan. The device ensures that it exists and is up to date before Normal Work begins.

#### Masterplan structure

The plan is organized from the largest goal to the current actionable task:

1. **Biggest goal:** the user's ultimate reason for being alive.
2. **Horizons:** the major stages (“worlds”) leading toward that goal. Each horizon has a start date and a duration.
3. **Current horizon:** marked with a line around it.
4. **Milestones:** a list of meaningful changes of state within the current horizon. Example: “got first client.” The final milestone completes the horizon.
5. **Current milestone:** marked with a line around it.
6. **Task list:** the tasks required to complete the current milestone. The final item is the milestone event itself.

#### Entry question

Display:

`GRAB YOUR MASTERPLAN AND PRESS D. IF YOU DIDN'T MAKE IT OR LOST IT, PRESS C`

- **C:** build the masterplan from scratch using the steps below.
- **D:** review the existing masterplan, one question at a time. For each review question, D means it is still valid and C means it needs attention.

#### Review procedure

1. **Life goal:** ask whether the biggest life goal is still the user's goal. If C, rebuild the masterplan from scratch.
2. **Horizons:** ask whether the horizons need to change. If C, rebuild the masterplan from scratch.
3. **Current horizon:** ask the user to find the horizon marked with a line and confirm whether it is still current.
   - **D:** continue.
   - **C:** the horizon has been completed. Write `DONE!` beside it. Do not draw a line through it; it was completed, not removed. Then identify and mark the new current horizon.
4. **Horizon milestones:** ask whether the current horizon has an up-to-date milestone list. If C, create or update the list.
5. **Current milestone:** ask whether the milestone marked with a line is still current.
   - If it is done, write `DONE!` beside it using the same rule, then mark the new current milestone.
6. **Current task list:** ask whether the current milestone has a task list.
   - **D:** the review is complete.
   - **C:** create the task list.

#### Build-from-scratch procedure

Each step ends with `PRESS D WHEN DONE`:

0. Prepare a pen, paper, and a clean, semi-quiet place to think.
1. Write `masterplan` at the top of the page.
2. Write the biggest goal.
3. Write the horizons, each with a start date and duration.
4. Identify the current horizon and draw a line around it.
5. Write the milestone list for the current horizon.
6. Identify the current milestone and draw a line around it.
7. Compile the task list for the current milestone.
8. Display:

   `Well Done! Now you have a map. Work according to it, work on your task list daily, and finish it as soon as possible! JUST PRESS D FOR NO REASON!`

After Step 8 or completion of the review, continue to Normal Work.

#### Wall reminders

Immediately after the masterplan is created or updated, remind the user to put three A4 sheets on the wall:

1. Main goal and horizons.
2. Milestones for the current horizon.
3. Tasks for the current milestone.

### 6.8 Normal Work — HOME

Normal Work uses the same Pomodoro and cutoff rules as Organize Room, without the room-organization question.

1. Run a prayer check.
2. Check whether a full 25-minute Pomodoro can finish by 16:05. If not, work is over.
3. Display `1. START WORKING / PRESS D WHEN STARTED` and wait for D. While waiting, keep re-evaluating the prayer check.
4. Run a 25-minute Pomodoro. Display `1. WORK FOR 2. [minutes left] MINS - POMO RUNNING` while it runs.
5. At the end, play the alarm and wait for D. Then run the applicable 5-minute or 25-minute break.
6. After the break, run a prayer check, apply the 16:05 rule again, and start another Pomodoro if permitted.
7. Repeat until the cutoff rule ends work.

### 6.9 Lunch — optional, HOME

There is no breakfast. Lunch is optional and uses the meal timer, not the Pomodoro system.

#### When to offer lunch

Offer lunch immediately after the user presses D on the **Dhuhr + Asr** prayer message, only when:

- lunch has not already been decided that day; and
- at least 25 minutes remain before 16:05.

Do not offer lunch after 15:40.

#### Lunch procedure

1. Ask `DO YOU WANT TO EAT LUNCH? PRESS D FOR YES, C FOR NO`.
   - **C:** record lunch as declined and return to the activity that was next.
   - **D:** continue.
2. Ask `DO YOU HAVE FOOD OR MUST YOU COOK? PRESS C: I HAVE FOOD, PRESS D: I MUST COOK`.
   - **D — Must cook:** display `COOKING LUNCH 0m/25m / PRESS D WHEN DONE`. Run the count-up meal timer until D.
   - **C — Have food:** skip cooking and continue.
3. Display `PRESS D WHEN YOU STARTED EATING` and wait for D.
4. Display `EATING LUNCH 0m/25m / PRESS D WHEN DONE`. Run the count-up meal timer until D.
5. Run a prayer check, then return to the next scheduled activity: Organize Room, masterplan, or Normal Work.

There is no break after lunch.

### 6.10 Work complete — Gym or Library

When work ends, display:

`Well Done! Ok You've Worked Enough For Today! Your next activity is '$ACTIVITY' (GYM / LIBRARY)`

If no Pomodoro work session was completed today, display only:

`TIME FOR '$ACTIVITY'`

#### Step A — Prayer check

Run a prayer check only when the user is HOME and the current route is not Flow B.

#### Step B — Select the activity

The weekday determines the activity for the entire day. The user cannot change it during the day.

| Weekday | Activity | Outfit | Destination | Session activity |
|---|---|---|---|---|
| Monday, Thursday, Friday | GYM | Gym suit | Grass park near the gym | Workout |
| All other days | LIBRARY | Formal outfit | Library park | Reading |

All following steps are identical apart from the activity-specific words shown in the table.

#### Step C — Prepare and go (HOME to OUTSIDE)

Each step requires D before continuing:

1. `GO TO BATH`
2. `WEAR YOUR [GYM SUIT / FORMAL OUTFIT]`
3. `GO OUT TO [GRASS PARK NEAR GYM / LIBRARY PARK]. PRESS D WHEN YOU REACHED THERE (BETTER BE THERE BEFORE 4:30PM)`

If the user is already OUTSIDE and correctly dressed—as in Flow A when the home trip was skipped, or Flow B when the user is already outside—skip Steps 1 and 2. Show only Step 3.

#### Step D — 16:30 gate

Evaluate the time when the user presses D after reaching the park:

- **Before 16:30:** display `WAIT TILL 4:30PM / NOW: [current time]` and wait until 16:30.
- **At or after 16:30:** continue immediately.

#### Step E — Optional call

Ask:

`DO YOU WANT TO TALK WITH HER TODAY? PRESS D FOR YES, C FOR NO`

- **C:** skip the call and continue to Step F.
- **D:** start the call procedure.

Call procedure:

1. Run a 25-minute call session and display `TALK WITH HER FOR [minutes left] MINS`.
2. Then run a 5-minute call break and display `CALL BREAK - YOU CAN KEEP TALKING. PRESS D IF YOU ENDED THE CALL`, including the remaining break time.
3. If D is pressed during the break, record that the call has ended. The full 5-minute break must still finish before the next activity.
4. D pressed during the 25-minute call itself is ignored. It counts only during the break.
5. If the break ends and the call has not been marked as ended, play the `DI-DI-DI-DI` alarm to make the user stop the call. Wait for D to silence the alarm.
6. After the break, continue to Step F if the call has ended or this was the second call. Otherwise ask:

   `TALK WITH HER AGAIN? PRESS D FOR YES, C FOR NO`

   - **D:** run a second 25-minute call and its 5-minute break.
   - **C:** continue to Step F.

A maximum of two calls is permitted per day. After a call, the user must proceed directly to the gym/library session and must never go home first.

#### Step F — Gym/library session (OUTSIDE)

1. Ask the user to enter the relevant location and begin the activity:

   `GET INSIDE THE [GYM / LIBRARY]. PRESS D WHEN YOU STARTED [WORKOUT / READING]`

2. Run a 25-minute Pomodoro session.
3. At the end, play the Pomodoro alarm and wait for D.
4. Run a 5-minute break. Display `POMO BREAK !!! - STOP DOING ANYTHING` and the remaining time.
5. Ask `DO YOU WANT TO CONTINUE? PRESS D FOR YES, C FOR NO`.
   - **D:** start another 25-minute session.
   - **C:** continue to Step G.

There is no fixed limit on the number of gym/library sessions. Typical use is approximately two Pomodoros at the gym and three or four at the library.

Do not show prayer messages during a call or gym/library session. If an azan arrives, wait until the user returns home and reaches the next eligible prayer check.

#### Step G — Return home

Display:

`GO BACK HOME / CHANGE YOUR CLOTHES / PRESS D WHEN CHANGED CLOTHES`

After D, set location to HOME, record the gym/library session as complete, and continue to the evening routine.

### 6.11 Evening — prayers and dinner (HOME)

1. Ask:

   `CAN YOU PRAY TONIGHT? PRESS D FOR YES, C IF YOU NEED A SHOWER (GHUSL) FIRST`

   - **D:** enable prayer checks for the rest of the night.
   - **C:** suppress all prayer messages for the rest of the night—not only before dinner, but also after dinner and between sleep-routine steps.

2. If prayer is enabled, run a prayer check. Complete every arrived, not-done prayer window in order **before dinner**.
3. If dinner has not yet been decided today, ask:

   `ARE YOU HUNGRY? PRESS D FOR YES, C FOR NO`

   - **C:** record dinner as declined and skip cooking/eating.
   - **D:** continue.

4. Ask:

   `DO YOU HAVE FOOD OR MUST YOU COOK? PRESS C: I HAVE FOOD, PRESS D: I MUST COOK`

   - **D — Must cook:** display `COOKING DINNER 0m/25m / PRESS D WHEN DONE` and run the count-up timer until D.
   - **C — Have food:** skip cooking.

5. Display `PRESS D WHEN YOU STARTED DINNER`, then display `EATING DINNER 0m/25m / PRESS D WHEN DONE` and run the count-up timer until D.
6. Run another prayer check if prayer is enabled.
7. Continue to the sleep routine.

There is no break after dinner. If dinner was already decided, skip the dinner question and its related steps, then continue with the applicable prayer check and sleep routine.

### 6.12 Sleep routine — HOME

Each step ends with `PRESS D WHEN DONE`. If prayer is enabled for the night, run a prayer check between every step. This ensures that a prayer whose azan arrives during the routine is presented at the next step boundary.

Perform the steps in order:

1. `POWER OFF YOUR PC AND ALL ELECTRONICS (IF NOT ALREADY)`
2. `DRINK AT LEAST HALF A GLASS OF WATER / RINSE YOUR MOUTH WITH WATER / BRUSH YOUR TEETH`
3. `GO PEE (BATHROOM)`
4. `MAKE YOUR BED: ARRANGE THE PILLOWS AND TIDY IT UP`
5. `PUT THIS DEVICE ON THE NEAR TABLE AND MAKE SURE IT IS PLUGGED IN`
6. `TURN OFF THE LAMPS OF THE ROOM`

#### Final prayer check before sleep

After Step 6, if prayer is enabled:

- If an arrived prayer remains undone, show it through the normal prayer check.
- If a prayer window has not arrived yet—for example, Maghrib azan is 12 minutes away—display `WAIT XXM FOR [MAGHRIB] AZAN, PRAY BEFORE SLEEP` and count down. When the azan arrives, show the prayer message and wait for D.

After the final applicable prayer is complete, show the sleep screen (Section 4.8).

At 00:00, the daily reset occurs regardless of the current step.

---

## 7. State and persistence reference

This table defines what the application remembers and where it is held.

| State/data | Storage | Meaning and lifecycle |
|---|---|---|
| Prayer-window completion flags (3) | Flash; cleared at 00:00 | User-confirmed completion of each prayer window. |
| Daily stage records | Flash; cleared at 00:00 | Wake-up routine (including shower), relaxation, Organize Room, masterplan, work-over transition, gym/library session, return home, and sleep routine. |
| Meal records | Flash; cleared at 00:00 | Lunch and dinner decisions/completion. |
| Calls made | Flash; cleared at 00:00 | Daily call count, maximum two. |
| Work sessions completed | Flash; cleared at 00:00 | Determines the short/long break sequence and which work-over message is shown. |
| Current step | Flash | Identifies the step that may have been interrupted by a power loss. |
| Prayer-window arrived states (3) | Not stored; calculated from clock | Whether each azan time has passed. |
| “Can you pray tonight?” answer | RAM; cleared at 00:00 | Enables or suppresses the rest-of-night prayer checks. |
| HOME/OUTSIDE location | RAM; restored from last step after reboot | Determines whether normal prayer messages can be shown. |
| Today's activity (GYM/LIBRARY) | Calculated from weekday | Gym on Monday, Thursday, Friday; library on all other days. |
| Running timers | Not saved | An interrupted timer is not resumed; the relevant step is confirmed or repeated after reboot. |
| Prayer-time CSV files | Flash, read-only | Fajr, Dhuhr, and Maghrib azan times by date; supplied for 2026–2030, with later years addable. |
| Flow boundaries, limits, and durations | Configuration | Editable values listed in Section 8.3. |
| Wi-Fi credentials | Private configuration/secrets file | Must not be hard-coded in shared source code or this document. |

---

## 8. Implementation guidance

The following points guide implementation. They do not change the daily routine defined above.

### 8.1 Build the application as a guided checklist

Most of the application consists of a reusable interaction pattern: display a message, wait for C or D, then follow the appropriate next step.

Keep reusable components for at least:

- displaying a message and waiting for a button;
- running a countdown with an alarm;
- running a count-up meal timer that displays elapsed time against the recommended duration.

The prayer watcher and daily reset must remain active while these components are waiting or running.

### 8.2 Keep routine content separate from control logic

Represent routine steps, their messages, transitions, and button outcomes in an editable data structure or file where practical. The user frequently changes routines and wording; changing a message should not require rewriting program logic.

### 8.3 Centralize configuration

Keep these settings in one configuration location:

- work-session end cutoff: 16:05;
- call/gym-library gate: 16:30;
- Flow A and relaxation end: 16:20;
- Flow C start: 18:30;
- minimum time before 16:05 required for a return-home trip: 30 minutes;
- Pomodoro durations: 25-minute session, 5-minute short break, 25-minute long break;
- relaxation duration: 90 minutes;
- start threshold: 30 minutes before Fajr;
- wake-up alarm stage duration: 5 minutes each;
- recommended cooking and eating times: 25 minutes each;
- gym weekdays: Monday, Thursday, Friday;
- daily call limit: two;
- location of the prayer-time CSV files.

Wi-Fi credentials must remain in a private secrets/configuration file and must never be hard-coded.

### 8.4 Treat start and resume logic as core functionality

Implement and test the start-selection and resume behavior early. Every power-on and every D press on a start screen must pass through the same decision process:

- the clock selects the flow;
- recorded stages determine what is skipped;
- an interrupted step is confirmed or repeated;
- fresh start clears daily progress but retains the clock.

### 8.5 Make timekeeping reliable

- Use internet time with fallback NTP servers and a saved-time fallback.
- Consider a battery-backed RTC module if the device may lose both power and Wi-Fi.
- Handle the configured time zone and daylight-saving transitions correctly.
- Run the prayer watcher concurrently with the main routine. The ESP32-S3's dual-core and task capabilities can support this; the watcher must remain active while the display is waiting for input.
- Ensure the 00:00 reset can occur in the middle of any routine step or timer.
- Save stage records to flash after each completed step, rather than continuously, to limit flash wear.

### 8.6 Hardware abstraction and temporary simulator

The owner will provide the display, additional pins, LED, buzzer, speaker, and amplifier details.

Until the hardware is available, use a simple console or desktop window as the display and keyboard keys C and D as the buttons. Keep this temporary interface behind the same application-facing hardware abstraction used by the physical device.

### 8.7 Recommended implementation order

1. Build a computer-only version with a simulated clock and keyboard buttons C and D.
2. Implement boot, clock handling, prayer-time CSV loading, the background prayer watcher, and the 00:00 reset.
3. Implement start screens, Flow A/B/C selection, daily stage records, and reboot recovery.
4. Implement the wake-up alarm, wake-up routine, and relaxation, including the 16:20 cutoff and clothing prediction.
5. Implement the Pomodoro component, then Organize Room and Normal Work with the 16:05 cutoff.
6. Implement meals, the evening routine, the sleep routine, and the sleep screen.
7. Implement Planning & Preparation.
8. Implement the gym/library routine, including HOME/OUTSIDE handling, the 16:30 gate, and calls.
9. Integrate the physical ESP32-S3 display, buttons, LED, buzzer, speaker, and amplifier.

### 8.8 Time-travel test mode

Provide a test mode that allows the tester to:

- set the clock;
- set the weekday;
- accelerate timers.

This is needed because behavior depends on specific clock times and weekdays, including the three azan times, 16:05, 16:20, 16:30, 18:30, 00:00, and the Monday/Thursday/Friday gym schedule.

### 8.9 Optional features — require owner approval

These features are not part of the required behavior and must not be added without asking the owner:

- nightly daily summary;
- streak counter;
- a small status line on each screen showing current time, current step, and next prayer.

### 8.10 Unspecified behavior

If a situation is not defined in this document, ask the owner before choosing or implementing a behavior. Do not invent a new rule.

---

## 9. Version 4 behavior summary

Version 4 establishes the following system-wide decisions:

- The calendar day runs from 00:00 to 00:00; the earlier Fajr-to-Fajr day model is removed.
- Start behavior is based on time-dependent start screens and three flows: A, B, and C.
- Completed one-time stages are recorded and skipped after reboot. The user can choose a fresh start, which clears daily progress while retaining the clock.
- The application tracks HOME/OUTSIDE state. Prayer and azan messages are normally shown only at HOME; Flow B also suppresses prayer messages before the user returns home.
- Relaxation targets 90 minutes and is capped at 16:20. It is skipped if the wake-up routine finishes after 16:20.
- After 16:20, the normal routine, relaxation, and pre-gym prayer checks are not run; the user follows the gym/library route. Pending prayers are handled at the next eligible check at home.
- Gym-day clothing is selected in advance when the user will not return home before the gym.
- After 18:30, only the evening prayer-eligibility question, dinner, sleep routine, and sleep remain.
- There is no configurable “autostart at prayer time” setting. Fajr behavior is fixed by the start-screen and wake-up-alarm rules.
- Prayer windows do not expire. Every arrived, incomplete prayer remains pending until completed or cleared by the 00:00 reset.

