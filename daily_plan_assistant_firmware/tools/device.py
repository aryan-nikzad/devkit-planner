#!/usr/bin/env python3
"""Change the daily plan or the music on the device over USB serial.

  device.py plan check            check plan/plan.json (no device needed)
  device.py plan push             check it and send it
  device.py plan pull             save the device's plan to plan/plan.json
  device.py plan reset            restore the built-in default on the device
  device.py plan status
  device.py music push SONG.mp3   replace the music (6 MB at most)
  device.py music info

Close the serial monitor first. Needs pyserial; PlatformIO's Python has it:
  ~/.platformio/penv/bin/python tools/device.py plan push
"""
import argparse, json, re, sys, time, zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PLAN = ROOT / "plan" / "plan.json"
DEFAULT = ROOT / "plan" / "default_plan.json"
PLAN_MAX, MUSIC_MAX = 24 * 1024, 6 * 1024 * 1024
DAYS = ["sun", "mon", "tue", "wed", "thu", "fri", "sat"]
TIME = re.compile(r"^([01]?\d|2[0-3]):[0-5]\d$|^(fajr|sunrise|dhuhr|asr|maghrib|isha|wake)"
                  r"([+-](\d+m?|\d+:[0-5]\d|\d+h(\d+m?)?))?$")


def die(message):
    sys.exit("error: " + message)


def check_plan(path):
    """The common mistakes. The device checks everything again."""
    data = path.read_bytes()
    if len(data) > PLAN_MAX:
        die("the plan is over 24 KB")
    try:
        plan = json.loads(data)
    except ValueError as e:
        die(f"{path.name}: {e}")
    default = json.loads(DEFAULT.read_text())
    problems = []
    for key in plan:
        if not key.startswith("_") and key not in default:
            problems.append(f"{key}: unknown section")
    if plan.get("version") != 1:
        problems.append("version: must be 1")
    for name in ("times", "minutes", "blocks", "screens", "call", "lists"):
        for key in plan.get(name, {}):
            if not key.startswith("_") and key not in default[name]:
                problems.append(f"{name}.{key}: unknown key")
    for key, value in plan.get("times", {}).items():
        if not key.startswith("_") and not TIME.match(str(value)):
            problems.append(f"times.{key}: use \"HH:MM\" or e.g. \"fajr-30\"")

    def rows(where, value):
        if not (isinstance(value, list) and len(value) in (2, 3) and all(isinstance(v, str) for v in value)):
            problems.append(f"{where}: needs [\"row 1\", \"row 2\"]")
            return
        for text in value:
            limit = 24 if "{" in text else 16
            if len(text) > limit or any(not 32 <= ord(c) <= 126 for c in text):
                problems.append(f"{where}: \"{text}\" is too long or not plain ASCII")

    for key, value in plan.get("screens", {}).items():
        if not key.startswith("_"):
            rows(f"screens.{key}", value)
    activities = plan.get("activities", default["activities"])
    for i, activity in enumerate(activities):
        if not 1 <= len(activity.get("id", "")) <= 11 or not 1 <= len(activity.get("name", "")) <= 10:
            problems.append(f"activities[{i}]: id (1-11) and name (1-10 characters) are required")
        for key, value in activity.items():
            if key in ("id", "name", "sport") or key.startswith("_"):
                continue
            if key not in ("wear", "ask_clothes", "change", "go", "enter", "doing", "done"):
                problems.append(f"activities[{i}].{key}: unknown key")
            else:
                rows(f"activities[{i}].{key}", value)
    ids = {a.get("id") for a in activities}
    if "activities" in plan and "week" not in plan:
        problems.append("week: required when activities is given")
    if "week" in plan:
        for day in DAYS:
            if plan["week"].get(day) not in ids:
                problems.append(f"week.{day}: must be one of {sorted(ids)}")
    for name, steps in plan.get("lists", {}).items():
        if name.startswith("_"):
            continue
        if len(steps) > 16:
            problems.append(f"lists.{name}: at most 16 steps")
        for i, step in enumerate(steps):
            rows(f"lists.{name}[{i}].text", step.get("text"))
            if len(step.get("name", "")) > 16:
                problems.append(f"lists.{name}[{i}].name: over 16 characters")
            if "days" in step and (not step["days"] or set(step["days"]) - set(DAYS)):
                problems.append(f"lists.{name}[{i}].days: use {DAYS}")
    if problems:
        die("\n  ".join([f"{path.name} has problems:"] + problems))
    return data


class Device:
    def __init__(self, port):
        try:
            import serial
            from serial.tools import list_ports
        except ImportError:
            die("pyserial is missing: use ~/.platformio/penv/bin/python, or pip install pyserial")
        if not port:
            ports = [p.device for p in list_ports.comports() if p.vid == 0x303A]
            if len(ports) != 1:
                die("device not found (in PC speaker mode there is no serial port); use --port"
                    if not ports else "several devices, use --port: " + ", ".join(ports))
            port = ports[0]
        try:
            self.serial = serial.Serial(port, 115200, timeout=0.5, write_timeout=10)
        except serial.SerialException as e:
            die(f"{e}\n(is the serial monitor still open?)")
        time.sleep(0.5)
        self.serial.write(b"\n")  # Ends anything half typed.
        time.sleep(0.2)
        self.serial.reset_input_buffer()

    def command(self, text):
        self.serial.write((text + "\n").encode())

    def reply(self, seconds=15):
        """The next line starting with @; other output is skipped."""
        end = time.time() + seconds
        line = b""
        while time.time() < end:
            line += self.serial.readline()
            if not line.endswith(b"\n"):
                continue
            text, line = line.decode(errors="replace").strip(), b""
            if text.startswith("@ERR"):
                die("device: " + text[5:])
            if text.startswith("@"):
                return text.split(" ", 1) if " " in text else [text, ""]
        die("no answer from the device (does it have the new firmware?)")

    def upload(self, kind, data):
        self.command(f"{kind} put {len(data)} {zlib.crc32(data)}")
        tag, rest = self.reply()
        if tag != "@READY":
            die("unexpected answer: " + tag)
        chunk, sent = int(rest), 0
        while sent < len(data):
            self.serial.write(data[sent:sent + chunk])
            sent += len(data[sent:sent + chunk])
            tag, rest = self.reply()
            if tag != "@ACK" or int(rest) != sent:
                die("transfer went wrong; nothing was changed")
            print(f"\r{sent * 100 // len(data)}%", end="", flush=True)
        print()
        print(self.reply(60)[1])

    def download_plan(self):
        self.command("plan get")
        tag, rest = self.reply()
        if tag != "@FILE":
            die("unexpected answer: " + tag)
        size, crc = map(int, rest.split())
        data, end = b"", time.time() + 30
        while len(data) < size and time.time() < end:
            data += self.serial.read(size - len(data))
        if len(data) != size or zlib.crc32(data) != crc:
            die("the file arrived damaged; try again")
        return data


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("what", choices=["plan", "music"])
    parser.add_argument("action", choices=["check", "push", "pull", "reset", "status", "info"])
    parser.add_argument("file", nargs="?", type=Path)
    parser.add_argument("--port")
    args = parser.parse_args()
    path = args.file or PLAN
    job = (args.what, args.action)

    if job == ("plan", "check"):
        check_plan(path)
        print("OK")
    elif job == ("plan", "push"):
        data = check_plan(path)
        Device(args.port).upload("plan", data)
    elif job == ("plan", "pull"):
        data = Device(args.port).download_plan()
        if path.exists() and path.read_bytes() != data:
            backup = path.with_suffix(".json.bak")
            backup.write_bytes(path.read_bytes())
            print(f"the old file was kept as {backup.name}")
        path.write_bytes(data)
        print(f"saved {path}")
    elif job in (("plan", "reset"), ("plan", "status"), ("music", "info")):
        device = Device(args.port)
        device.command(f"{args.what} {args.action}")
        if args.action == "status":
            end = time.time() + 3
            while time.time() < end:
                line = device.serial.readline().decode(errors="replace").strip()
                if line.startswith("[plan]"):
                    print(line)
        else:
            print(device.reply()[1])
    elif job == ("music", "push"):
        if not args.file:
            die("name the MP3 file")
        data = args.file.read_bytes()
        if not 0 < len(data) <= MUSIC_MAX:
            die(f"the file is {len(data)} bytes; the limit is {MUSIC_MAX}")
        print("sending; this can take a few minutes")
        Device(args.port).upload("music", data)
    else:
        die(f"'{args.action}' does not apply to {args.what}")


if __name__ == "__main__":
    main()
