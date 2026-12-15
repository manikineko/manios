#!/usr/bin/env python3
"""The installer's passwords: `install -y --passwords-stdin` (what the
graphical installer runs) puts only hashes on the new disk, setup moves
them into place at the first start, and the installed system asks for the
root password."""
import os
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from console_test import SHELL_PROMPT, TestFailure  # noqa: E402
from install_test import blank, boot  # noqa: E402


def main():
    build = os.path.join(HERE, "..", "build")
    iso = os.path.join(build, "manios.iso")
    work = tempfile.mkdtemp(prefix="zkt-instpw-")
    disk = blank(os.path.join(work, "disk.img"), 64)
    m = boot(disks=[disk], cdrom=iso, order="d", memory=32)
    failures = 0

    def step(name, fn):
        nonlocal failures
        try:
            fn()
            print(f"PASS: {name}", flush=True)
        except (TestFailure, OSError) as e:
            print(f"FAIL: {name}: {e}", flush=True)
            failures += 1

    try:
        m.expect(SHELL_PROMPT, timeout=120)

        def installs():
            m.type_serial("echo s3cret | install -y --passwords-stdin --profile server --hostname pwbox ata0\r")
            out = m.expect(SHELL_PROMPT, timeout=300)
            if "ata0 is installed" not in out and "installed on" not in out:
                raise TestFailure(out[-500:])
        step("install -y --passwords-stdin on a blank disk", installs)
    finally:
        m.close()
    # The installed system.
    m = boot(disks=[disk], order="c", memory=32)
    try:
        m.expect(SHELL_PROMPT, timeout=180)
        time.sleep(5)

        def hashes():
            m.type_serial("ls /n/ata0p2/manios/etc\r")
            out = m.expect(SHELL_PROMPT, timeout=30)
            if "root.pw" not in out:
                raise TestFailure(out)
            m.type_serial("cat /n/ata0p2/manios/etc/root.pw\r")
            out = m.expect(SHELL_PROMPT, timeout=30)
            if "sha256:" not in out or "s3cret" in out:
                raise TestFailure(out)
        step("the installed system has root.pw (a hash)", hashes)

        def asks():
            m.type_serial("pkg install nosuch\r")
            m.expect("root password", timeout=30)
            m.type_serial("s3cret\r")
            out = m.expect(SHELL_PROMPT, timeout=120)
            if "not allowed" in out:
                raise TestFailure(out)
        step("pkg asks for the root password, s3cret is right", asks)
    finally:
        m.close()
    print("install password test: " + ("all passed" if not failures else f"{failures} failed"))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
