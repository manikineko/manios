#!/usr/bin/env python3
"""Root password, passwd, sudo and the pkg gate (1.0 Preview), in QEMU.

With no root password nothing asks; after passwd, pkg install is refused
until the password is typed (directly or through sudo)."""
import os
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from console_test import SHELL_PROMPT, Machine, TestFailure  # noqa: E402
from dosrun_test import build_disk, mt  # noqa: E402


def main():
    kernel = os.path.join(HERE, "..", "build", "manios-zkt.elf")
    work = tempfile.mkdtemp(prefix="zkt-auth-")
    disk = os.path.join(work, "disk.img")
    build_disk(disk)
    mt(disk, "mmd", "::/manios")
    mt(disk, "mmd", "::/manios/etc")
    failures = 0
    m = Machine(kernel, ["-drive", f"file={disk},format=raw,if=ide"], memory=64)

    def step(name, fn):
        nonlocal failures
        try:
            fn()
            print(f"PASS: {name}", flush=True)
        except (TestFailure, OSError, AssertionError) as e:
            print(f"FAIL: {name}: {type(e).__name__}: {e}", flush=True)
            failures += 1

    def run(cmd, expect, timeout=60):
        m.type_serial(cmd + "\r")
        out = m.expect(expect, timeout=timeout)
        return out

    def prompt():
        m.expect(SHELL_PROMPT, timeout=60)

    def typed(text, expect=None):
        m.type_serial(text + "\r")
        if expect:
            m.expect(expect, timeout=60)

    try:
        m.expect(SHELL_PROMPT, timeout=90)
        time.sleep(3)

        def no_password():
            run("pkg install nosuchpkg", "pkg:")
            out = m.expect(SHELL_PROMPT, timeout=60)
            if "not allowed" in out:
                raise TestFailure("pkg asked although no root password is set")
        step("no root password: pkg is not gated", no_password)

        def set_pw():
            run("passwd", "new root password:")
            typed("s3cret", "again:")
            typed("s3cret", "the root password is set")
            prompt()
        step("passwd sets the root password", set_pw)

        def hashed():
            run("cat /n/ata0p1/manios/etc/root.pw", "sha256:")
            out = m.expect(SHELL_PROMPT, timeout=30)
            if "s3cret" in out:
                raise TestFailure("the password is stored in clear text")
        step("root.pw holds a hash", hashed)

        def refuse():
            run("pkg install nosuchpkg", "password")
            typed("wrong", "password")
            typed("wrong", "password")
            typed("wrong", "not allowed without the root password")
            prompt()
        step("pkg install: three wrong passwords are refused", refuse)

        def list_ok():
            run("pkg list", SHELL_PROMPT)
        step("pkg list needs no password", list_ok)

        def sudo_ok():
            run("sudo pkg install nosuchpkg", "password")
            typed("s3cret")
            out = m.expect(SHELL_PROMPT, timeout=60)
            if "not allowed" in out:
                raise TestFailure("sudo with the right password was refused")
        step("sudo with the right password runs the command", sudo_ok)

        def token():
            run("pkg install nosuchpkg", "pkg:")
            out = m.expect(SHELL_PROMPT, timeout=60)
            if "password" in out and "not allowed" in out:
                raise TestFailure("the sudo token was not used")
        step("the sudo token (5 minutes) skips the next prompt", token)

        def forget():
            run("sudo -k", SHELL_PROMPT)
            run("sudo -n pkg install nosuchpkg", "a password is needed")
            prompt()
        step("sudo -k forgets it; sudo -n then refuses", forget)

        def remove():
            run("passwd -d", "current root password:")
            typed("s3cret", "the root password is removed")
            prompt()
            run("pkg install nosuchpkg", "pkg:")
            out = m.expect(SHELL_PROMPT, timeout=60)
            if "not allowed" in out:
                raise TestFailure("still gated after removing the password")
        step("passwd -d removes it", remove)
    finally:
        m.close() if hasattr(m, "close") else None
    print("auth test: " + ("all passed" if not failures else f"{failures} failed"))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
