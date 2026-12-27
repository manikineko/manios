# Installing ManiOS

ManiOS is published as one file, `manios-VERSION.iso`, on the
[Releases](https://github.com/zygvlogs/manios/releases) page. It boots
from a CD, from a USB stick, or in an emulator (QEMU, VirtualBox). From
there, `install` puts ManiOS on a hard disk. The boot and install steps
on this page are what `tests/install_test.py` does, in QEMU; ManiOS has
not been tried on real hardware yet (see "What to expect", below).

## What it runs on

- An i386-compatible PC with a BIOS (not UEFI-only machines; on UEFI
  machines, turn on "legacy" or "CSM" boot). ZKT is built for the 386
  instruction set with no FPU instructions.
- At least **11 MiB of memory** today (tested with 12; 7 MiB until 0.32, 6 MiB until 0.18). What ManiOS needs grows
  as ManiOS grows: the loader works it out -- its programs, up to where
  they end in memory, and 2 MiB to run in -- and says so if the machine
  has less.
- A hard disk to install on: IDE/ATA (PIO mode; LBA or CHS), SATA on an
  AHCI controller, or a virtio disk -- one the BIOS can boot from.
- Optional: a network card -- an NE2000-compatible ISA card at I/O
  0x300, IRQ 9, an AMD PCnet PCI card (PCnet-PCI II, PCnet-FAST III),
  an Intel PRO/1000 of the 8254x family (82540EM and relatives), a
  RealTek 8139, a DEC 21143 or a virtio card; a Sound Blaster 16 or
  AC'97 sound card; [docs/drivers.md](drivers.md) has the list. For
  ManiDE, the desktop (640x480 or more; its first screen of panes runs
  in 32 MiB of memory with room to spare), a display adapter with the Bochs
  VBE registers (QEMU's and Bochs's standard one, VirtualBox's graphics
  controllers, or VMware's SVGA II) or, on real hardware, `gfx=auto` on
  the boot line ([below](#gfxauto-a-real-adapters-own-linear-framebuffer)).
  `gfxdemo vga` runs at 320x200 on any VGA card.

## Checking the download

Each release has a `SHA256SUMS` file:

```
sha256sum -c SHA256SUMS --ignore-missing
```

The ISO itself carries no build-time timestamps (`mkiso.py` uses a
fixed date), so the same boot area always gives the same ISO.

## Trying it in QEMU

```
qemu-system-i386 -cpu 486 -m 32 -cdrom manios-0.24.0.iso -boot d
```

Add `-serial stdio` to use the serial console from your terminal. QEMU
gives the machine an Intel e1000 on its user network unless told
otherwise, and ManiOS takes its address from QEMU's DHCP server
(`-nic user,model=pcnet` or `model=ne2k_isa` for the other cards). For
ManiDE, the desktop (type `manide`), QEMU's default display adapter is
the right one. To try the installer, give it an empty disk:

```
qemu-img create -f raw disk.img 64M
qemu-system-i386 -cpu 486 -m 32 -cdrom manios-0.24.0.iso -boot d -hda disk.img
```

and after `install ata0`, boot the disk alone with `-hda disk.img -boot c`.

## Trying it in VirtualBox

Make a new virtual machine of type "Other" / "Other/Unknown", give it
32 MiB of memory or more and an IDE hard disk to install on, and put
the ISO in its CD drive. ManiOS knows VirtualBox's three graphics
controllers for the desktop: VMSVGA is VMware's SVGA II, which the tests
cover through QEMU's copy of it; VBoxVGA and VBoxSVGA are untested so
far -- if `manide` says there is no framebuffer, try VMSVGA. ManiDE's
keys use Alt: click in the machine's window first, so that VirtualBox
passes the keyboard to it. (0.14.1
could show a garbled, striped picture after a change of graphics mode
in VirtualBox; 0.14.2 fixed it.)

The network works with VirtualBox's default card, the PCnet-FAST III,
and with the PCnet-PCI II and the three Intel PRO/1000 cards; not with
"Paravirtualized Network (virtio-net)". (The tests run the PCnet-PCI II
and the PRO/1000 MT Desktop, as QEMU emulates them; the FAST III is
programmed the same way, and the two Server cards are of the same
family, but those three are untested so far.) Without `ip=` on the boot line
ManiOS asks for its address by DHCP, which VirtualBox's NAT (the
default), NAT Network and Host-only networks answer; `cat /dev/net`
shows what it got, and in the kernel monitor (`exit` from the shell)
`ping 10.0.2.2` reaches NAT's gateway. For a cluster of ManiOS machines
(ADR-0005), put them on one "Internal Network" -- it has no DHCP server
-- and give each its own `ip=` (and the same `key=`).

## The boot loader

The loader prints its version and the boot options -- the kernel's
command line -- then waits 3 seconds:

```
ManiOS boot loader 0.24.0
Boot options: (none)
Press any key within 3 seconds to change them.
```

Most of the time there is nothing to do: it starts ManiOS by itself.
Press any key (on the keyboard, or on COM1) to change the options for
this boot:

```
Type the boot options, then press Enter to start ManiOS.
Backspace deletes a character; Escape clears the line.
boot: sysname=box ip=10.0.0.5/24
```

The options are words of the form `KEY=VALUE`:

| Key | Meaning |
|---|---|
| `sysname=NAME` | the machine's name (`cat /dev/sysname`) |
| `ip=ADDR/PREFIX` | the network address, e.g. `ip=10.0.0.5/24`; without `ip=` (or with `ip=dhcp`), ManiOS asks a DHCP server, and meanwhile uses 10.0.2.15/24 via 10.0.2.2 (QEMU's and VirtualBox's NAT) |
| `gw=ADDR` | the default gateway |
| `key=SECRET` | the cluster key: every machine of a cluster needs the same one ([ADR-0005](adr/0005-cluster-roles-and-authentication.md)) |
| `export=PATH` | serve PATH to other machines over ZRP (a file server) |
| `rc=PATH` | a boot script to run before the shell, e.g. `rc=/boot/etc/rc.cpu` for a CPU server |
| `shell=PROGRAM` | what the console runs instead of ManiOS's shell (`sh`): `shell=dos` starts ManiOS in ManiDOS ([docs/dos.md](dos.md)) |
| `gfx=auto` | on real hardware with no Bochs VBE adapter: probe the display's own VESA BIOS for a linear framebuffer (below) |
| `gfx=real` | like `gfx=auto`, but only on a machine with no Bochs VBE adapter (so not in QEMU or VirtualBox, where ManiDE drives the adapter itself). The CDs boot with this, so a real PC gets ManiDE without typing anything; a desktop install keeps it |
| `gfx=WxH` | the same probe, but ask for the biggest mode that fits within `W` by `H` (e.g. `gfx=1400x1050`) instead of capping at 1024x768 |
| `verbose=1` | show the whole boot log on the screen (see below) |

### gfx=auto: a real adapter's own linear framebuffer

Without a Bochs VBE adapter (above), `manide` and `gfxdemo` say there is
no framebuffer -- as they always did, on real hardware, before M21.
`gfx=auto` asks the boot loader itself to find one: it asks the
display's own VESA BIOS (VBE 2.0 or later; every card since the late
1990s) for the biggest mode, up to 1024x768, of the 32-bit colour a
Bochs VBE mode already gives, and sets it before ManiOS starts --
there is no changing it once ManiOS is running, since the BIOS can't
be called again by then. `gfx=WxH` does the same but caps the search
at the requested width and height, so a panel's native resolution can
be selected explicitly. Left out (or given any other value), nothing
changes: ManiOS boots into text mode exactly as before, and the whole
probe is skipped.

The boot loader says what it found, or that it found nothing:

```
graphics: VESA 1024x768 found
```
```
graphics: no VESA linear framebuffer
```

and once ManiOS starts, `manide` or `gfxdemo` (any size: the mode is
fixed, so what is asked for doesn't matter -- the real size comes back)
draw to it as they would to a Bochs VBE one. Leaving graphics may or
may not bring the text console back, depending on whether the card's
VESA mode happens to still answer to VGA's own registers (M21's
[known limits](milestones/M21-vesa-lfb.md#known-limits)) -- real cards
differ, and ManiOS has no way to ask the BIOS to leave the mode either.

## Starting up

ManiOS tests itself at every boot, and the screen shows what it checks:

```
ManiOS 0.24.0 / ZKT (ZygKernel Technology)
Self-tests: memory, interrupts, threads, devices, disks, files, programs,
            C library, network, graphics, windows, cluster. All passed.
ManiOS 0.24.0 is ready. Try ls /bin, help, fetch, manide (desktop), dos.
manios%
```

If a check fails, ManiOS stops with a message saying which. The full log
-- every self-test, including test programs that crash on purpose to
check that ManiOS survives them ("killed: Page fault", "assertion
failed") -- always goes to the serial port (COM1), and with `verbose=1`
to the screen too.

If the loader cannot go on, it says why (after `ManiOS boot loader: `)
and stops:

| Message | Meaning |
|---|---|
| `not enough memory: ManiOS needs 6 MiB; this machine has 6016 KiB` | as it says: the figure grows with ManiOS, and a machine's BIOS keeps some of its memory (QEMU's 6 MiB machine has 6016 KiB free) |
| `the boot area is damaged (its checksum is wrong)` | the CD, stick or disk has bad data: write it again |
| `the boot area's header is damaged` | likewise |
| `disk error` | the BIOS could not read the disk |
| `cannot enable the A20 line` | the machine won't address memory above 1 MiB |

Before the loader, a hard disk's boot sector can say:

| Message | Meaning |
|---|---|
| `ManiOS: no boot partition` | the disk has no partition of type 0xDA |
| `ManiOS: bad boot area` | that partition doesn't hold a ManiOS boot area |
| `ManiOS: disk error` | the BIOS could not read the disk |

## A USB stick

The ISO is also a hard disk image: write it to the whole stick (not a
partition of it), and the stick boots on BIOSes that boot from USB as a
hard disk. **This destroys everything on the stick.** On Linux, with the
stick at `/dev/sdX`:

```
sudo dd if=manios-0.24.0.iso of=/dev/sdX bs=1M conv=fsync
```

## Installing with a profile (0.30.0)

Since 0.30.0, `install` with no arguments asks step by step, as Debian's
installer does ([ADR-0011](adr/0011-debian-style-installer.md)); every
step has a default in brackets that Enter takes:

```
manios% install
ManiOS 0.30.0 installer
-- Step 1 of 7: keyboard --       US (the only layout so far)
-- Step 2 of 7: network --        Address: dhcp, or A.B.C.D/N [dhcp]
                                  Wi-Fi network (number or name, or none)
-- Step 3 of 7: host name --      This machine's name [manios]
                                  Lock screen and root passwords
-- Step 4 of 7: disk --           Install on [ata0]
-- Step 5 of 7: profile --        1 Desktop  2 Server  3 Server + DOS  4 Custom
                                  More packages (names, or none) [none]
-- Step 6 of 7: packages --       Get packages from: cd, or a repository URL [cd]
(summary)                         Type yes to go on
```

The profiles:

| Profile      | Installs                         | Starts into |
|--------------|----------------------------------|-------------|
| `desktop`    | `manide`, `manidos`              | ManiDE      |
| `server`     | nothing: the shell, network, pkg | the shell   |
| `server-dos` | `manidos` and `@dos-tools`       | the shell   |
| `custom`     | the packages you name            | the shell   |

The same without questions:

```
install -y --profile server-dos --pkg unzip --hostname srv \
        --net 10.0.0.5/24,10.0.0.1 --dns 10.0.0.1 ata0
```

What happens:

- The disk gets the **base system** (`BASE.BIN` from the CD: ManiOS
  without ManiDE and ManiDOS) in partition 1, and a **FAT16 data
  partition** (type 0x06) after it, up to 2 GiB, that the installed
  system sees as `/n/ata0p2`: packages (`manios/pkg`), `home/`, and
  `manios/etc/rc` if you add one. The disk must be at least about 11 MiB.
- **The packages are installed by `install` itself (1.0)**, while the
  CD and the network are still there: the profile's packages come from
  the CD's signed repository (`REPO`, on `manios-VERSION-offline.iso`)
  or, without one, over the network from `--repo URL` (default
  manios.nl), each checked against the signed index as `pkg` always
  does. The installed system is complete at its first start: no setup
  pass, no restart. The terminal installer and the graphical one
  (`installer`, in ManiDE's menu) do the same.
- **Wi-Fi.** With a supported adapter (Intel PRO/Wireless 2200BG/2915ABG,
  [drivers](drivers.md)), step 2 lists the networks and asks for one and
  its passphrase (the graphical installer has a Wi-Fi list, Scan and
  Connect); `install -y --wifi SSID --wifi-pass-file FILE` does it
  without questions. The network is joined during the install, so a
  network install works over Wi-Fi too, and it is saved for the
  installed system as `manios/etc/wifi.cfg` -- its WPA2 key (`psk=`),
  never the passphrase -- with the adapter's firmware copied next to the
  packages: `setup` joins it at each start, so `pkg` and the web work
  after the restart. Connecting in ManiDE's Settings saves the network
  the same way; Disconnect forgets it.
- The installed system starts `/boot/etc/rc.setup`: `setup` joins the
  saved Wi-Fi network and runs `manios/etc/rc`, if there is one. If a
  package did not install (no network, say), the install says so and
  keeps `SETUP.CFG`: at the next start `setup` tries those packages
  again and restarts once.
- Without a profile, `install DISK [KEY=VALUE...]` does what it did
  before 0.30.0 (below).

## Installing on a hard disk

Boot the CD (or stick) on the machine, then, at the `manios% ` prompt:

```
manios% install ata0 sysname=box ip=10.0.0.5/24
ManiOS 0.24.0 will be installed on ata0 (512 MiB).
EVERYTHING ON ata0 WILL BE LOST.
The installed system's command line: "sysname=box ip=10.0.0.5/24"
Type yes to go on: yes
writing the boot area (1426 KiB)...
checking what was written...
ManiOS 0.24.0 is installed on ata0. Remove the CD and restart the machine.
```

- `ata0` is the first IDE disk (primary master), `ata1` the second, and
  so on; `sata0` the first SATA disk, `vd0` the first virtio disk; `ls
  /dev` lists them. Name the whole disk, not a partition (`ata0p1`).
- The words after the disk become the installed system's command line;
  the loader still offers to edit it at every boot.
- `install -y` skips the question, for scripts.
- The disk gets a new MBR with one active partition of type 0xDA,
  starting at 1 MiB and just large enough for ManiOS (its boot area,
  about 1.4 MiB, rounded up to a whole MiB: 2 MiB). The rest of the disk is left unpartitioned. Nothing else
  on the disk survives: the old partition table is replaced.
- `install` reads everything back and says so if the disk didn't keep
  what was written.

An installed ManiOS can install itself again, on another disk
(`install ata1`): `/dev/bootarea` is the boot area the machine started
from, whichever medium that was.

## What an installation is, today

*With a profile (0.30.0) the disk also has a data partition: packages,
`home/` and `manios/etc` live there and survive restarts.*

The installed system is the live system: the same kernel and the same
boot archive (`/boot`, `/bin`) as the CD, read-only, with its own command
line. There is no writable root filesystem yet; FAT volumes on other
partitions or disks are mounted at `/n/ataXpY` as before. What you
change at run time -- binds, mounts, ManiDE's workspaces -- lasts until you
restart.

## What to expect

ManiOS is young. Real hardware has not been tested; QEMU's SeaBIOS is
the only BIOS the tests use (ManiOS 0.14.0 was also seen booting in
VirtualBox, whose BIOS is different), and the loader's CHS path (for
BIOSes without the LBA extensions) is tested with a build that pretends
the extensions are missing. If you try it on an old machine, a report of
what happened -- the machine, the BIOS date, and the last line on the
screen -- is very welcome as an issue.

## Passwords, the graphical installer, and updates (1.0 Preview)

- `install` asks for a root password (empty: none) and the lock screen password; both
  are stored only as hashes (`manios/etc/root.pw`, `manide.cfg`). Never on a command
  line: use the prompts, `--root-password-file F`, `--lock-password-file F`, or
  `--passwords-stdin` (two lines: root, lock).
- **Install ManiOS** in ManiDE does the same with buttons.
- A disk of 128 MiB or more gets two 16 MiB system slots; `osupdate` uses the spare
  one for safe over-the-air updates (`osupdate check`, `install`, `rollback`).
