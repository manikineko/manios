# ManiOS

Current development version: **0.32.0** -- **ManiDE Aero Glass makeover**
(glossy translucent chrome, wallpapers, anti-aliased Noto Sans fonts, tabbed
Settings control panel, lock screen, window folding, and system sounds) plus
graphical TLS 1.3 web browsers (**NetSurf 3.11** and **BabraiBrowser**, also
in `pkg install @browsers`) ([notes](docs/releases/0.32.0.md)).
Previous release: [0.31.0](docs/releases/0.31.0.md) -- TCP servers (`sshd`,
`httpd`, `telnetd`, `ircd`, `ftpd`), `/dev/random`, background jobs, and
`kill` ([guide](docs/servers.md)).

An independent operating system with **ZKT (ZygKernel Technology)** at
its core, BSD technology adopted where it legally and technically earns
its place, and a desktop environment that is genuinely its own.

ManiOS is **not** a Linux distribution and **not** a BSD or AmigaOS
clone. It does not depend on the Linux kernel.

ManiOS is a continuation of [ZygOS](https://github.com/zygvlogs/zygos):
ZKT (ZygKernel Technology) is ZygOS as a kernel, and was also a ZygOS
project. [ZygHosting.online](https://zyghosting.online/) and
[Manikineko.nl](https://manikineko.nl/) decided to make ManiOS; its code
is written anew for it.

## DOS software compatibility

[View the DOS compatibility list](docs/dos-compatibility.md) for a
red/yellow/green status of tested applications, test results and known
limitations. The machine-readable index is
[docs/compatibility/database.json](docs/compatibility/database.json).

## Status

| Milestone | State |
|---|---|
| M1 — boots on i386 to a ZKT kernel console | Achieved |
| M2 — physical/virtual memory, higher-half kernel, kernel heap | Achieved ([notes](docs/milestones/M2-memory-management.md)) |
| M3 — hardware IRQs, PIT timer | Achieved ([notes](docs/milestones/M3-interrupts-and-timer.md)) |
| M4 — multitasking: kernel threads, cooperative + preemptive scheduling | Achieved ([notes](docs/milestones/M4-multitasking.md)) |
| M5 — driver framework, keyboard, interactive `ZKT>` monitor | Achieved ([notes](docs/milestones/M5-driver-framework.md)) |
| M6 — ATA storage (PIO, CHS fallback, MBR partitions) | Achieved ([notes](docs/milestones/M6-ata-storage.md)) |
| M7 — VFS, Plan 9-style namespaces and union directories, FAT12/16, devfs | Achieved ([notes](docs/milestones/M7-vfs-namespaces.md)) |
| M8 — userspace: ring 3 processes, ELF loader, syscalls | Achieved ([notes](docs/milestones/M8-userspace.md)) |
| M9 — libc, versioned syscall ABI, coreutils, shell | Achieved ([notes](docs/milestones/M9-libc-shell.md)) |
| M10 — networking (NE2000, IPv4/UDP), and ZRP (the resource protocol) over the network | Achieved ([notes](docs/milestones/M10-networking-zrp.md), [protocol](docs/zrp.md)) |
| M11 — graphics: linear framebuffer (Bochs VBE, VGA 13h), 2D library, own font | Achieved ([notes](docs/milestones/M11-graphics.md)) |
| M12 — desktop environment MVP: compositor, window system as files, panel, launcher, terminal | Achieved ([notes](docs/milestones/M12-desktop.md), [design](docs/desktop/DESIGN.md)) |
| M13 — cluster roles: file server, CPU server, terminal; authenticated ZRP2 | Achieved ([notes](docs/milestones/M13-cluster-roles.md), [ADR-0005](docs/adr/0005-cluster-roles-and-authentication.md)) |
| M14 — own boot loader, bootable hybrid ISO, installer, releases | Achieved ([notes](docs/milestones/M14-installer-release.md), [ADR-0006](docs/adr/0006-native-boot-loader-and-installer.md)) |
| M15 — network cards for VirtualBox (AMD PCnet, Intel PRO/1000), DHCP | Achieved ([notes](docs/milestones/M15-network-cards-dhcp.md)) |
| M16 — first BSD imports: OpenBSD's text tools on ManiOS's libc | Achieved ([notes](docs/milestones/M16-openbsd-tools.md), [imports](third_party/openbsd/README.md)) |
| M17 — grep, sed and more from OpenBSD: regular expressions, a POSIX file layer in libc | Achieved ([notes](docs/milestones/M17-grep-sed-posix.md)) |
| M18 — ManiDE: a tiling desktop with workspaces and a status bar; fetch, top; ANSI colours | Achieved ([notes](docs/milestones/M18-manide.md), [design](docs/desktop/DESIGN.md), [ADR-0007](docs/adr/0007-manide-tiling-desktop.md)) |
| M19 — ManiDOS: a disk operating system of ManiOS's own (`dos`): drive letters, DOS commands, batch files, CHKDSK | Achieved ([notes](docs/milestones/M19-manidos.md), [guide](docs/dos.md), [ADR-0008](docs/adr/0008-manidos.md)) |
| M20 — drivers: floppy, CD-ROM (ISO 9660, Rock Ridge, Joliet), SATA, virtio, RTL8139, Tulip, PC speaker, Sound Blaster 16, AC'97, AdLib, serial and parallel ports, NVRAM, ACPI power | Achieved ([notes](docs/milestones/M20-drivers.md), [guide](docs/drivers.md)) |
| M21 — `gfx=auto`: a real display adapter's own linear framebuffer, over its VESA BIOS, for ManiDE on real hardware | Achieved ([notes](docs/milestones/M21-vesa-lfb.md)) |
| M22 — writing to a FAT volume: the kernel's FAT writer and the syscalls for creating, removing and renaming files; ManiDOS's `DEL`, `MD`, `RD`, `REN`, `COPY` onto a file and `> FILE` | Achieved ([notes](docs/milestones/M22-fat-writes.md), [guide](docs/dos.md)) |
| M23 — graphical software: libui, a widget toolkit; a file browser, viewer, calculator and sketchpad built with it | Achieved ([notes](docs/milestones/M23-gui-software.md), [guide](docs/gui.md), [ADR-0009](docs/adr/0009-libui-widget-toolkit.md)) |
| M24 — servers: TCP listening, /dev/random, background jobs, kill and ^C; sshd, httpd, telnetd, ircd, ftpd as packages | Achieved ([notes](docs/releases/0.31.0.md), [guide](docs/servers.md)) |

## Download and install

Each release on the [Releases](https://github.com/zygvlogs/manios/releases)
page has a bootable ISO, `manios-VERSION.iso`. It boots from a CD, from
a USB stick it is written to, or in QEMU or VirtualBox:

```
qemu-system-i386 -cpu 486 -m 32 -cdrom manios-0.24.0.iso -boot d
```

and `install ata0` puts ManiOS on a hard disk. ManiOS boots with its own
boot loader, which offers to change the boot options for 3 seconds;
then it tests itself and gives you the shell (`verbose=1` shows the
whole boot log). See [docs/install.md](docs/install.md). ManiOS has only
been tested in emulators so far; reports from real (old) PCs are
welcome.

The full architecture and roadmap are in
[`docs/FOUNDING-PROPOSAL.md`](docs/FOUNDING-PROPOSAL.md).

## Build and run

```
make toolchain   # once: builds the i686-elf cross-compiler (~15 min)
make             # builds build/manios-zkt.elf and the ISO, build/manios.iso
make run         # boots the kernel in QEMU (486 CPU model), serial on the terminal
make test        # headless boot tests, plus interactive console tests
make release     # dist/: the ISO, the kernel, SHA256SUMS
```

Pushing a tag `vVERSION` (matching the `VERSION` file), or running the
release workflow by hand with "publish" ticked, makes GitHub Actions
build, run `make test` and publish a release
([workflow](.github/workflows/release.yml)).

Requires `qemu-system-i386` (with its QXL display, `qemu-system-modules-spice`
on Debian and Ubuntu), Python 3 and mtools (for the tests; xorriso
optionally), plus
the usual GCC build dependencies (GMP, MPFR, MPC, texinfo, bison, flex)
for `make toolchain`.

ManiOS boots into its shell, `manios% `. The programs are in `/bin`
(`ls /bin`; the shell's `help` lists its builtins). For example,
`ls -l /dev` lists devices, and with a FAT disk attached
(`qemu-system-i386 ... -drive file=disk.img,format=raw`),
`cd /n/ata0p1; ls` lists its files, while `bind -a /n/ata0p2 /n/ata0p1`
makes a union of two volumes. A CD's files are at `/n/cd0` (`-cdrom
disc.iso`), a floppy's at `/n/fd0` (`-fda floppy.img`); with a sound
card (`-audiodev pa,id=snd -device sb16,audiodev=snd`), `play -t 440
500` plays a tone and `play FILE.WAV` a sound file, and `poweroff` turns
the machine off. [docs/drivers.md](docs/drivers.md) lists the hardware
ManiOS drives. `newns` gives the shell a private namespace. `exit`
leaves the shell for the `ZKT>` kernel monitor, a debugging console
with its own `help`; `run /bin/sh` goes back.

Machines share files over ZRP, ManiOS's 9P-style protocol, and take
Plan 9's roles (M13). ManiOS drives NE2000, AMD PCnet (VirtualBox's
default), Intel PRO/1000 (e1000), RealTek 8139, virtio and DEC Tulip
network cards, and without `ip=` on the boot line asks a DHCP server
for its address; `make run` attaches
an NE2000 to QEMU's user network. Give every machine of a cluster the same `key=SECRET` on its
boot line; then:

- a **file server** booted with `ip=10.0.0.1/24 export=/n/ata0p1`
  serves that directory, and on another machine `mount udp!10.0.0.1 /n`
  puts it at `/n`;
- a **CPU server** booted with `ip=10.0.0.2/24 rc=/boot/etc/rc.cpu`
  runs `cpud`;
- on a **terminal**, `cpu udp!10.0.0.2` gives a shell on the CPU server
  that sees the terminal's console and files (at `/mnt/term`), and
  `cpu udp!10.0.0.2 clock`, typed in a ManiDE terminal, opens a
  window drawn by the CPU server.

With a key, both ends of every mount prove they know it; messages are
not encrypted, so use ZRP on networks you trust
([protocol](docs/zrp.md)). `tests/cluster_test.py` runs four machines
this way.

`gfxdemo` shows the graphics (640x480; `gfxdemo 800 600`, or
`gfxdemo vga` for 320x200 on any VGA card) and returns to text on
Enter.

![ManiDE 0.32.0: Aero Glass desktop with fetch, welcome, top and a terminal](docs/desktop/screenshot.png)

![ManiDE Settings: wallpapers, Aero accents, layouts and display resolutions](docs/desktop/settings.png)

![NetSurf 3.11 rendering Wikipedia over TLS 1.3 inside ManiDE](docs/desktop/netsurf.png)

![BabraiBrowser running inside ManiDE](docs/desktop/babraibrowser.png)

`manide` starts **ManiDE**, the ManiOS desktop (800x600 default; live
switchable from `640x480` up to `1280x720` in Settings): an **Aero Glass**
tiling desktop with glossy translucent titlebars, built-in wallpapers (Cyan
Cat, Green Hill, Solid Dark), 5 live glass accent colors, anti-aliased Noto
Sans UI fonts, a tabbed Settings control panel, password-protected lock screen
(`Alt+L`), window folding (`Alt+f`), system sounds, nine workspaces, and a
status bar with the host, kernel, uptime, CPU, memory, network and time. It
opens `fetch`, a welcome, `top` and a terminal, and launches **NetSurf 3.11**
and **BabraiBrowser** directly from the F1 menu. Keys: Alt+Enter a terminal,
Alt+d run a program (Tab completes), Alt+1–9 workspaces (Alt+Shift+1–9 moves
a window), Alt+j/k focus, Alt+f fold/unfold, Alt+L lock screen, Alt+Space the
layout (grid, tall, mono), Alt+q close, Alt+Shift+Q exit, F1 the menu;
the mouse focuses, folds and closes panes and picks workspaces. The window
system is a file server: in a terminal, `ls /dev/wsys` lists the
windows, and `cat /dev/wsys/4/ctl` describes one
([design](docs/desktop/DESIGN.md)). `desktop` still works, as another
name for it.

ManiOS has **graphical software** and a toolkit for writing it,
**libui** ([guide](docs/gui.md)): buttons, text fields, lists, text
areas, laid out in whatever size ManiDE gives a window and drawn in its
look. Start them from ManiDE's menu (F1) or its run prompt (Alt+d):
`files` browses folders and opens files in `view`; `calc` is a calculator
(click it or type); `paint` is a sketchpad (the right button erases);
`widgets` shows every widget, and `greet` is the 34-line first example of
the guide. They look at files and don't change them; none saves yet.

![A calculator and the file browser in ManiDE](docs/gui/calc-files.png)

`dos` starts **ManiDOS**, a disk operating system of ManiOS's own -- not
MS-DOS, and no MS-DOS code: a `C:\>` prompt with drive letters (A: the
boot disk, C: and on the FAT disks, Z: all of ManiOS), `DIR`, `CD`,
`TYPE`, `FIND`, `SORT`, `MORE`, `TREE`, `VOL`, a `CHKDSK` that checks a
FAT disk's chains cluster by cluster, `DEL`, `MD`, `RD`, `REN` and
`COPY` writing to the FAT volumes (the kernel writes them itself),
batch files with `AUTOEXEC.BAT`, `GOTO`, `IF`, `FOR` and `CALL`, pipes
and redirection (to a file too), and ManiOS's programs on its PATH.
`shell=dos` on the boot command line starts ManiOS in it
([guide](docs/dos.md)).

DOS executables run through `dosrun`. The [DOS software compatibility
list](docs/dos-compatibility.md) gives task-specific red/yellow/green results;
the [database](docs/compatibility/database.json) and
[full records](docs/compatibility/details.md) hold exact failures, test
environments and evidence. Compatibility is currently experimental.

`fetch` shows the system at a glance and `top` the processes, busiest
first; both work in any terminal, the text console included, which
shows ANSI colours since 0.18. The shell does pipelines and redirection
(`ls /bin | wc`, `cat < FILE`, `echo x > /dev/null`).

Besides ManiOS's own programs, `/bin` has 30 tools from OpenBSD, built
from OpenBSD's source unmodified: `grep`, `sed`, `expr`, `test`, `head`,
`tail`, `cut`, `paste`, `join`, `comm`, `cmp`, `uniq`, `tr`, `nl`,
`fmt`, `fold`, `column` and more (`ls /bin | column`, `grep -r word
/n/ata0p1`; [third_party/openbsd](third_party/openbsd/README.md)).
Their licenses are in `/boot/etc/notices`.

## Repository layout

```
boot/         the ManiOS boot loader: MBR, CD boot image, stage 2 (ADR-0006)
zkt/          ZygKernel Technology — the kernel
  arch/i386/  first target architecture (only place with #ifdef/asm)
  mm/         physical + virtual memory management, kernel heap
  scheduler/  processes, threads, run queues
  ipc/        inter-process communication
  drivers/    driver framework + in-tree drivers
  fs/         VFS + filesystem implementations
  net/        network stack and ZRP
  kernel/     init, panic, logging, processes, syscalls, ELF loader
  abi/        the system call ABI header shared with userspace
libc/         ManiOS's own C library (stdio, malloc, strings, file servers, ...)
desktop/      the desktop environment: libgfx/ (2D graphics), libwin/ (windows),
              libui/ (the widget toolkit), manide/ (ManiDE, the window manager),
              apps/ (terminal, welcome, clock, about, and the graphical programs:
              files, view, calc, paint, widgets, greet)
userland/     user programs (bin/), ManiDOS (dos/), test programs (test/), boot
              files (etc/)
tools/        cross-toolchain build script, boot area / ISO / disk image builders,
              QEMU script
third_party/  BSD-derived source (openbsd/: tools and libc functions) + the
              license notices ledger
docs/         architecture, roadmap, and ADRs
tests/        boot smoke tests, console, network, graphics, desktop, ManiDOS,
              cluster and install tests
.github/      the release workflow
build/        build output (git-ignored); dist/: release files (git-ignored)
```

## 1.0 Preview

Root password and `sudo`, the **Software** and **Install ManiOS** apps, `osupdate` (OTA), and
`shutdown`: see [`docs/releases/1.0.0-preview.md`](docs/releases/1.0.0-preview.md).
1.0.1 adds Wi-Fi (Intel 2200BG/2915ABG) and an installer that finishes the
system during the install: see [`docs/releases/1.0.1.md`](docs/releases/1.0.1.md).
1.0.2 gives DOS programs typed lines as DOS does, and adds GNU Chess and Eliza
to the repository: see [`docs/releases/1.0.2.md`](docs/releases/1.0.2.md).

## Read next

- [`docs/FOUNDING-PROPOSAL.md`](docs/FOUNDING-PROPOSAL.md) — architecture,
  BSD integration strategy, boot strategy, roadmap, risks, and licensing.
- [`docs/adr/`](docs/adr/) — Architecture Decision Records for individual
  major decisions.
