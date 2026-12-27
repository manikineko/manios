#!/usr/bin/env python3
"""The graphical installer and Wi-Fi (1.0), on the live CD in ManiDE:

  - `installer -v` (the virtual networks offered as a real adapter's
    would be) lists the Wi-Fi networks; one is joined with Connect, then
    a server install keeps it for the installed system: wifi.cfg on the
    new data partition has the network's WPA2 key, not the passphrase,
    and SETUP.DON says the system starts complete;
  - Settings, Network: connecting to another network saves it there
    instead; Disconnect forgets it.

The mouse goes to fixed places of the 800x600 layout.
Usage: installer_gui_test.py [BUILD]"""
import hashlib
import os
import struct
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from console_test import SHELL_PROMPT, Machine, TestFailure  # noqa: E402
from gfx_test import screendump  # noqa: E402

build = sys.argv[1] if len(sys.argv) > 1 else "build"
iso = os.path.join(build, "manios.iso")
work = tempfile.mkdtemp(prefix="zkt-instgui-")
disk = os.path.join(work, "disk.img")
with open(disk, "wb") as f:
    f.truncate(48 << 20)


def psk(passphrase, ssid):
    return hashlib.pbkdf2_hmac("sha1", passphrase.encode(), ssid.encode(), 4096, 32).hex()


def data_offset():
    with open(disk, "rb") as f:
        mbr = f.read(512)
    return struct.unpack_from("<I", mbr, 446 + 16 + 8)[0] * 512


def mtype(path):
    r = subprocess.run(["mtype", "-i", f"{disk}@@{data_offset()}", "::" + path],
                       capture_output=True, text=True)
    return r.stdout if r.returncode == 0 else None


def until(fn, what, timeout):
    end = time.time() + timeout
    while time.time() < end:
        v = fn()
        if v:
            return v
        time.sleep(1)
    raise TestFailure(f"never: {what}")


class Mouse:
    def __init__(self, m):
        self.m, self.at = m, (400, 300)

    def key(self, name):
        self.m.monitor.sendall(f"sendkey {name} 10\n".encode())
        time.sleep(0.15)

    def click(self, x, y):
        self.m.monitor.sendall(f"mouse_move {x - self.at[0]} {y - self.at[1]}\n".encode())
        time.sleep(0.15)
        self.at = (x, y)
        self.m.monitor.sendall(b"mouse_button 1\n")
        time.sleep(0.1)
        self.m.monitor.sendall(b"mouse_button 0\n")
        time.sleep(0.3)


def main():
    failures = 0

    def step(name, fn):
        nonlocal failures
        try:
            fn()
            print(f"PASS: {name}", flush=True)
            return True
        except TestFailure as e:
            try:
                screendump(m, work, "failed")
                e = f"{e} (the screen: {work}/failed.ppm)"
            except TestFailure:
                pass
            print(f"FAIL: {name}: {e}", flush=True)
            failures += 1
            return False

    m = Machine(None, ["-boot", "d", "-cdrom", iso, "-drive", f"file={disk},format=raw,if=ide"], 64)
    u = Mouse(m)
    try:
        m.expect(SHELL_PROMPT, timeout=120)

        def install():
            m.type_serial("desktop -n 800 600\r")
            m.expect("800x600, serving /dev/wsys", timeout=60)
            time.sleep(2)
            u.key("alt-ret")  # a terminal
            time.sleep(2)
            m.type_keyboard("installer -v")
            u.key("ret")
            time.sleep(4)
            u.click(388, 35)  # the terminal's close mark: the installer gets the screen
            time.sleep(2)
            u.click(150, 202)  # Server
            u.click(500, 140)  # Home-WiFi
            u.click(690, 190)  # its passphrase
            m.type_keyboard("secret123")
            u.click(490, 216)  # Connect
            time.sleep(4)
            if os.environ.get("SHOTS"):
                screendump(m, work, "joined")
            u.click(45, 557)  # Install
            time.sleep(1)
            u.click(45, 557)  # Erase and install
            until(lambda: mtype("SETUP.DON"), "the install finished (SETUP.DON)", 120)
            wifi = until(lambda: mtype("manios/etc/wifi.cfg"), "wifi.cfg", 10)
            if "ssid=Home-WiFi" not in wifi or f"psk={psk('secret123', 'Home-WiFi')}" not in wifi \
                    or "secret123" in wifi:
                raise TestFailure(f"wifi.cfg: {wifi!r}")
        if not step("the graphical installer joins Home-WiFi and keeps it (its key) on the new disk",
                    install):
            return 1

        def settings():
            u.key("f1")
            time.sleep(1)
            for _ in range(5):
                u.key("up")  # Settings, above Lock screen, Restart, Power off, Exit
            u.key("ret")
            time.sleep(2)
            u.click(201, 229)  # Network
            time.sleep(1)
            u.click(460, 327)  # Office Corp
            u.click(420, 369)  # its passphrase
            m.type_keyboard("office99")
            u.click(608, 369)  # Connect
            want = f"psk={psk('office99', 'Office Corp')}"
            until(lambda: (mtype("manios/etc/wifi.cfg") or "").find(want) >= 0,
                  "Settings saved Office Corp", 20)
        step("ManiDE Settings: a network connected to is saved for the next start", settings)

        def forget():
            u.click(607, 196)  # Disconnect
            until(lambda: mtype("manios/etc/wifi.cfg") is None, "wifi.cfg removed", 10)
        step("... and Disconnect forgets it", forget)
    finally:
        m.close()
    print("installer gui test: " + ("all passed" if not failures else f"{failures} failed"))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
