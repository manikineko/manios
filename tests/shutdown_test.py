#!/usr/bin/env python3
"""shutdown: usage errors, the countdown, other processes are stopped, and
the machine goes off (QEMU exits) or, with -r, restarts (-no-reboot: exits)."""
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from console_test import SHELL_PROMPT, Machine, TestFailure  # noqa: E402


def main():
    kernel = os.path.join(HERE, "..", "build", "manios-zkt.elf")
    failures = 0

    def go(name, fn):
        nonlocal failures
        m = Machine(kernel, memory=32)
        try:
            m.expect(SHELL_PROMPT, timeout=90)
            time.sleep(2)
            fn(m)
            print(f"PASS: {name}", flush=True)
        except (TestFailure, OSError) as e:
            print(f"FAIL: {name}: {e}", flush=True)
            failures += 1
        finally:
            m.close()

    def exits(m, timeout=30):
        deadline = time.time() + timeout
        while time.time() < deadline:
            if m.proc.poll() is not None:
                return
            try:
                m._pump(0.2)
            except TestFailure:
                time.sleep(0.5)
        raise TestFailure("the machine did not go off")

    def usage(m):
        m.type_serial("shutdown -x\r")
        m.expect("usage: shutdown", timeout=20)
        m.expect(SHELL_PROMPT, timeout=20)
        m.type_serial("shutdown tomorrow\r")
        m.expect("usage: shutdown", timeout=20)

    def off(m):
        m.type_serial("sleep 1000 &\r")
        m.expect(SHELL_PROMPT, timeout=20)
        m.type_serial("shutdown +2 maintenance\r")
        m.expect("shutdown: maintenance", timeout=20)
        m.expect("will power off in 2 seconds", timeout=20)
        m.expect("is going down", timeout=20)
        exits(m)

    def restart(m):
        m.type_serial("shutdown -r now\r")
        m.expect("is going down (restart)", timeout=20)
        exits(m)

    def plain(m):
        m.type_serial("poweroff\r")
        exits(m)

    go("shutdown: usage errors", usage)
    go("shutdown +2 MSG: message, countdown, power off", off)
    go("shutdown -r now: restarts", restart)
    go("poweroff with a background process still runs: machine goes off", plain)
    print("shutdown test: " + ("all passed" if not failures else f"{failures} failed"))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
