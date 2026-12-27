#!/usr/bin/env python3
"""Real-hardware fixes (1.0.0 hot fix): a machine whose clock is wrong still
boots and its date can be set from ManiOS (`date -s`); the master volume
(/dev/volume) goes up, down, mutes; the volume keys reach ManiDE; and with
no wireless driver, or on real hardware with no wireless controller,
there are no pretend networks (those are for virtual machines)."""
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from console_test import SHELL_PROMPT, Machine, TestFailure  # noqa: E402
import console_test  # noqa: E402


def run_command(m, how, command, needles):
    return console_test.run_command(m, how, command, needles, prompt=SHELL_PROMPT)


def main():
    kernel = os.path.join(HERE, "..", "build", "manios-zkt.elf")
    m = Machine(kernel, ["-rtc", "base=2000-06-01", "-device", "AC97", "-usb"], memory=32)
    try:
        m.expect(SHELL_PROMPT, timeout=90)
        time.sleep(2)
        out = run_command(m, "serial", "date", ["2000-06-01"])
        print("PASS: the 2000 clock is read (and the boot got here)", flush=True)
        run_command(m, "serial", 'date -s "2026-12-15 10:30"', ["2026-12-15 10:30:0"])
        out = run_command(m, "serial", "date", ["2026-12-15 10:3"])
        run_command(m, "serial", "date -s 25:99", ["not a valid"])
        run_command(m, "serial", 'date -s "2026-02-30 10:00"', ["not a valid"])
        run_command(m, "serial", "date -s @1800000000", ["2027-01-15 08:00:0"])
        print("PASS: date shows and sets the clock", flush=True)
        run_command(m, "serial", "lspci", ["8086:7000"])
        run_command(m, "serial", "lsusb", ["UHCI", "no USB driver yet"])
        print("PASS: lspci and lsusb list the PCI devices and USB controllers", flush=True)
        run_command(m, "serial", "cat /dev/volume", ["80"])
        run_command(m, "serial", "echo up > /dev/volume", [])
        run_command(m, "serial", "cat /dev/volume", ["90"])
        run_command(m, "serial", "echo 5 > /dev/volume", [])
        run_command(m, "serial", "echo down > /dev/volume", [])
        run_command(m, "serial", "cat /dev/volume", ["0"])
        run_command(m, "serial", "echo 40 > /dev/volume", [])
        run_command(m, "serial", "echo mute > /dev/volume", [])
        run_command(m, "serial", "cat /dev/volume", ["40 muted"])
        run_command(m, "serial", "echo toggle > /dev/volume", [])
        run_command(m, "serial", "cat /dev/volume", ["40", "!muted"])
        print("PASS: /dev/volume", flush=True)
        run_command(m, "serial", "cat /dev/wifi", ["state disconnected"])
        print("PASS: /dev/wifi", flush=True)
        run_command(m, "serial", "cat /dev/wifi", ["net Office\\ Corp WPA2"])
        # too short: refused at once, no join starts
        run_command(m, "serial", "echo 'connect Office\\ Corp short' > /dev/wifi; cat /dev/wifi",
                    ["state disconnected", "!state connecting"])
        # a scan in the middle is refused (EBUSY): the join goes on
        run_command(m, "serial", "echo 'connect Office\\ Corp secret123' > /dev/wifi; "
                    "echo scan > /dev/wifi; cat /dev/wifi", ["state connecting", "ssid Office Corp"])
        print("PASS: a join runs in the background; commands wait for it", flush=True)
        run_command(m, "serial", "sleep 3; cat /dev/wifi", ["state connected", "ssid Office Corp"])
        print("PASS: a network name with a space is listed and joined", flush=True)
    except (TestFailure, OSError) as e:
        print(f"FAIL: {e}", flush=True)
        return 1
    finally:
        m.close()
    # Real hardware with no wireless controller (no hypervisor bit, no
    # device only virtual machines have): no pretend networks either.
    m = Machine(kernel, ["-cpu", "qemu32,-hypervisor", "-vga", "cirrus"], memory=32)
    try:
        m.expect(SHELL_PROMPT, timeout=90)
        run_command(m, "serial", "cat /dev/wifi", ["driver none (no Wi-Fi adapter)", "!net "])
        run_command(m, "serial", "echo 'connect Home-WiFi secret123' > /dev/wifi; cat /dev/wifi",
                    ["state disconnected", "!state connect"])
        print("PASS: a real machine without a Wi-Fi adapter says so and lists no networks", flush=True)
    except (TestFailure, OSError) as e:
        print(f"FAIL: {e}", flush=True)
        return 1
    finally:
        m.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
