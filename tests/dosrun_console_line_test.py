#!/usr/bin/env python3
"""dosrun console lines (1.0.2): a DOS program that reads the console
through a handle (INT 21h AH=3Fh) gets whole lines ending in CR LF, as
from DOS's CON device in cooked mode -- also when it asks for fewer bytes
than the line has, or polls with AH=0Bh first -- and IOCTL 4401h bit 5
switches the console to raw reads.

Before 1.0.2 such a read returned the keys with a bare CR. Turbo Pascal's
readln (Eliza) and Microsoft C's text-mode stdin (GNU Chess 4.0) read on
after the CR to find its LF, so they stalled, then swallowed the first
key of the next line ("e2e4" arrived as "2e4").

The program runs on dosrun_host_test.py's host harness with a
pseudo-terminal as its standard input: lines arrive edited and echoed by
the terminal, the way ManiOS's serial console delivers them.

Usage: tests/dosrun_console_line_test.py
"""
import os
import pty
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from dosrun_host_test import build  # noqa: E402

# LINE.COM (i686-elf-as, .code16, origin 100h):
#   wait: mov ah,0Bh / int 21h / or al,al / jz wait   ; input status first
#         xor bx,bx / mov si,buf
#         AH=3Fh CX=1  DX=si -> si += AX              ; 1 byte of line 1
#         AH=0Bh -> [status]=AL                       ; the rest is waiting
#         AH=3Fh CX=64 DX=si -> si += AX              ; the rest of it
#         AH=3Fh CX=64 DX=si -> si += AX              ; line 2 in one read
#         AX=4400h -> [info1]=DX ; DL|=20h ; AX=4401h ; AX=4400h -> [info2]=DX
#         AH=3Fh CX=64 DX=si -> si += AX              ; a raw read
#         AH=40h BX=1 DX=status CX=si-status ; AX=4C00h
#   status db 0 ; info1 dw 0 ; info2 dw 0 ; buf:
PROGRAM = bytes([
    0xB4, 0x0B, 0xCD, 0x21, 0x08, 0xC0, 0x74, 0xF8, 0x31, 0xDB, 0xBE, 0x74,
    0x01, 0xB4, 0x3F, 0xB9, 0x01, 0x00, 0x89, 0xF2, 0xCD, 0x21, 0x01, 0xC6,
    0xB4, 0x0B, 0xCD, 0x21, 0xA2, 0x6F, 0x01, 0xB4, 0x3F, 0xB9, 0x40, 0x00,
    0x89, 0xF2, 0xCD, 0x21, 0x01, 0xC6, 0xB4, 0x3F, 0xB9, 0x40, 0x00, 0x89,
    0xF2, 0xCD, 0x21, 0x01, 0xC6, 0xB8, 0x00, 0x44, 0xCD, 0x21, 0x89, 0x16,
    0x70, 0x01, 0x80, 0xCA, 0x20, 0xB8, 0x01, 0x44, 0xCD, 0x21, 0xB8, 0x00,
    0x44, 0xCD, 0x21, 0x89, 0x16, 0x72, 0x01, 0xB4, 0x3F, 0xB9, 0x40, 0x00,
    0x89, 0xF2, 0xCD, 0x21, 0x01, 0xC6, 0x89, 0xF1, 0x81, 0xE9, 0x6F, 0x01,
    0xB4, 0x40, 0xBB, 0x01, 0x00, 0xBA, 0x6F, 0x01, 0xCD, 0x21, 0xB8, 0x00,
    0x4C, 0xCD, 0x21, 0x00, 0x00, 0x00, 0x00, 0x00,
])

WANT = (b'\xff'              # AH=0Bh: the rest of a line counts as input
        b'\xd3\x80'          # 4400h on CON: a cooked console device
        b'\xf3\x80'          # after 4401h with bit 5: raw
        b'e2e4\r\n'          # line 1, read as 1 byte and then the rest
        b'40 5\r\n'          # line 2: the line only, though 64 were asked for
        b'xy\r')             # raw: the keys as they come, Enter as CR


def main():
    with tempfile.TemporaryDirectory() as work:
        exe = build(work)
        path = os.path.join(work, 'LINE.COM')
        with open(path, 'wb') as f:
            f.write(PROGRAM)
        master, slave = pty.openpty()
        # Line 1 waits in the terminal when the program starts, so its
        # input status after one byte can only be the line's rest; the
        # other two lines come later, together: each cooked read must
        # stop at its line's end.
        os.write(master, b'e2e4\n')
        p = subprocess.Popen([exe, path], stdin=slave, stdout=subprocess.PIPE,
                             stderr=subprocess.STDOUT)
        os.close(slave)
        time.sleep(1)
        os.write(master, b'40 5\nxy\n')
        try:
            out, _ = p.communicate(timeout=60)
        except subprocess.TimeoutExpired:
            p.kill()
            out, _ = p.communicate()
        os.close(master)
    failures = 0
    for name, ok in (
        ('the program exits', out.endswith(b'EXIT 0\n')),
        ('cooked reads return whole lines with CR LF, raw reads keys; a line\'s rest is input',
         out[:-len(b'EXIT 0\n')] == WANT),
    ):
        print(('PASS: ' if ok else 'FAIL: ') + name)
        failures += not ok
    if failures:
        print(f'got:  {out!r}\nwant: {WANT + b"EXIT 0" + bytes([10])!r}')
    print(f'\n{"OK" if not failures else "FAILED"}: {failures} failure(s)')
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main())
