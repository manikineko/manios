#!/usr/bin/env python3
"""PKGHOME.COM (repo/pkghome, 1.0.2): the starter of a DOS package whose
program must run in its own directory. Run by dosrun's DOS services on
the host, from the drive's root, it must start the program PKGRUN names
in PKGHOME.COM's own directory, pass the command tail on, return the
program's exit code, and fail cleanly when PKGRUN is missing or names
nothing. The program it starts reads the console as the program itself
would (1.0.2: an EXEC child's duplicated console handle is still the
console, so a cooked read returns a whole line with CR LF).

Needs build/repo/PKGHOME.COM (make builds it).

Usage: tests/pkghome_test.py
"""
import os
import pty
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dosrun_host_test as host  # noqa: E402
from dosrun_console_line_test import PROGRAM as LINE, WANT as LINE_WANT  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PKGHOME = os.path.join(ROOT, 'build/repo/PKGHOME.COM')

# argv: DRIVE-ROOT PROGRAM PKGRUN-or-"-" TAIL. C: is DRIVE-ROOT, and the
# program starts at its root, as a launcher does from the shell there.
host.HARNESS = r"""
#include "cpu.h"
#include "dosapi.h"
#include "drives.h"
#include "loader.h"
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv)
{
	if (argc < 5) return 2;
	struct cpu c;
	cpu_init(&c);
	char err[256];
	if (load_program(&c, argv[2], argv[4], err, sizeof(err)) < 0) {
		printf("LOADFAIL %s\n", err);
		return 1;
	}
	dos_mount('C', argv[1]);
	dos_set_drive('C' - 'A');
	struct dos_state *d = dos_new(&c);
	if (strcmp(argv[3], "-")) dos_set_env("PKGRUN", argv[3]);
	dos_set_program(d, 0x1000, 0x1010);
	if (dos_set_executable(d, argv[2]) < 0) {
		printf("NOPATH\n");
		return 1;
	}
	dos_build_psp(d);
	dos_set_tail(d, argv[4]);
	for (long i = 0; i < 50000000; i++) {
		enum cpu_stop s = cpu_step(&c);
		if (s == CPU_EXIT) { printf("EXIT %d\n", c.exit_code); return 0; }
		if (s == CPU_HALT) { printf("HALT\n"); return 0; }
		if (s == CPU_FAULT) { printf("FAULT %s\n", cpu_fault_name(c.fault_opcode)); return 0; }
		if (s == CPU_INT) {
			enum cpu_stop r = dos_int(d, &c, c.int_no);
			if (r == CPU_GUEST) continue;
			if (r == CPU_EXIT) { printf("EXIT %d\n", c.exit_code); return 0; }
			c.ip = pop16(&c); c.sreg[1] = pop16(&c); c.flags = pop16(&c);
		}
	}
	printf("TOOLONG\n");
	return 1;
}
"""

# SHOW.COM (i686-elf-as, .code16, origin 100h): prints its current
# directory (AH=47h), "|", its command tail, "|", then the contents of
# DATA.TXT opened by bare name (if it opens), and exits with code 7.
SHOW = bytes([
    0xB4, 0x47, 0x30, 0xD2, 0xBE, 0x6F, 0x01, 0xCD, 0x21, 0xBE, 0x6F, 0x01,
    0xE8, 0x45, 0x00, 0xB2, 0x7C, 0xE8, 0x4D, 0x00, 0x8A, 0x0E, 0x80, 0x00,
    0x30, 0xED, 0xBE, 0x81, 0x00, 0xE3, 0x09, 0x8A, 0x14, 0xE8, 0x3D, 0x00,
    0x46, 0x49, 0xEB, 0xF5, 0xB2, 0x7C, 0xE8, 0x34, 0x00, 0xB8, 0x00, 0x3D,
    0xBA, 0x66, 0x01, 0xCD, 0x21, 0x72, 0x18, 0x89, 0xC3, 0xB4, 0x3F, 0xB9,
    0x40, 0x00, 0xBA, 0xB3, 0x01, 0xCD, 0x21, 0x89, 0xC1, 0xB4, 0x40, 0xBB,
    0x01, 0x00, 0xBA, 0xB3, 0x01, 0xCD, 0x21, 0xB8, 0x07, 0x4C, 0xCD, 0x21,
    0xAC, 0x08, 0xC0, 0x74, 0x07, 0x88, 0xC2, 0xE8, 0x03, 0x00, 0xEB, 0xF4,
    0xC3, 0xB4, 0x02, 0xCD, 0x21, 0xC3, 0x44, 0x41, 0x54, 0x41, 0x2E, 0x54,
    0x58, 0x54, 0x00,
])

FAILED = b'PKGHOME: cannot start the program named by PKGRUN'


def main():
    if not os.path.isfile(PKGHOME):
        print(f'{PKGHOME} is missing: run make first')
        return 1
    stub = open(PKGHOME, 'rb').read()
    failures = 0

    def check(name, ok, got):
        nonlocal failures
        print(('PASS: ' if ok else 'FAIL: ') + name)
        if not ok:
            failures += 1
            print(f'      got {got!r}')

    with tempfile.TemporaryDirectory() as work:
        exe = host.build(work)
        drive = os.path.join(work, 'c')
        # dosrun's host mapping looks DOS names up in lower case.
        game = os.path.join(drive, 'game')
        os.makedirs(game)
        for d, data in ((game, b'data in game'), (drive, b'data at the root')):
            open(os.path.join(d, 'pkghome.com'), 'wb').write(stub)
            open(os.path.join(d, 'show.com'), 'wb').write(SHOW)
            open(os.path.join(d, 'data.txt'), 'wb').write(data)

        def run(program, pkgrun, tail=''):
            r = subprocess.run([exe, drive, program, pkgrun, tail],
                               capture_output=True, timeout=120)
            return r.stdout

        out = run(os.path.join(game, 'pkghome.com'), 'SHOW.COM', '-x 1')
        check('from C:\\, the program starts in C:\\GAME, finds DATA.TXT there, and gets the tail',
              out.upper().startswith(b'GAME|') and b'-x 1|data in game' in out, out)
        check('the program\'s exit code is PKGHOME\'s', out.endswith(b'EXIT 7\n'), out)
        out = run(os.path.join(drive, 'pkghome.com'), 'SHOW.COM')
        check('at a drive\'s root it starts there', out.startswith(b'|') and
              b'|data at the root' in out and out.endswith(b'EXIT 7\n'), out)
        out = run(os.path.join(game, 'pkghome.com'), 'NOSUCH.COM')
        check('a missing program: a message and exit code 1',
              FAILED in out and out.endswith(b'EXIT 1\n'), out)
        out = run(os.path.join(game, 'pkghome.com'), '-')
        check('no PKGRUN: a message and exit code 1',
              FAILED in out and out.endswith(b'EXIT 1\n'), out)
        # The started program reads the console (a terminal) through the
        # handles EXEC duplicated for it.
        open(os.path.join(game, 'line.com'), 'wb').write(LINE)
        master, slave = pty.openpty()
        os.write(master, b'e2e4\n40 5\nxy\n')
        p = subprocess.Popen([exe, drive, os.path.join(game, 'pkghome.com'), 'LINE.COM', ''],
                             stdin=slave, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        os.close(slave)
        try:
            out, _ = p.communicate(timeout=120)
        except subprocess.TimeoutExpired:
            p.kill()
            out, _ = p.communicate()
        os.close(master)
        check('the started program reads whole console lines with CR LF',
              out == LINE_WANT + b'EXIT 0\n', out)
    print(f'\n{"OK" if not failures else "FAILED"}: {failures} failure(s)')
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main())
