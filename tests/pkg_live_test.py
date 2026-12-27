#!/usr/bin/env python3
"""pkg and the Software app against the real repository (needs the host to
reach http://manios.nl/repo; skipped otherwise). A fresh disk, root
password set, then: pkg update, install through sudo, run the program,
remove; and `software -t` lists the parsed index."""
import os
import socket
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from console_test import SHELL_PROMPT, Machine, TestFailure  # noqa: E402
from dosrun_test import build_disk, mt  # noqa: E402


def main():
    try:
        socket.create_connection(("manios.nl", 80), timeout=5).close()
    except OSError:
        print("SKIP: manios.nl is not reachable")
        return 0
    kernel = os.path.join(HERE, "..", "build", "manios-zkt.elf")
    work = tempfile.mkdtemp(prefix="zkt-pkglive-")
    disk = os.path.join(work, "disk.img")
    build_disk(disk)
    mt(disk, "mmd", "::/manios")
    mt(disk, "mmd", "::/manios/etc")
    m = Machine(kernel, ["-drive", f"file={disk},format=raw,if=ide", "-nic", "user,model=e1000"], memory=64)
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
        m.expect(SHELL_PROMPT, timeout=90)
        time.sleep(5)

        def update():
            m.type_serial("pkg update\r")
            m.expect(SHELL_PROMPT, timeout=180)
        step("pkg update (signed index)", update)

        def listing():
            m.type_serial("pkg list\r")
            out = m.expect(SHELL_PROMPT, timeout=60)
            if "seq" not in out or "@tools" not in out:
                raise TestFailure(out[-500:])
        step("pkg list shows packages and groups", listing)

        def software_t():
            m.type_serial("software -t\r")
            out = m.expect(SHELL_PROMPT, timeout=60)
            if "seq|0|seq" not in out.replace("\r", "") or "@tools|0|" not in out:
                raise TestFailure(out[-600:])
        step("software -t parses the index", software_t)

        def pw():
            m.type_serial("passwd\r")
            m.expect("new root password:", timeout=20)
            m.type_serial("s3cret\r")
            m.expect("again:", timeout=20)
            m.type_serial("s3cret\r")
            m.expect("the root password is set", timeout=20)
            m.expect(SHELL_PROMPT, timeout=20)
        step("root password set", pw)

        def install():
            m.type_serial("sudo pkg install seq\r")
            m.expect("password", timeout=20)
            m.type_serial("s3cret\r")
            out = m.expect(SHELL_PROMPT, timeout=300)
            if "installed" not in out:
                raise TestFailure(out[-600:])
        step("sudo pkg install seq (downloaded, verified)", install)

        def run():
            m.type_serial("seq 3\r")
            out = m.expect(SHELL_PROMPT, timeout=30)
            if "1\r\n2\r\n3" not in out:
                raise TestFailure(out)
        step("the installed program runs", run)

        def remove():
            m.type_serial("pkg remove seq\r")
            m.expect(SHELL_PROMPT, timeout=60)  # token still valid
            m.type_serial("pkg list -i\r")
            out = m.expect(SHELL_PROMPT, timeout=30)
            if "seq " in out:
                raise TestFailure(out)
        step("pkg remove seq", remove)
    finally:
        m.close()
    print("pkg live test: " + ("all passed" if not failures else f"{failures} failed"))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
