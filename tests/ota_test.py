#!/usr/bin/env python3
"""osupdate: over-the-air system updates with two slots, in QEMU.

A 256 MiB disk is installed by the 1.0 installer (two slots), the machine
starts from it and updates itself from a repository the host serves (the
image is the build's own with a newer version in its header, signed with the
repository key). Then: the new version runs after a restart, rollback goes
back, a damaged image and a wrong signature are refused, and a small disk
(one slot) is told osupdate does not work there."""
import hashlib
import http.server
import os
import sys
import tempfile
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from console_test import SHELL_PROMPT, Machine, TestFailure  # noqa: E402
from install_test import blank  # noqa: E402

KEY = os.path.join(HERE, "..", "..", "repo-signing", "manios-repo-ed25519.key")
PORT = 18765


def image(path, version):
    img = bytearray(open(path, "rb").read())
    img[48:64] = version.encode().ljust(16, b"\0")
    return bytes(img)


def main():
    try:
        import nacl.signing
        key = nacl.signing.SigningKey(bytes.fromhex(open(KEY).read().strip()))
    except (ImportError, OSError):
        print("SKIP: needs PyNaCl and the repository signing key")
        return 0
    build = os.path.join(HERE, "..", "build")
    work = tempfile.mkdtemp(prefix="zkt-ota-")
    repo = os.path.join(work, "repo")
    os.makedirs(os.path.join(repo, "os"))
    full = image(os.path.join(build, "manios.bin"), "1.0.9")
    base = image(os.path.join(build, "base", "manios-base.bin"), "1.0.9")

    def publish(full_img, base_img, sha_of=None, sign=True):
        lines = []
        for kind, name, img in (("full", "manios-1.0.9.bin", full_img), ("base", "manios-base-1.0.9.bin", base_img)):
            open(os.path.join(repo, "os", name), "wb").write(img)
            lines.append(f"os 1.0.9 {kind} os/{name} {len(img)} {(sha_of or hashlib.sha256(img).hexdigest())}")
        txt = ("# test\n" + "\n".join(lines) + "\n").encode()
        open(os.path.join(repo, "os", "os.txt"), "wb").write(txt)
        sig = key.sign(txt).signature if sign else bytes(64)
        open(os.path.join(repo, "os", "os.sig"), "w").write(sig.hex() + "\n")

    publish(full, base)

    class Quiet(http.server.SimpleHTTPRequestHandler):
        def __init__(self, *a, **k):
            super().__init__(*a, directory=repo, **k)

        def log_message(self, *a):
            pass

    srv = http.server.ThreadingHTTPServer(("0.0.0.0", PORT), Quiet)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    url = f"http://10.0.2.2:{PORT}"

    ver = open(os.path.join(HERE, "..", "VERSION")).read().strip()
    iso = os.path.join(build, "manios.iso")
    disk = blank(os.path.join(work, "big.img"), 256)
    small = blank(os.path.join(work, "small.img"), 32)
    failures = 0

    def step(name, fn):
        nonlocal failures
        try:
            fn()
            print(f"PASS: {name}", flush=True)
        except (TestFailure, OSError) as e:
            print(f"FAIL: {name}: {e}", flush=True)
            failures += 1

    def sh(m, cmd, expect=None, timeout=120):
        m.type_serial(cmd + "\r")
        out = m.expect(SHELL_PROMPT, timeout=timeout)
        if expect and expect not in out:
            raise TestFailure(f"{cmd!r}: wanted {expect!r}, got:\n{out[-600:]}")
        return out

    def start(order, drives, cdrom=None):
        args = ["-boot", order]
        if cdrom:
            args += ["-cdrom", cdrom]
        for d in drives:
            args += ["-drive", f"file={d},format=raw,if=ide"]
        args += ["-nic", "user,model=e1000"]
        m = Machine(None, args, 48)
        m.expect(SHELL_PROMPT, timeout=180)
        time.sleep(6)
        return m

    def off(m):
        m.type_serial("poweroff\r")
        try:
            m.proc.wait(timeout=30)
        except Exception:
            pass
        m.close()

    # --- install two disks from the CD ---
    m = start("d", [disk, small], iso)
    try:
        def installs():
            out = sh(m, "install -y --profile server --net dhcp ata0", "is installed", 300)
            if "spare system slot" not in out:
                raise TestFailure(out[-500:])
            out = sh(m, "install -y --profile server --net dhcp ata1", "is installed", 300)
            if "spare system slot" in out:
                raise TestFailure("a 32 MiB disk got a spare slot")
        step("the installer makes a spare slot on a 256 MiB disk, not on a 32 MiB one", installs)
    finally:
        off(m)

    # --- the big disk: update, restart, rollback ---
    m = start("c", [disk])
    try:
        def status():
            sh(m, "osupdate status", "p3, version (empty)")
        step("osupdate status: two slots, the other empty", status)

        def check():
            sh(m, f"osupdate -u {url} check", "an update is available")
        step("osupdate check sees 1.0.9", check)

        def bad_sha():
            publish(full, base, sha_of="0" * 64)
            out = sh(m, f"osupdate -u {url} install", "")
            if "does not match the signed SHA-256" not in out:
                raise TestFailure(out)
        step("a wrong SHA-256 is refused", bad_sha)

        def bad_sig():
            publish(full, base, sign=False)
            out = sh(m, f"osupdate -u {url} install", "")
            if "signature is not valid" not in out:
                raise TestFailure(out)
        step("a wrong signature is refused", bad_sig)

        def damaged():
            broken = bytearray(base)
            broken[100000] ^= 0xFF
            broken = bytes(broken)
            publish(bytes(broken), bytes(broken))
            out = sh(m, f"osupdate -u {url} install", "")
            if "not a sound ManiOS boot area" not in out:
                raise TestFailure(out)
        step("a damaged image is refused (CRC)", damaged)

        def update():
            publish(full, base)
            sh(m, f"osupdate -u {url} install", "starts next", 400)
        step("osupdate install: downloaded, checked, written, swapped", update)
    finally:
        off(m)

    m = start("c", [disk])
    try:
        def new_runs():
            out = sh(m, "osupdate status")
            if "ManiOS 1.0.9" not in out or f"version {ver}" not in out:
                raise TestFailure(out)
        step("after the restart: 1.0.9 runs, the old version is in the other slot", new_runs)

        def uptodate():
            sh(m, f"osupdate -u {url} install", "Nothing to do")
        step("osupdate install again: nothing to do", uptodate)

        def rollback():
            sh(m, "osupdate rollback", f"the next start is ManiOS {ver}")
        step("osupdate rollback", rollback)
    finally:
        off(m)

    m = start("c", [disk])
    try:
        def back():
            out = sh(m, "osupdate status")
            if f"ManiOS {ver}" not in out or "version 1.0.9" not in out:
                raise TestFailure(out)
        step("after rollback: the old version runs again", back)
    finally:
        off(m)

    m = start("c", [small])
    try:
        def single():
            out = sh(m, f"osupdate -u {url} install", "")
            if "no spare system slot" not in out:
                raise TestFailure(out)
        step("a disk without a spare slot is left alone", single)
    finally:
        off(m)
    srv.shutdown()
    print("ota test: " + ("all passed" if not failures else f"{failures} failed"))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
