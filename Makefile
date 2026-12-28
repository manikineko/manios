# Builds the ZKT kernel for i386. See docs/FOUNDING-PROPOSAL.md §7/§10
# and docs/milestones/. Requires the i686-elf cross-compiler; run
# `make toolchain` once if tools/toolchain/i686-elf/ doesn't exist yet.

CROSS_PREFIX := tools/toolchain/i686-elf/bin/i686-elf-
CC := $(CROSS_PREFIX)gcc
LD := $(CROSS_PREFIX)gcc
AR := $(CROSS_PREFIX)ar
STRIP := $(CROSS_PREFIX)strip
OBJCOPY := $(abspath $(CROSS_PREFIX)objcopy)

# The i686-elf compiler defaults to -march=pentiumpro; ZKT targets the
# 80386, so pin code generation, and have the assembler reject post-386
# instructions in .S files and inline asm alike.
# -mno-80387: a 386 may have no floating-point unit, so nothing may use
# one (floating-point code then fails to link, for want of libgcc).
ARCHFLAGS := -march=i386 -Wa,-march=i386 -mno-80387

INCLUDES := -Izkt/abi -Izkt/arch/i386 -Izkt/drivers -Izkt/fs -Izkt/kernel -Izkt/mm -Izkt/net \
            -Izkt/scheduler
# Stack guard pages are 4 KiB; a frame bigger than that could step over
# one without touching it, so flag frames at half that size.
CFLAGS := -std=gnu11 -ffreestanding -O2 -g -Wall -Wextra -Wframe-larger-than=2048 \
          -MMD -MP $(ARCHFLAGS) $(INCLUDES)
ASFLAGS := -MMD -MP $(ARCHFLAGS) $(INCLUDES)
LDFLAGS := -ffreestanding -O2 -nostdlib -T zkt/arch/i386/linker.ld

BUILD := build
KERNEL := $(BUILD)/manios-zkt.elf
ifeq ($(OS),Windows_NT)
VERSION := $(strip $(shell type VERSION))
MKDIR = cmd /c "if not exist \"$(subst /,\,$(1))\" mkdir \"$(subst /,\,$(1))\""
else
VERSION := $(shell cat VERSION)
MKDIR = mkdir -p $(1)
endif
CFLAGS += -DMANIOS_VERSION='"$(VERSION)"'

# The ManiOS boot loader (M14, ADR-0006): boot sectors for disks (mbr)
# and CDs (cdboot), and stage 2; the boot area packs them with the
# kernel, and the ISO holds the boot area.
BOOT_CFLAGS := -std=gnu11 -ffreestanding -Os -Wall -Wextra -fno-pic \
               -fno-asynchronous-unwind-tables $(ARCHFLAGS) -Iboot -DMANIOS_VERSION='"$(VERSION)"'
MBR := $(BUILD)/boot/mbr.bin
CDBOOT := $(BUILD)/boot/cdboot.bin
# PKGHOME.COM (1.0.2): the starter tools/mkrepo.py puts in a DOS package
# whose program must run in its own directory (repo/pkghome/pkghome.S).
# Defined here, before all: and test: name it.
PKGHOME := $(BUILD)/repo/PKGHOME.COM
STAGE2 := $(BUILD)/boot/stage2.bin
BOOTAREA := $(BUILD)/manios.bin
# What the CD boots with (the prompt at boot still lets you change it): a real
# display adapter's own graphics mode, so ManiDE works on real hardware without
# typing gfx=auto each time. Nothing is found on a machine with no VESA mode,
# and it boots in text as before. Installs write their own command line.
BOOT_CMDLINE := gfx=real
ISO := $(BUILD)/manios.iso
KERNEL_STRIPPED := $(BUILD)/manios-zkt.stripped.elf
DIST := dist

C_SOURCES := $(wildcard zkt/arch/i386/*.c zkt/drivers/*.c zkt/fs/*.c zkt/kernel/*.c \
                          zkt/mm/*.c zkt/net/*.c zkt/scheduler/*.c)
S_SOURCES := $(wildcard zkt/arch/i386/*.S)
OBJECTS := $(patsubst %.c,$(BUILD)/%.o,$(C_SOURCES)) \
           $(patsubst %.S,$(BUILD)/%.o,$(S_SOURCES))

# Userspace (docs/milestones/M8-userspace.md): libc, then one program
# per .c file -- userland/bin/ goes to /bin, userland/test/ to
# /boot/test -- packed with userland/etc/ into the boot archive the
# kernel links in (zkt/fs/bootfs.c). Like the kernel, programs are
# linked without libgcc. -n drops the page alignment of segments within
# the file: the kernel copies segments rather than mapping file pages,
# so the padding would only waste space in the kernel image.
USER_CFLAGS := -std=gnu11 -ffreestanding -fno-asynchronous-unwind-tables -O2 -g \
               -ffunction-sections -fdata-sections \
               -DMANIOS_VERSION='"$(VERSION)"' \
               -Wall -Wextra -MMD -MP $(ARCHFLAGS) -Ilibc/include -Izkt/abi -Idesktop/libgfx \
               -Idesktop/libwin -Idesktop/libui -Iboot -Ithird_party/openbsd/include
USER_LDFLAGS := -nostdlib -static -T userland/user.ld -Wl,-n -Wl,--gc-sections

LIBC := $(BUILD)/libc/libc.a
CRT0 := $(BUILD)/libc/crt0.o
# Programs and C library parts from OpenBSD (third_party/openbsd/README.md,
# third_party/THIRD_PARTY_NOTICES.md), built unmodified against ManiOS's
# libc. Upstream builds them without -Wextra's style warnings.
OBSD := third_party/openbsd
# Each directory under usr.bin/ and bin/ is a program, named after it and
# built from all its .c files; OBSD_EXTRA adds a program's own flags.
OBSD_TOOL_DIRS := $(wildcard $(OBSD)/usr.bin/* $(OBSD)/bin/*)
OBSD_TOOLS := $(notdir $(OBSD_TOOL_DIRS))
OBSD_CFLAGS = $(USER_CFLAGS) -I$(OBSD)/sys -I$(OBSD)/lib/libutil -Wno-sign-compare \
              -Wno-unused-parameter -Wno-maybe-uninitialized -Wno-unused-but-set-variable \
              -Wno-type-limits -Wno-pointer-sign -Wno-implicit-fallthrough \
              -Wno-missing-field-initializers \
              '-DDEF_WEAK(x)=' $(OBSD_EXTRA)
# regexec.c includes engine.c, which isn't built on its own. (ohash, from
# OpenBSD's libutil, goes in libc too: a program links only what it uses.)
LIBC_OBJECTS := $(patsubst %.c,$(BUILD)/%.o,$(wildcard libc/*.c) \
                  $(filter-out %/engine.c,$(wildcard $(OBSD)/lib/libc/*/*.c $(OBSD)/lib/libutil/*.c)))
# The 2D graphics library (M11); linked into every program, which only
# takes what it uses.
LIBGFX := $(BUILD)/desktop/libgfx/libgfx.a
LIBGFX_OBJECTS := $(patsubst %.c,$(BUILD)/%.o,$(wildcard desktop/libgfx/*.c))
# The desktop (M12, M18, docs/desktop/DESIGN.md): the window library,
# ManiDE (desktop/manide/, one program) and the applications
# (desktop/apps/, one per file), all installed in /bin.
LIBWIN := $(BUILD)/desktop/libwin/libwin.a
LIBWIN_OBJECTS := $(patsubst %.c,$(BUILD)/%.o,$(wildcard desktop/libwin/*.c))
# The widget toolkit (M23, docs/gui.md), over libwin and libgfx.
LIBUI := $(BUILD)/desktop/libui/libui.a
LIBUI_OBJECTS := $(patsubst %.c,$(BUILD)/%.o,$(wildcard desktop/libui/*.c))
USER_LIBS := $(LIBUI) $(LIBWIN) $(LIBGFX) $(LIBC)
MANIDE_OBJECTS := $(patsubst %.c,$(BUILD)/%.o,$(wildcard desktop/manide/*.c))
# ManiDOS (docs/dos.md): one program from userland/dos/, and its
# AUTOEXEC.BAT at the root of the boot disk (A:, /boot).
DOS_OBJECTS := $(patsubst %.c,$(BUILD)/%.o,$(wildcard userland/dos/*.c))
# dosrun (docs/dosrun.md): the 8086 interpreter that runs DOS programs,
# one program from userland/dosrun/.
DOSRUN_OBJECTS := $(patsubst %.c,$(BUILD)/%.o,$(wildcard userland/dosrun/*.c))
DESKTOP_APPS := $(patsubst desktop/apps/%.c,%,$(wildcard desktop/apps/*.c))
DESKTOP_BOOTFS := $(patsubst %,$(BUILD)/bootfs/bin/%,$(DESKTOP_APPS))
NETSURF_RES_NAMES := default.css quirks.css internal.css adblock.css user.css Messages SearchEngines
NETSURF_BOOTFS_RES := $(patsubst %,$(BUILD)/bootfs/share/netsurf/%,$(NETSURF_RES_NAMES))
NETSURF_BOOTFS := $(BUILD)/bootfs/bin/netsurf $(NETSURF_BOOTFS_RES)
USER_PROGRAMS := $(patsubst userland/%.c,%,$(wildcard userland/bin/*.c userland/test/*.c)) \
                 $(patsubst %,bin/%,$(OBSD_TOOLS))
USER_OBJECTS := $(patsubst %,$(BUILD)/userland/%.o,$(USER_PROGRAMS))
# The licenses of the code from BSD go with the programs built from it.
NOTICES := $(BUILD)/bootfs/etc/notices
# Programs only installed systems need (0.30.0): setup and its start-up
# script, and mkfat (install has its own copy of the formatter). They are
# in the base system; the full one -- the live CD, the smallest machines
# (7 MiB) -- leaves them out.
BASE_ONLY := $(BUILD)/bootfs/bin/setup $(BUILD)/bootfs/bin/mkfat $(BUILD)/bootfs/etc/rc.setup
ALL_BOOTFS_FILES := $(patsubst %,$(BUILD)/bootfs/%,$(USER_PROGRAMS)) \
                $(patsubst userland/%,$(BUILD)/bootfs/%,$(wildcard userland/etc/*)) \
                $(BUILD)/bootfs/bin/manide $(BUILD)/bootfs/share/manide/wallpaper \
                $(BUILD)/bootfs/share/manide/hill \
                $(BUILD)/bootfs/share/manide/startup.wav $(BUILD)/bootfs/share/manide/shutdown.wav \
                $(BUILD)/bootfs/share/manide/notify.wav $(BUILD)/bootfs/share/manide/error.wav \
                $(DESKTOP_BOOTFS) $(NETSURF_BOOTFS) $(NOTICES) \
                $(BUILD)/bootfs/bin/dos $(BUILD)/bootfs/autoexec.bat \
                $(BUILD)/bootfs/bin/dosrun \
                $(BUILD)/bootfs/test/pipeseek1
# Test programs the tests put on their own disks (0.31.0): the full system
# is close to what a 7 MiB machine can hold, and a program in the boot
# archive costs twice its size there (in the kernel and in the boot area).
TEST_DISK_ONLY := $(BUILD)/bootfs/test/ltest
BOOTFS_FILES := $(filter-out $(BASE_ONLY) $(TEST_DISK_ONLY),$(ALL_BOOTFS_FILES))
BOOTFS_OBJECT := $(BUILD)/bootfs.o
# The base system (ADR-0011, 0.30.0): the same kernel and programs
# without ManiDE and ManiDOS, which installed systems get as packages
# (manide, manidos). The ISO carries it as BASE.BIN beside the full boot
# area; the installer writes it.
BASE := $(BUILD)/base
BASE_LEFT_OUT := $(BUILD)/bootfs/bin/manide $(BUILD)/bootfs/share/manide/wallpaper \
                 $(BUILD)/bootfs/share/manide/hill \
                 $(BUILD)/bootfs/share/manide/startup.wav $(BUILD)/bootfs/share/manide/shutdown.wav \
                 $(BUILD)/bootfs/share/manide/notify.wav $(BUILD)/bootfs/share/manide/error.wav \
                 $(DESKTOP_BOOTFS) $(NETSURF_BOOTFS) $(BUILD)/bootfs/bin/desktop \
                 $(BUILD)/bootfs/etc/manide $(BUILD)/bootfs/bin/dos $(BUILD)/bootfs/autoexec.bat \
                 $(BUILD)/bootfs/bin/dosrun
BASE_FILES := $(filter-out $(BASE_LEFT_OUT) $(TEST_DISK_ONLY),$(ALL_BOOTFS_FILES))
BASE_BOOTAREA := $(BASE)/manios-base.bin
# CD_REPO=DIR (tools/mkrepo.py --cd DIR) puts the signed package
# repository on the ISO as REPO, for installing without a network.
CD_REPO ?=
# Programs for the package repository that are not part of the system
# (edit, games) live in the separate manios-apps repository, built
# against this tree.

.PHONY: all toolchain run test clean iso release test-images
# A recipe that fails leaves no half-made file behind for make to trust.
.DELETE_ON_ERROR:

all: $(KERNEL) $(ISO) $(TEST_DISK_ONLY) $(PKGHOME)

toolchain:
ifeq ($(OS),Windows_NT)
	tools\toolchain\build-i686-elf-toolchain.bat
else
	tools/toolchain/build-i686-elf-toolchain.sh
endif

# Stops GCC from turning memset/memcpy's own loops into calls to themselves.
$(BUILD)/zkt/kernel/kstring.o: CFLAGS += -fno-tree-loop-distribute-patterns

$(BUILD)/%.o: %.c
	@$(call MKDIR,$(dir $@))
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/%.o: %.S
	@$(call MKDIR,$(dir $@))
	$(CC) $(ASFLAGS) -c $< -o $@

$(BUILD)/libc/string.o: USER_CFLAGS += -fno-tree-loop-distribute-patterns

# The version is compiled in where it is shown.
$(BUILD)/zkt/kernel/main.o $(BUILD)/zkt/kernel/sysstat.o $(BUILD)/desktop/apps/about.o \
    $(BUILD)/userland/test/utest.o $(BUILD)/boot/stage2_entry.o $(BUILD)/boot/stage2.o \
    $(BUILD)/userland/bin/pkg.o: VERSION

$(BUILD)/libc/%.o: libc/%.c
	@$(call MKDIR,$(dir $@))
	$(CC) $(USER_CFLAGS) -c $< -o $@

$(BUILD)/libc/%.o: libc/%.S
	@$(call MKDIR,$(dir $@))
	$(CC) $(USER_CFLAGS) -c $< -o $@

$(BUILD)/$(OBSD)/%.o: $(OBSD)/%.c
	@$(call MKDIR,$(dir $@))
	$(CC) $(OBSD_CFLAGS) -c $< -o $@

# An OpenBSD program is linked where a userland/bin/ program would be, so
# the usual rules strip it and install it in /bin.
define OBSD_TOOL_RULE
$(BUILD)/userland/bin/$(notdir $(1)).elf: $(patsubst %.c,$(BUILD)/%.o,$(wildcard $(1)/*.c)) \
                                        $(CRT0) $(USER_LIBS) userland/user.ld
	$$(CC) $$(USER_LDFLAGS) -o $$@ $$(CRT0) $(patsubst %.c,$(BUILD)/%.o,$(wildcard $(1)/*.c)) \
	    $$(USER_LIBS)
endef
$(foreach d,$(OBSD_TOOL_DIRS),$(eval $(call OBSD_TOOL_RULE,$(d))))
# grep without zlib (-Z): OpenBSD's own switch for small builds.
$(BUILD)/$(OBSD)/usr.bin/grep/%.o: OBSD_EXTRA := -DNOZ

$(LIBC): $(LIBC_OBJECTS)
	@rm -f $@
	$(AR) rcs $@ $^

$(BUILD)/desktop/%.o: desktop/%.c
	@$(call MKDIR,$(dir $@))
	$(CC) $(USER_CFLAGS) -c $< -o $@

$(LIBGFX): $(LIBGFX_OBJECTS)
	@rm -f $@
	$(AR) rcs $@ $^

$(LIBWIN): $(LIBWIN_OBJECTS)
	@rm -f $@
	$(AR) rcs $@ $^

$(LIBUI): $(LIBUI_OBJECTS)
	@rm -f $@
	$(AR) rcs $@ $^

$(BUILD)/desktop/manide/manide.elf: $(MANIDE_OBJECTS) $(CRT0) $(USER_LIBS) userland/user.ld
	$(CC) $(USER_LDFLAGS) -o $@ $(CRT0) $(MANIDE_OBJECTS) $(USER_LIBS)

# Programs kept out of this repository add their rules in desktop/*/local.mk.
-include $(wildcard desktop/*/local.mk)

$(BUILD)/desktop/apps/%.elf: $(BUILD)/desktop/apps/%.o $(CRT0) $(USER_LIBS) userland/user.ld
	$(CC) $(USER_LDFLAGS) -o $@ $(CRT0) $< $(USER_LIBS)

$(BUILD)/bootfs/bin/manide: $(BUILD)/desktop/manide/manide.elf
	@$(call MKDIR,$(dir $@))
	$(STRIP) -o $@ $<


$(BUILD)/bootfs/share/manide/wallpaper: desktop/manide/wallpaper.mwp
	@$(call MKDIR,$(dir $@))
	cp $< $@

$(BUILD)/bootfs/share/manide/hill: desktop/manide/hill.mwp
	@$(call MKDIR,$(dir $@))
	cp $< $@

$(BUILD)/bootfs/share/manide/startup.wav: desktop/manide/startup.wav
	@$(call MKDIR,$(dir $@))
	cp $< $@

$(BUILD)/bootfs/share/manide/shutdown.wav: desktop/manide/shutdown.wav
	@$(call MKDIR,$(dir $@))
	cp $< $@

$(BUILD)/bootfs/share/manide/notify.wav: desktop/manide/notify.wav
	@$(call MKDIR,$(dir $@))
	cp $< $@

$(BUILD)/bootfs/share/manide/error.wav: desktop/manide/error.wav
	@$(call MKDIR,$(dir $@))
	cp $< $@

$(BUILD)/bootfs/bin/dos: $(BUILD)/userland/dos/dos.elf
	@$(call MKDIR,$(dir $@))
	$(STRIP) -o $@ $<

$(BUILD)/userland/dos/dos.elf: $(DOS_OBJECTS) $(CRT0) $(USER_LIBS) userland/user.ld
	$(CC) $(USER_LDFLAGS) -o $@ $(CRT0) $(DOS_OBJECTS) $(USER_LIBS)

$(BUILD)/bootfs/bin/dosrun: $(BUILD)/userland/dosrun/dosrun.elf
	@$(call MKDIR,$(dir $@))
	$(STRIP) -o $@ $<

$(BUILD)/userland/dosrun/dosrun.elf: $(DOSRUN_OBJECTS) $(CRT0) $(USER_LIBS) userland/user.ld
	$(CC) $(USER_LDFLAGS) -o $@ $(CRT0) $(DOSRUN_OBJECTS) $(USER_LIBS)

$(BUILD)/bootfs/autoexec.bat: userland/dos/autoexec.bat
	@$(call MKDIR,$(dir $@))
	cp $< $@

$(DESKTOP_BOOTFS): $(BUILD)/bootfs/bin/%: $(BUILD)/desktop/apps/%.elf
	@$(call MKDIR,$(dir $@))
	$(STRIP) -o $@ $<

include desktop/netsurf/netsurf.mk

$(BUILD)/userland/%.o: userland/%.c
	@$(call MKDIR,$(dir $@))
	$(CC) $(USER_CFLAGS) -c $< -o $@

$(BUILD)/userland/%.elf: $(BUILD)/userland/%.o $(CRT0) $(USER_LIBS) userland/user.ld
	$(CC) $(USER_LDFLAGS) -o $@ $(CRT0) $< $(USER_LIBS)

# pipeseek again, built for ABI version 1: the kernel must still give it
# what version 1 promised (zkt_abi.h; utest runs both).
$(BUILD)/libc/crt0-abi1.o: libc/crt0.S
	@$(call MKDIR,$(dir $@))
	$(CC) $(USER_CFLAGS) -DZKT_NOTE_VERSION=1 -c $< -o $@

$(BUILD)/userland/test/pipeseek1.elf: $(BUILD)/userland/test/pipeseek.o $(BUILD)/libc/crt0-abi1.o \
                                      $(USER_LIBS) userland/user.ld
	$(CC) $(USER_LDFLAGS) -o $@ $(BUILD)/libc/crt0-abi1.o $< $(USER_LIBS)

$(BUILD)/bootfs/%: $(BUILD)/userland/%.elf
	@$(call MKDIR,$(dir $@))
	$(STRIP) -o $@ $<

$(BUILD)/bootfs/etc/%: userland/etc/%
	@$(call MKDIR,$(dir $@))
	cp $< $@

ifeq ($(OS),Windows_NT)
THIRD_PARTY_SRCS := $(shell python -c "import pathlib; print(' '.join(str(p).replace('\\','/') for p in pathlib.Path('third_party').rglob('*') if p.suffix in ('.c','.h')))")
else
THIRD_PARTY_SRCS := $(shell find third_party -name '*.[ch]')
endif
$(NOTICES): tools/mknotices.py $(THIRD_PARTY_SRCS) zkt/drivers/iwi.c
	@$(call MKDIR,$(dir $@))
	python3 tools/mknotices.py $@

# Sorted names, fixed owner and timestamps: the same inputs give the
# same archive. objcopy runs inside build/ so the symbols it defines are
# _binary_bootfs_tar_start/_end; the data goes in .rodata.
$(BUILD)/bootfs.tar: $(BOOTFS_FILES)
	tar --format=ustar --sort=name --owner=0 --group=0 --numeric-owner --mtime=@0 \
	    -C $(BUILD)/bootfs -cf $@ $(patsubst $(BUILD)/bootfs/%,%,$(BOOTFS_FILES))

$(BOOTFS_OBJECT): $(BUILD)/bootfs.tar
	cd $(BUILD) && $(OBJCOPY) -I binary -O elf32-i386 -B i386 \
	    --rename-section .data=.rodata,alloc,load,readonly,data,contents bootfs.tar bootfs.o

$(KERNEL): $(OBJECTS) $(BOOTFS_OBJECT) zkt/arch/i386/linker.ld
	@$(call MKDIR,$(dir $@))
	$(LD) $(LDFLAGS) -Wl,-Map=$(BUILD)/manios-zkt.map -o $@ $(OBJECTS) $(BOOTFS_OBJECT) -lgcc

$(BUILD)/boot/%.o: boot/%.S boot/bootarea.h
	@$(call MKDIR,$(dir $@))
	$(CC) $(BOOT_CFLAGS) -c $< -o $@

$(BUILD)/boot/%.o: boot/%.c boot/bootarea.h
	@$(call MKDIR,$(dir $@))
	$(CC) $(BOOT_CFLAGS) -c $< -o $@

$(MBR): $(BUILD)/boot/mbr.o boot/sector.ld
	$(LD) -nostdlib -T boot/sector.ld -o $@ $<
	@test $$(stat -c %s $@) -eq 446 || { echo "$@: not 446 bytes"; rm -f $@; exit 1; }

$(CDBOOT): $(BUILD)/boot/cdboot.o boot/sector.ld
	$(LD) -nostdlib -T boot/sector.ld -o $@ $<
	@test $$(stat -c %s $@) -eq 2048 || { echo "$@: not 2048 bytes"; rm -f $@; exit 1; }

# PKGHOME.COM (1.0.2, repo/pkghome/pkghome.S): see PKGHOME above.
$(BUILD)/repo/pkghome.o: repo/pkghome/pkghome.S
	@$(call MKDIR,$(dir $@))
	$(CC) $(BOOT_CFLAGS) -c $< -o $@

$(PKGHOME): $(BUILD)/repo/pkghome.o repo/pkghome/com.ld
	$(LD) -nostdlib -T repo/pkghome/com.ld -o $@ $<

$(STAGE2): $(BUILD)/boot/stage2_entry.o $(BUILD)/boot/stage2.o boot/stage2.ld
	$(LD) -nostdlib -T boot/stage2.ld -o $@ $(BUILD)/boot/stage2_entry.o $(BUILD)/boot/stage2.o

$(KERNEL_STRIPPED): $(KERNEL)
	$(STRIP) -o $@ $<

$(BOOTAREA): $(MBR) $(STAGE2) $(KERNEL_STRIPPED) tools/mkbootarea.py VERSION
	python3 tools/mkbootarea.py --mbr $(MBR) --stage2 $(STAGE2) --kernel $(KERNEL_STRIPPED) \
	    --version $(VERSION) --cmdline "$(BOOT_CMDLINE)" -o $@

$(ISO): $(BOOTAREA) $(BASE_BOOTAREA) $(CDBOOT) $(MBR) tools/mkiso.py README.md LICENSE
	python3 tools/mkiso.py --bootarea $(BOOTAREA) --cdboot $(CDBOOT) --mbr $(MBR) \
	    --volume MANIOS_$(subst .,_,$(VERSION)) --file README.TXT=README.md \
	    --file LICENSE.TXT=LICENSE --file BASE.BIN=$(BASE_BOOTAREA) \
	    $(if $(CD_REPO),--dir REPO=$(CD_REPO)) -o $@

$(BASE)/bootfs.tar: $(BASE_FILES)
	@$(call MKDIR,$(BASE))
	tar --format=ustar --sort=name --owner=0 --group=0 --numeric-owner --mtime=@0 \
	    -C $(BUILD)/bootfs -cf $@ $(patsubst $(BUILD)/bootfs/%,%,$(BASE_FILES))

$(BASE)/bootfs.o: $(BASE)/bootfs.tar
	cd $(BASE) && $(OBJCOPY) -I binary -O elf32-i386 -B i386 \
	    --rename-section .data=.rodata,alloc,load,readonly,data,contents bootfs.tar bootfs.o

$(BASE)/manios-zkt.elf: $(OBJECTS) $(BASE)/bootfs.o zkt/arch/i386/linker.ld
	$(LD) $(LDFLAGS) -o $@ $(OBJECTS) $(BASE)/bootfs.o -lgcc

$(BASE_BOOTAREA): $(MBR) $(STAGE2) $(BASE)/manios-zkt.elf tools/mkbootarea.py VERSION
	$(STRIP) -o $(BASE)/manios-zkt.stripped.elf $(BASE)/manios-zkt.elf
	python3 tools/mkbootarea.py --mbr $(MBR) --stage2 $(STAGE2) \
	    --kernel $(BASE)/manios-zkt.stripped.elf --version $(VERSION) -o $@

iso: $(ISO)

# Test builds of the boot sector and stage 2 that use CHS disk reads,
# as on BIOSes without the LBA extensions (tests/install_test.py).
$(BUILD)/boot/chs/%.o: boot/%.S boot/bootarea.h
	@$(call MKDIR,$(dir $@))
	$(CC) $(BOOT_CFLAGS) -DFORCE_CHS -c $< -o $@

$(BUILD)/boot/chs/mbr.bin: $(BUILD)/boot/chs/mbr.o boot/sector.ld
	$(LD) -nostdlib -T boot/sector.ld -o $@ $<

$(BUILD)/boot/chs/stage2.bin: $(BUILD)/boot/chs/stage2_entry.o $(BUILD)/boot/stage2.o boot/stage2.ld
	$(LD) -nostdlib -T boot/stage2.ld -o $@ $(BUILD)/boot/chs/stage2_entry.o $(BUILD)/boot/stage2.o

$(BUILD)/manios-chs.bin: $(BUILD)/boot/chs/mbr.bin $(BUILD)/boot/chs/stage2.bin $(KERNEL_STRIPPED)
	python3 tools/mkbootarea.py --mbr $(BUILD)/boot/chs/mbr.bin --stage2 $(BUILD)/boot/chs/stage2.bin \
	    --kernel $(KERNEL_STRIPPED) --version $(VERSION) -o $@

# A test build that is much bigger: a 5 MiB file (etc/pad) added to its
# boot archive makes a 7 MiB kernel and a 6 MiB boot area, far past the
# 4 MiB the loader and the kernel's boot mapping allowed until 0.17.1.
# tests/install_test.py boots its CD image.
BIG := $(BUILD)/big
$(BIG)/extra/etc/pad:
	@$(call MKDIR,$(dir $@))
	python3 -c "import random, sys; sys.stdout.buffer.write(random.Random(17).randbytes(5 << 20))" > $@

$(BIG)/bootfs.tar: $(BOOTFS_FILES) $(BIG)/extra/etc/pad
	tar --format=ustar --sort=name --owner=0 --group=0 --numeric-owner --mtime=@0 \
	    -C $(BUILD)/bootfs -cf $@ $(patsubst $(BUILD)/bootfs/%,%,$(BOOTFS_FILES)) \
	    -C $(abspath $(BIG)/extra) etc/pad

$(BIG)/bootfs.o: $(BIG)/bootfs.tar
	cd $(BIG) && $(OBJCOPY) -I binary -O elf32-i386 -B i386 \
	    --rename-section .data=.rodata,alloc,load,readonly,data,contents bootfs.tar bootfs.o

$(BIG)/manios-zkt.elf: $(OBJECTS) $(BIG)/bootfs.o zkt/arch/i386/linker.ld
	$(LD) $(LDFLAGS) -o $@ $(OBJECTS) $(BIG)/bootfs.o -lgcc

$(BIG)/manios.bin: $(MBR) $(STAGE2) $(BIG)/manios-zkt.elf tools/mkbootarea.py VERSION
	$(STRIP) -o $(BIG)/manios-zkt.stripped.elf $(BIG)/manios-zkt.elf
	python3 tools/mkbootarea.py --mbr $(MBR) --stage2 $(STAGE2) \
	    --kernel $(BIG)/manios-zkt.stripped.elf --version $(VERSION) -o $@

$(BIG)/manios.iso: $(BIG)/manios.bin $(CDBOOT) $(MBR) tools/mkiso.py
	python3 tools/mkiso.py --bootarea $(BIG)/manios.bin --cdboot $(CDBOOT) --mbr $(MBR) \
	    --volume MANIOS_BIG -o $@

test-images: $(ISO) $(BUILD)/manios-chs.bin $(BIG)/manios.iso

# What a release publishes (.github/workflows/release.yml).
release: $(ISO) $(KERNEL)
	@$(call MKDIR,$(DIST))
	cp $(ISO) $(DIST)/manios-$(VERSION).iso
	cp $(KERNEL) $(DIST)/manios-$(VERSION)-kernel.elf
	cp $(NOTICES) $(DIST)/NOTICES.txt
	cd $(DIST) && sha256sum manios-$(VERSION).iso manios-$(VERSION)-kernel.elf NOTICES.txt > SHA256SUMS

run: $(KERNEL)
ifeq ($(OS),Windows_NT)
	tools\qemu-run.bat $(KERNEL)
else
	tools/qemu-run.sh $(KERNEL)
endif

test: $(KERNEL) test-images $(TEST_DISK_ONLY) $(PKGHOME)
	python3 tools/mkfont.py --check
ifeq ($(OS),Windows_NT)
	tests\boot_smoke_test.bat $(KERNEL)
else
	tests/boot_smoke_test.sh $(KERNEL)
endif
	python3 tests/install_test.py $(BUILD)
	python3 tests/base_system_test.py $(BUILD)
	python3 tests/installer_test.py $(BUILD)
	python3 tests/installer_gui_test.py $(BUILD)
	python3 tests/console_test.py $(KERNEL)
	python3 tests/openbsd_test.py $(KERNEL)
	python3 tests/net_test.py $(KERNEL)
	python3 tests/net_tcp_test.py $(KERNEL)
	python3 tests/net_listen_test.py $(KERNEL)
	python3 tests/jobs_test.py $(KERNEL)
	python3 tests/gfx_test.py $(KERNEL)
	python3 tests/vbe_test.py $(KERNEL)
	python3 tests/desktop_test.py $(KERNEL)
	python3 tests/auth_test.py
	python3 tests/shutdown_test.py
	python3 tests/hotfix_test.py
	python3 tests/wpa_host_test.py
	python3 tests/installpw_test.py
	python3 tests/ota_test.py
	python3 tests/gui_frame_test.py
	python3 tests/gui_test.py $(KERNEL)
	python3 tests/dos_test.py $(KERNEL)
	python3 tests/dosrun_host_test.py
	python3 tests/dosrun_shift_test.py
	python3 tests/dosrun_double_shift_test.py
	python3 tests/dosrun_flags32_test.py
	python3 tests/dosrun_bit_test.py
	python3 tests/dosrun_imul32_test.py
	python3 tests/dosrun_divide_test.py
	python3 tests/dosrun_cpu_audit_test.py
	python3 tests/dosrun_environment_test.py
	python3 tests/dosrun_initial_memory_test.py
	python3 tests/dosrun_handle_test.py
	python3 tests/dosrun_fast_console_test.py
	python3 tests/dosrun_time_test.py
	python3 tests/dosrun_bios_memory_test.py
	python3 tests/dosrun_seek_test.py
	python3 tests/dosrun_timer_test.py
	python3 tests/dosrun_keyboard_queue_test.py
	python3 tests/dosrun_console_line_test.py
	python3 tests/vga_wrap_test.py
	python3 tests/dosrun_operand32_test.py
	python3 tests/dosrun_aam_test.py
	python3 tests/dosrun_into_test.py
	python3 tests/dosrun_string_test.py
	python3 tests/dosrun_exec_test.py
	python3 tests/pkghome_test.py
	python3 tests/dosrun_runtime_test.py
	python3 tests/dosrun_port_test.py
	python3 tests/dosrun_device_test.py
	python3 tests/dosrun_pit_test.py
	python3 tests/dosrun_test.py $(KERNEL)
	python3 tests/driver_test.py $(KERNEL)
	python3 tests/cluster_test.py $(KERNEL)

clean:
	rm -rf $(BUILD) $(DIST)

# Keep the unstripped programs for debugging (addr2line, objdump).
.SECONDARY: $(patsubst %,$(BUILD)/userland/%.elf,$(USER_PROGRAMS)) $(USER_OBJECTS) $(CRT0) \
            $(patsubst %,$(BUILD)/desktop/apps/%.elf,$(DESKTOP_APPS)) \
            $(patsubst %,$(BUILD)/desktop/apps/%.o,$(DESKTOP_APPS)) $(BUILD)/desktop/manide/manide.elf \
            $(BUILD)/userland/dos/dos.elf $(BUILD)/userland/dosrun/dosrun.elf

-include $(OBJECTS:.o=.d) $(LIBC_OBJECTS:.o=.d) $(CRT0:.o=.d) $(USER_OBJECTS:.o=.d) \
         $(LIBGFX_OBJECTS:.o=.d) $(LIBWIN_OBJECTS:.o=.d) $(LIBUI_OBJECTS:.o=.d) $(MANIDE_OBJECTS:.o=.d) $(DOS_OBJECTS:.o=.d) $(DOSRUN_OBJECTS:.o=.d) \
         $(patsubst %,$(BUILD)/desktop/apps/%.d,$(DESKTOP_APPS))
