# vmdos: FreeDOS in virtual-8086 mode under a small 32-bit kernel.
#
#   make                 vmdos.elf (+ dos.img with RAMDISK=1; fetches FreeDOS on first use)
#   make iso             vmdos.iso: GRUB, boots on BIOS and UEFI
#   make run             QEMU, BIOS, -kernel/-initrd
#   make run-iso         QEMU, BIOS, from the ISO
#   make run-efi         QEMU, UEFI (OVMF), from the ISO
#   make efi             vmdos.efi: run straight from UEFI (no GRUB);
#                        both go in the same folder of the EFI system partition
#   make esp             esp.img: the EFI disk, also C: (EFI/BOOT/BOOTX64.EFI + FreeDOS),
#                        FAT32 (ESP_FAT=16: FAT16)
#   make run-efi-app     QEMU, UEFI (OVMF), booting esp.img (SATA)
#   make run-usb         QEMU, UEFI (OVMF), booting esp.img as a USB stick
#   make run-bios        QEMU, legacy BIOS (SeaBIOS), booting esp.img (GRUB in the MBR)
#   make net             rebuild the TCP/IP tools and VMDOSNET in net/bin with Open Watcom
#                        (WATCOM=/path, else fetched into .watcom/ on first use)
#   make desk            rebuild the desktop, dos/bin/VMDESK.EXE (Open Watcom too)
#   make watcom          just fetch Open Watcom into .watcom/
#
# FREEDOS=dir with KERNEL.SYS and COMMAND.COM (default: freedos/, fetched)
# EXTRA=dir whose contents are copied into C:\ too (games, tools)
# RAMDISK=1: also build the RAM disk dos.img and pack it (esp.img, the ISO,
#   make run) as a fallback / for c=ram. Off by default. C=ram implies it.
# DISK_MB=size of the RAM disk dos.img (default 64; at least 34 for FAT32)
# C=disk (default): C: is esp.img's FAT partition on an AHCI disk, so changes
#   are kept; ISO= files go to C:\ISOS (the first in CD drive 1). C=ram: C:
#   is dos.img in RAM (changes lost), ISO= files are loaded into RAM.
# FRESH=1: make esp.img anew (else it is updated, keeping what DOS changed)
# Every image also carries build/floppy.img, a 1.44M FreeDOS boot floppy:
#   with no C: (no disk with KERNEL.SYS vmdos can drive, no RAM disk dos.img)
#   vmdos boots it as A: rather than stopping.
# VERSION: shown by vmdos.efi and the kernel (default: git describe)
# BUILTIN=all (or "ath9k hswhdmi"): driver modules inside the kernel, started
#   at boot without VMMOD LOAD (not rtlwifi, bcm43xx, brcmsmac: their firmware is on C:).
# CPU=486: a kernel that runs on a 486 (no CMOV etc.; built in build-486/).
#   Default 686 (Pentium Pro and later). The Voodoo 3 code is always 686:
#   voodoo3 needs a P6 anyway.

FREEDOS  ?= freedos
DISK_MB  ?= 64
C        ?= disk
RAMDISK  ?=
USE_RAM  := $(if $(filter 1 yes,$(RAMDISK))$(filter ram,$(C)),1)
RAM_IMG  := $(if $(USE_RAM),dos.img)
EXTRA    ?=
FB_W     ?= 640
FB_H     ?= 480
CPU      ?= 686
ifeq ($(CPU),486)
ARCH     := -march=i486 -mtune=i486
BUILD    := build-486
else ifeq ($(CPU),686)
ARCH     := -march=i686 -mtune=generic
BUILD    := build
else
$(error CPU=$(CPU): 486 or 686)
endif
VERSION  ?= $(shell git describe --tags --match 'v*' --always --dirty 2>/dev/null || echo unknown)
FLOPPY   := $(BUILD)/floppy.img

CC       := gcc
CFLAGS   := -m32 $(ARCH) -I$(BUILD) -ffreestanding -fno-builtin -fno-pic -fno-pie \
            -fno-stack-protector -fcf-protection=none -mgeneral-regs-only \
            -fno-asynchronous-unwind-tables -fno-tree-loop-distribute-patterns \
            -O2 -fno-strict-aliasing -fno-delete-null-pointer-checks --param=min-pagesize=0 -Wall -Wextra -Wno-unused-parameter -MMD
CXXFLAGS := $(filter-out -fno-delete-null-pointer-checks,$(CFLAGS)) -fno-delete-null-pointer-checks \
            -fno-exceptions -fno-rtti -fno-threadsafe-statics -fno-use-cxa-atexit -std=gnu++17
# voodoo3: 86Box's Voodoo (src/voodoo/vid_voodoo*.c, as upstream) and the Voodoo 3 around it
VOODOO_OBJS := $(addprefix voodoo/,vid_voodoo.o vid_voodoo_banshee_blitter.o vid_voodoo_blitter.o \
              vid_voodoo_display.o vid_voodoo_fb.o vid_voodoo_fifo.o vid_voodoo_reg.o vid_voodoo_render.o \
              vid_voodoo_setup.o vid_voodoo_texture.o vid_svga.o vid_svga_render.o timer.o \
              v3card.o v3.o v3sched.o v3rom.o)
OBJS     := $(addprefix $(BUILD)/,boot.o cpu.o bootcon.o lib.o v86.o vdev.o bios.o video.o biosblob.o bootblob.o disk.o nodrive.o fat.o blk_ahci.o blk_ide.o blk_virtio.o balloon_virtio.o gpu_virtio.o gpu_dispi.o acpi.o thermal.o battery.o pvpanic.o agent.o clip.o remote.o blk_nvme.o blk_storvsc.o blk_usb.o virtio.o vmbus.o hd.o joy.o serial.o ems.o usb.o pci.o xms.o mouse.o dpmi.o mememu.o cd.o atapi.o ide.o net.o module.o builtin.o ipxnet.o dhcpc.o nic_e1000.o nic_igb.o nic_igc.o nic_rtl8139.o nic_r8169.o nic_tg3.o nic_alx.o nic_atl1c.o nic_virtio.o nic_netvsc.o nic_tulip.o nic_ne2k.o nic_pcnet.o fs9p.o xf9p.o nic_usb.o tcp9p.o ne2k.o sysinfo.o floppy.o hv.o hvvmx.o hvasm.o smp.o xbrz.o \
              audio.o sound.o gus.o sb/dsp.o sb/sbout.o sb/mpu.o sb/gmsynth.o sb/gmtables.o sb/fpmath.o \
              sb/opl.o sb/dbopl.o vpci.o es1371.o vgabios.o media.o progend.o $(VOODOO_OBJS))
# kdos (shell=kernel): DOSBox-X's DOS kernel and shell in the monitor
# (src/kdos, C++ with its own small libc; src/kdos_host.c is the monitor's
# side). It uses std::string/map/vector with libstdc++'s headers: string's
# templates are instantiated here (_GLIBCXX_ASSERTIONS turns off its extern
# templates), and the few library objects it needs (red-black trees, lists,
# dynamic_cast) are built from GCC's own sources in src/kdos/rt, with the
# CPU flags of the rest (GCC's 32-bit libstdc++.a is built for the i686).
KDOS_SRCS := $(wildcard src/kdos/*.cpp)
KDOS_OBJS := $(patsubst src/kdos/%.cpp,$(BUILD)/kdos/%.o,$(KDOS_SRCS))
KDOS_RT   := $(patsubst src/kdos/rt/%.cc,$(BUILD)/kdos/rt/%.o,$(wildcard src/kdos/rt/*.cc))
KDOS_CXXFLAGS := -m32 $(ARCH) -O2 -fno-exceptions -frtti -fno-pic -fno-pie -fno-stack-protector -fcf-protection=none \
              -mno-sse -mno-mmx -mfpmath=387 -fno-threadsafe-statics -fno-use-cxa-atexit -std=gnu++17 \
              -fno-asynchronous-unwind-tables -fno-delete-null-pointer-checks -fno-strict-aliasing \
              -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=0 -D_GLIBCXX_ASSERTIONS -w -I$(BUILD) -Isrc/kdos/compat -Isrc/kdos -MMD
$(KDOS_OBJS): $(BUILD)/version.h
$(BUILD)/kdos/%.o: src/kdos/%.cpp | $(BUILD)
	@mkdir -p $(BUILD)/kdos
	g++ $(KDOS_CXXFLAGS) -c $< -o $@
$(BUILD)/kdos/rt/%.o: src/kdos/rt/%.cc | $(BUILD)
	@mkdir -p $(BUILD)/kdos/rt
	g++ $(KDOS_CXXFLAGS) -Isrc/kdos/rt -c $< -o $@
# lwext4 (third_party/lwext4, BSD/GPLv2): ext2/3/4 for the shell's Linux
# drives (src/kdos/drive_ext4.cpp), in C with the shell's libc. An assertion
# that fails stops vmdos (assert -> kh_panic) rather than writing on.
LWEXT4_SRCS := $(wildcard third_party/lwext4/src/*.c)
LWEXT4_OBJS := $(patsubst third_party/lwext4/src/%.c,$(BUILD)/lwext4/%.o,$(LWEXT4_SRCS))
LWEXT4_CFLAGS := -m32 $(ARCH) -O2 -fno-pic -fno-pie -fno-stack-protector -fcf-protection=none -mgeneral-regs-only \
              -fno-asynchronous-unwind-tables -fno-delete-null-pointer-checks -fno-strict-aliasing -std=gnu11 \
              -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=0 -w -MMD -Ithird_party/lwext4/include \
              -DCONFIG_USE_DEFAULT_CFG=1 -DCONFIG_DEBUG_PRINTF=0 -DCONFIG_DEBUG_ASSERT=1 -DCONFIG_HAVE_OWN_ASSERT=0 \
              -DCONFIG_BLOCK_DEV_CACHE_SIZE=64 -DCONFIG_EXT4_BLOCKDEVS_COUNT=8 -DCONFIG_EXT4_MOUNTPOINTS_COUNT=8 \
              -DCONFIG_BLOCK_DEV_ENABLE_STATS=0
$(BUILD)/lwext4/%.o: third_party/lwext4/src/%.c | $(BUILD)
	@mkdir -p $(BUILD)/lwext4
	$(CC) $(LWEXT4_CFLAGS) -c $< -o $@
$(BUILD)/kdos/drive_ext4.o: KDOS_CXXFLAGS += -Ithird_party/lwext4/include -DCONFIG_USE_DEFAULT_CFG=1 \
              -DCONFIG_EXT4_BLOCKDEVS_COUNT=8 -DCONFIG_EXT4_MOUNTPOINTS_COUNT=8
# one object, with the few names its libc shares with the monitor's renamed
$(BUILD)/kdos.o: $(KDOS_OBJS) $(KDOS_RT) $(LWEXT4_OBJS)
	ld -m elf_i386 -r -o $@ $^
	objcopy --redefine-sym vsnprintf=kdos_vsnprintf --redefine-sym snprintf=kdos_snprintf \
	        --redefine-sym labs=kdos_labs --redefine-sym machine=kdos_machine $@
OBJS += $(BUILD)/kdos_host.o $(BUILD)/kdos.o

# lx9p (src/lx9p.c): ext2/3/4 partitions as 9P shares for VMDOSNET under
# FreeDOS (fs9p.cpp serves them from here). kdos.o's lwext4 is in pages that
# are the heap's without shell=kernel, so this is a second copy, built the
# same way and linked into one object with the server; only lx9p_* stay
# global (its malloc, qsort... are its own, not kdos's).
LX9P_LW := $(patsubst third_party/lwext4/src/%.c,$(BUILD)/lx9p/%.o,$(LWEXT4_SRCS))
$(BUILD)/lx9p/%.o: third_party/lwext4/src/%.c | $(BUILD)
	@mkdir -p $(BUILD)/lx9p
	$(CC) $(LWEXT4_CFLAGS) -c $< -o $@
$(BUILD)/lx9p/server.o: src/lx9p.c | $(BUILD)
	@mkdir -p $(BUILD)/lx9p
	$(CC) $(LWEXT4_CFLAGS) -fno-builtin -Wall -Wno-unused-parameter -c $< -o $@
$(BUILD)/lx9p.o: $(BUILD)/lx9p/server.o $(LX9P_LW)
	ld -m elf_i386 -r -o $@ $^
	objcopy --keep-global-symbol=lx9p_open --keep-global-symbol=lx9p_close --keep-global-symbol=lx9p_serve \
	        --keep-global-symbol=lx9p_quiesce $@
OBJS += $(BUILD)/lx9p.o

# uACPI (third_party/uacpi, MIT): the interpreter for the firmware's ACPI
# code, for VMPOWER (src/battery.c, its host side). No interrupts, no GPEs,
# no ACPI mode (UACPI_REDUCED_HARDWARE): the firmware stays in charge.
UACPI_FLAGS := -Ithird_party/uacpi/include -DUACPI_REDUCED_HARDWARE -DUACPI_SIZED_FREES
UACPI_OBJS  := $(patsubst third_party/uacpi/source/%.c,$(BUILD)/uacpi/%.o,$(wildcard third_party/uacpi/source/*.c))
$(BUILD)/uacpi/%.o: third_party/uacpi/source/%.c | $(BUILD)
	@mkdir -p $(BUILD)/uacpi
	$(CC) $(filter-out -Wall -Wextra,$(CFLAGS)) $(UACPI_FLAGS) -Os -c $< -o $@
$(BUILD)/battery.o: CFLAGS += $(UACPI_FLAGS)
OBJS += $(UACPI_OBJS)

# SBPRO's FM synth: dbopl's one-time table setup uses the x87 (opl_init saves
# and restores the FPU around it); everything that runs later is integer.
FPFLAGS  := $(filter-out -mgeneral-regs-only,$(CFLAGS)) -mfpmath=387 -mno-sse -mno-mmx
LIBGCC   := $(shell $(CC) -m32 -print-libgcc-file-name)

all: vmdos.elf $(RAM_IMG) $(FLOPPY)

# The version, for vmdos.efi and the kernel (rewritten only when it changes).
$(BUILD)/version.h: FORCE | $(BUILD)
	@echo '#define VMDOS_VERSION "$(VERSION)"' > $@.new
	@cmp -s $@.new $@ && rm $@.new || mv $@.new $@
$(BUILD)/cpu.o $(BUILD)/bootcon.o $(BUILD)/agent.o: $(BUILD)/version.h

# Which CPU the top-level outputs (vmdos.elf and what's made from it) were
# built for: switching CPU= relinks them from that CPU's build directory.
.vmdos-cpu: FORCE
	@echo $(CPU) > $@.new
	@cmp -s $@.new $@ && rm $@.new || mv $@.new $@

$(BUILD):
	mkdir -p $@

$(BUILD)/%.o: src/%.c | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/%.o: src/%.cpp | $(BUILD)
	g++ $(CXXFLAGS) -c $< -o $@

$(BUILD)/sb/%.o: src/sb/%.c | $(BUILD)
	@mkdir -p $(BUILD)/sb
	$(CC) $(CFLAGS) -c $< -o $@
$(BUILD)/sb/gmtables.o $(BUILD)/sb/fpmath.o: $(BUILD)/sb/%.o: src/sb/%.c | $(BUILD)
	@mkdir -p $(BUILD)/sb
	$(CC) $(FPFLAGS) -c $< -o $@
$(BUILD)/sb/%.o: src/sb/%.cpp | $(BUILD)
	@mkdir -p $(BUILD)/sb
	g++ $(filter-out -mgeneral-regs-only,$(CXXFLAGS)) -mfpmath=387 -mno-sse -mno-mmx -Wno-unused -Wno-switch -Wno-implicit-fallthrough -c $< -o $@

# The Voodoo code uses the x87 (v3.c saves the guest's state around it) and
# needs a Pentium Pro or later (CMOV); its own <string.h> etc. are voodoo/libc.
VOODOO_FLAGS := $(filter-out $(ARCH) -Wall -Wextra,$(FPFLAGS)) -march=i686 -mtune=generic \
              -DV3_CODEGEN -DVMDOS_V3 -DTEX_CACHE_MAX=16 -Isrc/voodoo/libc -Isrc/voodoo -w
$(BUILD)/voodoo/%.o: src/voodoo/%.c | $(BUILD)
	@mkdir -p $(BUILD)/voodoo
	$(CC) $(VOODOO_FLAGS) -c $< -o $@
# Its BIOS, built in when roms/voodoo3/3k12sd.rom is there.
V3ROM := $(wildcard roms/voodoo3/3k12sd.rom)
$(BUILD)/voodoo/v3rom.o: src/voodoo/v3rom.S $(V3ROM) | $(BUILD)
	@mkdir -p $(BUILD)/voodoo
	$(CC) -m32 $(if $(V3ROM),-DV3ROM='"$(V3ROM)"') -c $< -o $@

$(BUILD)/boot.o: src/boot.S | $(BUILD)
	$(CC) -m32 -DFB_W=$(FB_W) -DFB_H=$(FB_H) -c $< -o $@

$(BUILD)/bios.bin: src/bios.asm dos/winhook.inc | $(BUILD)
	nasm -f bin -i dos/ $< -o $@

$(BUILD)/biosblob.o: src/biosblob.S $(BUILD)/bios.bin
	$(CC) -m32 -DBIOS_BIN='"$(BUILD)/bios.bin"' -c $< -o $@

$(BUILD)/bootblob.o: src/bootblob.S $(BUILD)/fat16.bin $(BUILD)/fat32lba.bin
	$(CC) -m32 -DFAT16_BIN='"$(BUILD)/fat16.bin"' -DFAT32_BIN='"$(BUILD)/fat32lba.bin"' -c $< -o $@

# BUILTIN="ath9k hswhdmi": those modules inside the kernel, started at boot
# without VMMOD (module_builtin; modules=off skips them). Not ones that need
# firmware: that is on C:, which DOS reads. BUILTIN=all: every other one in
# modules/ (each looks for its hardware and stays out when it isn't there).
BUILTIN      ?=
MODS_NOT_ALL := rtlwifi bcm43xx brcmsmac test wifisim bcm43sim brcmsim   # firmware; for testing
BUILTIN_LIST := $(if $(filter all,$(BUILTIN)),$(filter-out $(MODS_NOT_ALL),$(patsubst modules/%/,%,$(sort $(wildcard modules/*/)))),$(BUILTIN))
BUILTIN_UP   := $(shell echo '$(BUILTIN_LIST)' | tr a-z A-Z)
BUILTIN_VMDS := $(patsubst %,$(BUILD)/modules/%.VMD,$(BUILTIN_UP))
ifneq ($(filter RTLWIFI BCM43XX BRCMSMAC,$(BUILTIN_UP)),)
$(error BUILTIN: $(filter RTLWIFI BCM43XX BRCMSMAC,$(BUILTIN_UP)) needs its firmware from C:, so VMMOD LOAD it instead)
endif
$(BUILD)/builtin.S: FORCE | $(BUILD)
	@{ echo '.section .rodata'; echo '.global builtin_modules'; echo '.balign 4'; echo 'builtin_modules:'; \
	   for m in $(BUILTIN_UP); do echo ".long n_$$m, d_$$m, e_$$m - d_$$m"; done; echo '.long 0, 0, 0'; \
	   for m in $(BUILTIN_UP); do echo "n_$$m: .asciz \"$$m\""; echo '.balign 16'; \
	     echo "d_$$m: .incbin \"$(BUILD)/modules/$$m.VMD\""; echo "e_$$m:"; done; \
	   echo '.section .note.GNU-stack,"",@progbits'; } > $@.new
	@cmp -s $@.new $@ && rm -f $@.new || mv $@.new $@
$(BUILD)/builtin.o: $(BUILD)/builtin.S $(BUILTIN_VMDS)
	$(CC) -m32 -c $< -o $@

vmdos.elf: $(OBJS) src/linker.ld .vmdos-cpu
	ld -m elf_i386 -T src/linker.ld -o $@ $(OBJS) $(LIBGCC)

$(BUILD)/fat32lba.bin: boot/boot32lb.asm boot/magic.mac | $(BUILD)
	nasm -f bin -i boot/ $< -o $@
$(BUILD)/fat16.bin: boot/boot.asm boot/magic.mac | $(BUILD)
	nasm -f bin -DISFAT16 -i boot/ $< -o $@
$(BUILD)/fat12.bin: boot/boot.asm boot/magic.mac | $(BUILD)
	nasm -f bin -DISFAT12 -i boot/ $< -o $@

$(FREEDOS)/KERNEL.SYS $(FREEDOS)/COMMAND.COM &:
	sh tools/fetch-freedos.sh $(FREEDOS)

# Rebuild C: when EXTRA names another folder or anything in it changes
# (a checksum of the listing: names may contain spaces, which make can't take).
$(BUILD)/extra.stamp: FORCE | $(BUILD)
	@{ echo "$(EXTRA)"; [ -z "$(EXTRA)" ] || find "$(EXTRA)" -printf '%p %s %T@\n' | sort; } | md5sum > $@.new
	@cmp -s $@.new $@ && rm $@.new || mv $@.new $@
FORCE:

$(BUILD)/VMSPEED.COM: dos/vmspeed.asm dos/vmapi.inc | $(BUILD)
	nasm -f bin -i dos/ $< -o $@

$(BUILD)/VMCACHE.COM: dos/vmcache.asm dos/vmapi.inc | $(BUILD)
	nasm -f bin -i dos/ $< -o $@

$(BUILD)/VMVOLUME.COM: dos/vmvolume.asm dos/vmapi.inc | $(BUILD)
	nasm -f bin -i dos/ $< -o $@

$(BUILD)/DMESG.COM: dos/dmesg.asm dos/vmapi.inc | $(BUILD)
	nasm -f bin -i dos/ $< -o $@

$(BUILD)/LSPCI.COM: dos/lsdev.asm dos/vmapi.inc | $(BUILD)
	nasm -f bin -i dos/ -DLSPCI $< -o $@

$(BUILD)/LSUSB.COM: dos/lsdev.asm dos/vmapi.inc | $(BUILD)
	nasm -f bin -i dos/ -DLSUSB $< -o $@

$(BUILD)/VMPOWER.COM: dos/vmpower.asm dos/vmapi.inc | $(BUILD)
	nasm -f bin -i dos/ $< -o $@

$(BUILD)/VMTEMP.COM: dos/vmtemp.asm dos/vmapi.inc | $(BUILD)
	nasm -f bin -i dos/ $< -o $@

$(BUILD)/VMJOY.COM: dos/vmjoy.asm dos/vmapi.inc | $(BUILD)
	nasm -f bin -i dos/ $< -o $@

$(BUILD)/VMSHOT.COM: dos/vmshot.asm dos/vmapi.inc | $(BUILD)
	nasm -f bin -i dos/ $< -o $@

$(BUILD)/VMRES.COM: dos/vmres.asm | $(BUILD)
	nasm -f bin $< -o $@

$(BUILD)/VMSB.COM: dos/vmsb.asm dos/vmapi.inc | $(BUILD)
	nasm -f bin -i dos/ $< -o $@

$(BUILD)/VMMIC.COM: dos/vmmic.asm dos/vmapi.inc | $(BUILD)
	nasm -f bin -i dos/ $< -o $@

$(BUILD)/VMHV.COM: dos/vmhv.asm | $(BUILD)
	nasm -f bin $< -o $@

$(BUILD)/REBOOT.COM: dos/reboot.asm | $(BUILD)
	nasm -f bin $< -o $@

$(BUILD)/POWEROFF.COM: dos/reboot.asm | $(BUILD)
	nasm -f bin -DPOWEROFF $< -o $@

$(BUILD)/hvasm.o: src/hvasm.S | $(BUILD)
	$(CC) -m32 -c $< -o $@

$(BUILD)/VMCD.SYS: dos/vmcd.asm dos/vmapi.inc dos/dostabs.inc | $(BUILD)
	nasm -f bin -i dos/ $< -o $@

$(BUILD)/VMCD.COM: dos/vmcdtool.asm dos/vmapi.inc | $(BUILD)
	nasm -f bin -i dos/ $< -o $@

$(BUILD)/VMPKT.COM: dos/vmpkt.asm dos/vmapi.inc | $(BUILD)
	nasm -f bin -i dos/ $< -o $@

$(BUILD)/PKTTEST.COM: tests/pkttest.asm | $(BUILD)
	nasm -f bin $< -o $@

$(BUILD)/SERTEST.COM: tests/sertest.asm | $(BUILD)
	nasm -f bin $< -o $@

$(BUILD)/IPXTEST.COM: tests/ipxtest.asm | $(BUILD)
	nasm -f bin $< -o $@

$(BUILD)/VMNIC.COM: dos/vmnic.asm dos/vmapi.inc | $(BUILD)
	nasm -f bin -i dos/ $< -o $@
$(BUILD)/VMMOD.COM: dos/vmmod.asm dos/vmapi.inc | $(BUILD)
	nasm -f bin -i dos/ $< -o $@

$(BUILD)/VMIPX.COM: dos/vmipx.asm dos/vmapi.inc | $(BUILD)
	nasm -f bin -i dos/ $< -o $@

$(BUILD)/VMFD.COM: dos/vmfd.asm dos/vmapi.inc | $(BUILD)
	nasm -f bin -i dos/ $< -o $@

$(BUILD)/VMHD.SYS: dos/vmhd.asm dos/vmapi.inc dos/dostabs.inc | $(BUILD)
	nasm -f bin -i dos/ $< -o $@

$(BUILD)/VMHD.COM: dos/vmhdtool.asm dos/vmapi.inc | $(BUILD)
	nasm -f bin -i dos/ $< -o $@

$(BUILD)/SHSUCDX.COM: third_party/shsucd/shsucdx.nsm | $(BUILD)
	nasm -O9 -w-all -Di8086 -i third_party/shsucd/ $< -o $@   # 8086 build: assembles with any NASM

$(BUILD)/SUBST.COM: dos/subst.asm | $(BUILD)
	nasm -f bin $< -o $@

$(BUILD)/VMXMS.SYS: dos/vmxms.asm dos/winhook.inc | $(BUILD)
	nasm -f bin -i dos/ $< -o $@

$(BUILD)/VMEMS.SYS: dos/vmems.asm | $(BUILD)
	nasm -f bin $< -o $@

# C:\ root: FreeDOS and the two configuration files; vmdos's tools and
# drivers go in C:\VMDOS (on the PATH).
VMDOS_FILES := $(BUILD)/VMCACHE.COM $(BUILD)/VMXMS.SYS $(BUILD)/VMEMS.SYS $(BUILD)/VMCD.SYS $(BUILD)/VMCD.COM $(BUILD)/VMFD.COM $(BUILD)/VMHD.SYS $(BUILD)/VMHD.COM $(BUILD)/VMSPEED.COM $(BUILD)/VMVOLUME.COM $(BUILD)/VMPOWER.COM $(BUILD)/VMTEMP.COM $(BUILD)/VMJOY.COM $(BUILD)/VMSHOT.COM $(BUILD)/VMRES.COM $(BUILD)/VMSB.COM $(BUILD)/VMMIC.COM $(BUILD)/VMHV.COM $(BUILD)/DMESG.COM $(BUILD)/LSPCI.COM $(BUILD)/LSUSB.COM $(BUILD)/VMPKT.COM $(BUILD)/VMIPX.COM $(BUILD)/VMNIC.COM $(BUILD)/VMMOD.COM $(BUILD)/PKTTEST.COM $(BUILD)/IPXTEST.COM $(BUILD)/SERTEST.COM $(BUILD)/SHSUCDX.COM $(BUILD)/REBOOT.COM $(BUILD)/POWEROFF.COM \
               third_party/ctmouse/CTMOUSE.COM third_party/himemx/HIMEMX.EXE third_party/jemm/JEMM386.EXE \
               third_party/doslfn/DOSLFN.COM third_party/doslfn/CP437UNI.TBL \
               dos/bin/EDIT.EXE dos/bin/TREE.EXE dos/bin/ZCOPY.EXE $(BUILD)/SUBST.COM \
	       third_party/fsck/bin/FSCK.EXE \
               $(addprefix third_party/dosutils/bin/,ATTRIB.COM CHOICE.EXE DELTREE.COM FDISK.EXE FIND.EXE FORMAT.EXE LABEL.EXE MEM.EXE \
                 MKEYB.EXE MORE.EXE MOVE.EXE NANSI.SYS SORT.EXE XCOPY.EXE)
# On C: only (the boot floppy has no room): LESS (DJGPP, needs DPMI), ZIP, UNZIP
C_ONLY_FILES := $(addprefix third_party/dosutils/bin/,LESS.EXE ZIP.EXE UNZIP.EXE)
# The desktop (dos/desk): DESK starts it. VMDESK.EXE is committed prebuilt; make desk
C_ONLY_FILES += dos/bin/VMDESK.EXE dos/desk/DESK.BAT
# CWSDPMI r7: DJGPP programs' DPMI host in VMHV, where vmdos's own isn't: third_party/cwsdpmi/README.vmdos
C_ONLY_FILES += third_party/cwsdpmi/CWSDPMI.EXE third_party/cwsdpmi/CWSDPMI.DOC
# FSCK (FreeBSD fsck_msdosfs, DJGPP): third_party/fsck/README.vmdos
C_ONLY_FILES += third_party/fsck/bin/FSCK.EXE
# SCANDISK, DEFRAG (dos/scandisk, DJGPP): committed prebuilt; tools/build-scandisk.sh
C_ONLY_FILES += dos/bin/SCANDISK.EXE dos/bin/DEFRAG.EXE
# Vim (DJGPP) and vi; its _VIMRC and a few runtime files (VIM74\) next to it
VIM_RT := $(shell cd third_party/vim/RT && find . -type f | sed 's|^./||' | sort)
C_ONLY_FILES += third_party/vim/bin/VIM.EXE third_party/vim/bin/VI.BAT
# GNU bash 5.3 (DJGPP, with fork and pipes for DOS): third_party/bash/README.vmdos.
# Built from source into deps/ (see "bash and the Unix tools" below); UNIX= leaves
# it and the tools out.
UNIX ?= 1
C_ONLY_FILES += $(if $(UNIX),deps/bash/BASH.EXE)
# Felix BASIC (DJGPP) in its own folder, C:\VMDOS\BASIC; BASIC.BAT (C:\VMDOS,
# on the PATH) starts it: third_party/felixbasic/README.vmdos
C_ONLY_FILES += third_party/felixbasic/bin/BASIC.BAT
FELIX_FILES  := third_party/felixbasic/bin/FELIXBAS.EXE third_party/felixbasic/README.vmdos third_party/felixbasic/LICENSE.md
C_ONLY_DEPS  := $(C_ONLY_FILES) $(addprefix third_party/vim/RT/,$(VIM_RT)) $(FELIX_FILES)
C_ONLY_MAP   := $(foreach f,$(VIM_RT),third_party/vim/RT/$(f)=VMDOS/$(f))
C_ONLY_MAP   += third_party/felixbasic/bin/FELIXBAS.EXE=VMDOS/BASIC/FELIXBAS.EXE \
                third_party/felixbasic/README.vmdos=VMDOS/BASIC/README.TXT third_party/felixbasic/LICENSE.md=VMDOS/BASIC/LICENSE.TXT
# The Unix tools for bash (ls, cp, grep, sed, find, ...: suckless sbase, DJGPP)
# in C:\BIN, last on DOS's PATH and first on bash's: third_party/sbase/README.vmdos
SBASE_BIN    := $(if $(UNIX),$(addprefix deps/sbase/,$(addsuffix .EXE,$(shell grep -v '^\#' third_party/sbase/TOOLS | tr a-z A-Z))))
C_ONLY_DEPS  += $(SBASE_BIN)
C_ONLY_MAP   += $(foreach f,$(SBASE_BIN),$(f)=BIN/$(notdir $(f)))
# GNU awk (DJGPP), as GAWK and AWK, in C:\BIN too: third_party/gawk/README.vmdos
GAWK_BIN     := $(if $(UNIX),deps/gawk/GAWK.EXE deps/gawk/AWK.EXE)
C_ONLY_DEPS  += $(GAWK_BIN)
C_ONLY_MAP   += $(foreach f,$(GAWK_BIN),$(f)=BIN/$(notdir $(f)))
# gzip, bzip2 and xz (DJGPP), each with its gunzip/zcat names, in C:\BIN too;
# tar -z, -j and -J use them: third_party/gzip, bzip2 and xz/README.vmdos
COMPRESS_BIN := $(if $(UNIX),$(addprefix deps/gzip/,GZIP.EXE GUNZIP.EXE ZCAT.EXE) \
                  $(addprefix deps/bzip2/,BZIP2.EXE BUNZIP2.EXE BZCAT.EXE) \
                  $(addprefix deps/xz/,XZ.EXE UNXZ.EXE XZCAT.EXE))
C_ONLY_DEPS  += $(COMPRESS_BIN)
C_ONLY_MAP   += $(foreach f,$(COMPRESS_BIN),$(f)=BIN/$(notdir $(f)))
# Info-ZIP UnZip 6.0 built with DJGPP (long file names, Unix paths: unzip -d
# /tmp/x) as UNZIP in C:\BIN, so bash finds it before C:\VMDOS's 16-bit one
# (8.3 names only), which DOS's PATH still finds first: third_party/unzip/README.vmdos
UNZIP_BIN    := $(if $(UNIX),deps/unzip/UNZIP.EXE)
C_ONLY_DEPS  += $(UNZIP_BIN)
C_ONLY_MAP   += $(foreach f,$(UNZIP_BIN),$(f)=BIN/$(notdir $(f)))
# /bin/sh: bash again as C:\BIN\SH.EXE (DOS has no links); run as sh it is
# bash's POSIX mode, as on systems where /bin/sh is bash
C_ONLY_MAP   += $(if $(UNIX),deps/bash/BASH.EXE=BIN/SH.EXE)
# e2fsprogs (DJGPP): E2FSCK, MKE2FS and RESIZE2F (resize2fs) for the Linux file
# systems on vmdos's disks (LX1, LX2 ... as EXT4 lists them), in C:\VMDOS\EXT4
# (on the PATH): third_party/e2fsprogs/README.vmdos. EXT4TOOLS= leaves them out.
# In the vmdos shell mkfs.ext4, fsck.ext4 (and ext2, ext3) are aliases of them.
EXT4TOOLS ?= 1
# Their names are Linux's where DOS has long names (the vmdos shell, DOSLFN):
# e2fsck.exe, mke2fs.exe, resize2fs.exe; 8.3 without: E2FSCK, MKE2FS, RESIZE2F.
E2FS_BIN     := $(if $(EXT4TOOLS),$(addprefix deps/e2fsprogs/,E2FSCK.EXE MKE2FS.EXE RESIZE2F.EXE))
E2FS_LONG    := E2FSCK.EXE=e2fsck.exe MKE2FS.EXE=mke2fs.exe RESIZE2F.EXE=resize2fs.exe
C_ONLY_DEPS  += $(E2FS_BIN) $(if $(EXT4TOOLS),third_party/e2fsprogs/README.vmdos)
C_ONLY_MAP   += $(foreach f,$(E2FS_BIN),$(f)=VMDOS/EXT4/$(patsubst $(notdir $(f))=%,%,$(filter $(notdir $(f))=%,$(E2FS_LONG)))) \
                $(if $(EXT4TOOLS),third_party/e2fsprogs/README.vmdos=VMDOS/EXT4/README.TXT)
# OpenSSH's ssh, sftp and scp (DJGPP, on vmdos's own TCP) in C:\VMDOS\NET:
# third_party/openssh/README.vmdos
C_ONLY_DEPS  += $(addprefix third_party/openssh/bin/,SSH.EXE SFTP.EXE SCP.EXE)
C_ONLY_MAP   += $(foreach f,SSH.EXE SFTP.EXE SCP.EXE,third_party/openssh/bin/$(f)=VMDOS/NET/$(f))
# FLT, Felix Terminal (SSH terminal: Sixel, Kitty, VT100) in C:\VMDOS\NET:
# third_party/flt/README.vmdos
C_ONLY_DEPS  += third_party/flt/FLT.EXE
C_ONLY_MAP   += third_party/flt/FLT.EXE=VMDOS/NET/FLT.EXE

# Felix Chirp
C_ONLY_DEPS  += third_party/flt/CHIRP.EXE
C_ONLY_MAP   += third_party/flt/CHIRP.EXE=VMDOS/CHIRP.EXE

# DOSBox (DJGPP, for CPU-timed games) in its own folder, C:\VMDOS\DOSBOX;
# DOSBOX.BAT (C:\VMDOS, on the PATH) starts it: third_party/dosbox/README.vmdos
C_ONLY_DEPS  += third_party/dosbox/bin/DOSBOX.EXE third_party/dosbox/bin/DOSBOX.BAT \
                third_party/dosbox/README.vmdos third_party/dosbox/COPYING
C_ONLY_MAP   += third_party/dosbox/bin/DOSBOX.BAT=VMDOS/DOSBOX.BAT \
                third_party/dosbox/bin/DOSBOX.EXE=VMDOS/DOSBOX/DOSBOX.EXE \
                third_party/dosbox/README.vmdos=VMDOS/DOSBOX/README.TXT \
                third_party/dosbox/COPYING=VMDOS/DOSBOX/COPYING.TXT

# WGET (DJGPP, mbedTLS, ssh's socket layer: tools/build-wget.sh) in C:\VMDOS\NET
# when it's been built, with the certificate authorities it checks https against
WGET_EXE     := $(wildcard third_party/wget/bin/WGET.EXE)
# curl the same way (tools/build-curl.sh), with the same CAs
CURL_EXE     := $(wildcard third_party/curl/bin/CURL.EXE)
C_ONLY_DEPS  += $(CURL_EXE)
C_ONLY_MAP   += $(if $(CURL_EXE),$(CURL_EXE)=VMDOS/NET/CURL.EXE)
C_ONLY_DEPS  += $(WGET_EXE) third_party/cacert/CACERT.PEM
C_ONLY_MAP   += $(if $(WGET_EXE),$(WGET_EXE)=VMDOS/NET/WGET.EXE) third_party/cacert/CACERT.PEM=VMDOS/NET/CACERT.PEM
# The openssl command (OpenSSL 3, DJGPP, ssh's socket layer: tools/build-openssl.sh)
# in C:\VMDOS\NET with its OPENSSL.CNF: third_party/openssl/README.vmdos
OPENSSL_EXE  := $(wildcard third_party/openssl/bin/OPENSSL.EXE)
C_ONLY_DEPS  += $(OPENSSL_EXE) $(if $(OPENSSL_EXE),third_party/openssl/OPENSSL.CNF)
C_ONLY_MAP   += $(if $(OPENSSL_EXE),$(OPENSSL_EXE)=VMDOS/NET/OPENSSL.EXE third_party/openssl/OPENSSL.CNF=VMDOS/NET/OPENSSL.CNF)
# Lynx, the text web browser (DJGPP, OpenSSL, PDCurses, ssh's socket layer:
# tools/build-lynx.sh) in C:\VMDOS\NET with its LYNX.CFG: third_party/lynx/README.vmdos
LYNX_EXE     := $(wildcard third_party/lynx/bin/LYNX.EXE)
C_ONLY_DEPS  += $(LYNX_EXE) $(if $(LYNX_EXE),third_party/lynx/LYNX.CFG)
C_ONLY_MAP   += $(if $(LYNX_EXE),$(LYNX_EXE)=VMDOS/NET/LYNX.EXE third_party/lynx/LYNX.CFG=VMDOS/NET/LYNX.CFG)
# loadable modules (VMMOD LOAD name) in C:\LIB\MODULES, a folder for each kind
# (NIC, WIFI, VIDEO, ...: VMMOD looks in every folder there), firmware for
# them in C:\LIB\FIRMWARE
C_ONLY_DEPS  += $(BUILD)/modules/ATH9K.VMD $(BUILD)/modules/RTLWIFI.VMD $(BUILD)/modules/BCM43XX.VMD $(BUILD)/modules/BRCMSMAC.VMD $(BUILD)/modules/HSWHDMI.VMD $(BUILD)/modules/NVHDMI.VMD $(BUILD)/modules/RADHDMI.VMD $(BUILD)/modules/BSWHDMI.VMD $(BUILD)/modules/SKLHDMI.VMD $(BUILD)/modules/SNBHDMI.VMD dos/lib/FIRMWARE.TXT
C_ONLY_MAP   += $(BUILD)/modules/ATH9K.VMD=LIB/MODULES/WIFI/ATH9K.VMD dos/lib/FIRMWARE.TXT=LIB/FIRMWARE/README.TXT \
                $(BUILD)/modules/RTLWIFI.VMD=LIB/MODULES/WIFI/RTLWIFI.VMD \
                $(BUILD)/modules/BCM43XX.VMD=LIB/MODULES/WIFI/BCM43XX.VMD \
                $(BUILD)/modules/BRCMSMAC.VMD=LIB/MODULES/WIFI/BRCMSMAC.VMD \
                $(BUILD)/modules/HSWHDMI.VMD=LIB/MODULES/VIDEO/HSWHDMI.VMD \
                $(BUILD)/modules/NVHDMI.VMD=LIB/MODULES/VIDEO/NVHDMI.VMD \
                $(BUILD)/modules/RADHDMI.VMD=LIB/MODULES/VIDEO/RADHDMI.VMD \
                $(BUILD)/modules/BSWHDMI.VMD=LIB/MODULES/VIDEO/BSWHDMI.VMD \
                $(BUILD)/modules/SKLHDMI.VMD=LIB/MODULES/VIDEO/SKLHDMI.VMD \
                $(BUILD)/modules/SNBHDMI.VMD=LIB/MODULES/VIDEO/SNBHDMI.VMD
# Firmware put on C: as it is: dos/lib/firmware/<Linux path>, uncompressed
# (e.g. dos/lib/firmware/rtlwifi/rtl8723befw_36.bin -> C:\LIB\FIRMWARE\rtlwifi\...)
FIRMWARE_FILES := $(shell find dos/lib/firmware -type f ! -name '* *' 2>/dev/null)
C_ONLY_DEPS  += $(FIRMWARE_FILES)
C_ONLY_MAP   += $(foreach f,$(FIRMWARE_FILES),$(f)=LIB/FIRMWARE/$(patsubst dos/lib/firmware/%,%,$(f)))
# UPGRADE: gets the newest release from GitHub (bash, so with UNIX only). It
# tells the files you edited by VMDOS\DEFAULTS, a copy of each as released,
# and a 486 build by CPU.TXT.
DEFAULTS     := dos/AUTOEXEC.BAT=AUTOEXEC.DEF dos/KDOSEXEC.BAT=KDOSEXEC.DEF dos/FDCONFIG.SYS=FDCONFIG.DEF \
                dos/STARTNET.BAT=STARTNET.DEF $(BUILD)/vmdos.cfg=VMDOSCFG.DEF third_party/vim/RT/_VIMRC=_VIMRC.DEF \
                $(if $(LYNX_EXE),third_party/lynx/LYNX.CFG=LYNX.DEF) $(if $(OPENSSL_EXE),third_party/openssl/OPENSSL.CNF=OPENSSL.DEF)
$(BUILD)/CPU.TXT: | $(BUILD)
	@echo $(CPU) > $@
C_ONLY_DEPS  += $(if $(UNIX),dos/UPGRADE.SH dos/UPGRADE.BAT) $(BUILD)/CPU.TXT $(BUILD)/vmdos.cfg
C_ONLY_MAP   += $(if $(UNIX),dos/UPGRADE.SH=VMDOS/UPGRADE.SH dos/UPGRADE.BAT=VMDOS/UPGRADE.BAT) $(BUILD)/CPU.TXT=VMDOS/CPU.TXT \
                $(foreach d,$(DEFAULTS),$(firstword $(subst =, ,$(d)))=VMDOS/DEFAULTS/$(lastword $(subst =, ,$(d))))
# TCP/IP (IPv4 + IPv6) and the DOSBox IPX bridge, in C:\VMDOS\NET: built with
# Open Watcom on mTCP (make net), committed prebuilt in net/bin.
NET_FILES := net/bin/VMTCP.EXE net/bin/DHCP.EXE net/bin/PING.EXE net/bin/NSLOOKUP.EXE net/bin/NTPDATE.EXE net/bin/VMIPXBOX.EXE \
             net/bin/VMDOSNET.EXE net/bin/VMWIFI.EXE \
             dos/net/VMTCP.CFG     # the default settings (kept when esp.img is updated)
DOS_DEPS  := $(FREEDOS)/KERNEL.SYS $(FREEDOS)/COMMAND.COM dos/FDCONFIG.SYS dos/AUTOEXEC.BAT dos/KDOSEXEC.BAT dos/STARTNET.BAT dos/README.TXT $(VMDOS_FILES) $(NET_FILES) $(C_ONLY_DEPS)
DOS_FILES := $(FREEDOS)/KERNEL.SYS $(FREEDOS)/COMMAND.COM dos/FDCONFIG.SYS dos/AUTOEXEC.BAT dos/KDOSEXEC.BAT dos/STARTNET.BAT dos/README.TXT \
             $(foreach f,$(VMDOS_FILES) $(C_ONLY_FILES),$(f)=VMDOS/$(notdir $(f))) $(foreach f,$(NET_FILES),$(f)=VMDOS/NET/$(notdir $(f))) \
             $(C_ONLY_MAP)

# The fallback boot floppy (A:): FreeDOS and vmdos's tools, configured for A:.
FLOPPY_FILES := $(FREEDOS)/KERNEL.SYS $(FREEDOS)/COMMAND.COM dos/floppy/FDCONFIG.SYS dos/floppy/AUTOEXEC.BAT dos/floppy/STARTNET.BAT \
                $(foreach f,$(VMDOS_FILES),$(f)=VMDOS/$(notdir $(f))) $(foreach f,$(NET_FILES),$(f)=VMDOS/NET/$(notdir $(f)))
$(FLOPPY): $(BUILD)/fat12.bin $(VMDOS_FILES) $(NET_FILES) $(FREEDOS)/KERNEL.SYS $(FREEDOS)/COMMAND.COM dos/floppy/FDCONFIG.SYS \
           dos/floppy/AUTOEXEC.BAT dos/floppy/STARTNET.BAT tools/mkfloppy.py
	python3 tools/mkfloppy.py $@ $(BUILD)/fat12.bin $(FLOPPY_FILES)

dos.img: $(BUILD)/fat32lba.bin $(BUILD)/fat16.bin $(DOS_DEPS) tools/mkdisk.py $(BUILD)/extra.stamp
	python3 tools/mkdisk.py --boot16=$(BUILD)/fat16.bin $@ $(DISK_MB) $(BUILD)/fat32lba.bin $(DOS_FILES) \
	    $(if $(EXTRA),"--contents=$(EXTRA)")

# grub-mkrescue (Debian/Ubuntu) or grub2-mkrescue (Fedora/RHEL/openSUSE).
GRUB_MKRESCUE ?= $(firstword $(shell command -v grub-mkrescue grub2-mkrescue 2>/dev/null))

# ISO="game.iso disc2.iso": CD-ROM images (no spaces in the names). C=disk:
# copied to C:\ISOS under 8.3 names, the first one in drive 1 at boot (cd=);
# VMCD 1 C:\ISOS\OTHER.ISO changes the disc while running. C=ram: held in
# RAM as boot modules, one drive each; VMCD 1 2 swaps.
ISO_MB   := $(if $(ISO),$(shell du -cm $(ISO) | tail -1 | cut -f1),0)
space    := $(empty) $(empty)
iso83     = $(shell n=$$(basename "$(1)"); b=$${n%.*}; echo "$$b" | tr a-z A-Z | tr -cd 'A-Z0-9_-' | cut -c1-8).ISO
ISO_C    := $(foreach f,$(ISO),$(f)=ISOS/$(call iso83,$(f)))
ISO_RAM  := $(if $(filter ram,$(C)),$(ISO))
KARGS_ALL = $(strip $(KARGS) $(if $(filter ram,$(C)),c=ram,$(if $(ISO),cd=/ISOS/$(call iso83,$(firstword $(ISO))))))

iso: vmdos.iso
# KARGS: kernel command line for the ISO's GRUB entry (e.g. KARGS="debug=2 audio=ac97").
$(BUILD)/grub.cfg: grub.cfg FORCE | $(BUILD)
	@sed 's|multiboot /boot/vmdos.elf|multiboot /boot/vmdos.elf $(KARGS_ALL)|' $< > $@.new
	@$(if $(USE_RAM),true,sed -i 's|module /boot/dos.img.gz dos.img|module /boot/floppy.img floppy.img|' $@.new)
	@for f in $(ISO_RAM); do n=$$(basename $$f); sed -i "/^}/i\    module /boot/cd/$$n $$n" $@.new; done
	@cmp -s $@.new $@ && rm $@.new || mv $@.new $@

vmdos.iso: vmdos.elf $(RAM_IMG) $(FLOPPY) $(BUILD)/grub.cfg $(ISO_RAM)
	@test -n "$(GRUB_MKRESCUE)" || { echo "grub-mkrescue / grub2-mkrescue not found."; \
	  echo "  Debian/Ubuntu: sudo apt install grub-common grub-pc-bin grub-efi-amd64-bin xorriso mtools"; \
	  echo "  Fedora:        sudo dnf install grub2-tools-extra grub2-pc-modules grub2-efi-x64-modules xorriso mtools"; \
	  echo "Or skip GRUB: make efi / make esp"; exit 1; }
	rm -rf $(BUILD)/iso && mkdir -p $(BUILD)/iso/boot/grub
	cp vmdos.elf $(BUILD)/iso/boot/
	$(if $(USE_RAM),gzip -9c dos.img > $(BUILD)/iso/boot/dos.img.gz,cp $(FLOPPY) $(BUILD)/iso/boot/floppy.img)
	$(if $(MEMDISK),cp $(FLOPPY) $(BUILD)/iso/boot/floppy.img; cp $(MEMDISK) $(BUILD)/iso/boot/memdisk)
	cp $(BUILD)/grub.cfg $(BUILD)/iso/boot/grub/grub.cfg
	$(if $(ISO_RAM),mkdir -p $(BUILD)/iso/boot/cd && cp $(ISO_RAM) $(BUILD)/iso/boot/cd/)
	$(GRUB_MKRESCUE) -o $@ $(BUILD)/iso

# ---- UEFI application (gnu-efi): efi/loader.c with the kernel embedded ----
EFI_INC  ?= $(firstword $(wildcard /usr/include/efi))
EFI_CRT0 ?= $(firstword $(shell find /usr/lib /usr/lib64 \( -name 'crt0-efi-x86_64.o' -o -path '*gnuefi*x64*crt0.o' \) 2>/dev/null))
EFI_LDS  ?= $(firstword $(shell find /usr/lib /usr/lib64 \( -name 'elf_x86_64_efi.lds' -o -name 'elf_x64_efi.lds' \) 2>/dev/null))
EFI_LIBS ?= $(shell find /usr/lib /usr/lib64 \( -name libgnuefi.a -o -name libefi.a \) 2>/dev/null | sort -u)
EFI_CFLAGS := -I$(EFI_INC) -I$(EFI_INC)/x86_64 -I$(BUILD)/efi -I$(BUILD) -fpic -ffreestanding -fno-stack-protector \
              -fno-stack-check -fshort-wchar -mno-red-zone -maccumulate-outgoing-args -O2 -Wall

efi: vmdos.efi $(RAM_IMG) $(FLOPPY)

$(BUILD)/efi/kernel.bin $(BUILD)/efi/kernel_layout.h: vmdos.elf
	mkdir -p $(BUILD)/efi
	objcopy -O binary vmdos.elf $(BUILD)/efi/kernel.bin
	@nm vmdos.elf | awk '/ __kernel_start$$/ {print "#define KERNEL_BASE 0x" $$1} \
	                     / __image_end$$/    {print "#define KERNEL_END 0x" $$1} \
	                     / _start$$/         {print "#define KERNEL_ENTRY 0x" $$1}' > $(BUILD)/efi/kernel_layout.h
	@test $$(grep -c define $(BUILD)/efi/kernel_layout.h) = 3 || { echo "kernel layout symbols missing"; exit 1; }

vmdos.efi: efi/loader.c efi/tramp.S efi/image.S $(BUILD)/efi/kernel.bin $(BUILD)/efi/kernel_layout.h $(BUILD)/version.h
	@test -n "$(EFI_CRT0)" -a -n "$(EFI_LDS)" || { echo "gnu-efi not found (Debian/Ubuntu: gnu-efi, Fedora: gnu-efi-devel)"; exit 1; }
	gcc $(EFI_CFLAGS) -c efi/loader.c -o $(BUILD)/efi/loader.o
	gcc -c efi/tramp.S -o $(BUILD)/efi/tramp.o
	gcc -c -DKERNEL_BIN='"$(BUILD)/efi/kernel.bin"' efi/image.S -o $(BUILD)/efi/image.o
	ld -nostdlib -znocombreloc -shared -Bsymbolic -T $(EFI_LDS) $(EFI_CRT0) \
	   $(BUILD)/efi/loader.o $(BUILD)/efi/tramp.o $(BUILD)/efi/image.o $(EFI_LIBS) $(EFI_LIBS) -o $(BUILD)/efi/vmdos.so
	objcopy -j .text -j .sdata -j .data -j .rodata -j .dynamic -j .dynsym -j .rel -j .rela \
	        -j '.rel.*' -j '.rela.*' -j .reloc -O efi-app-x86_64 --subsystem=10 $(BUILD)/efi/vmdos.so $@

# esp.img: the EFI system partition, also C:, bootable both ways:
#  - UEFI: EFI/BOOT/BOOTX64.EFI is GRUB (x86_64-efi), which chainloads
#    EFI/vmdos/vmdos.efi (KARGS in EFI/vmdos/vmdos.cfg, dos.img next to it
#    with RAMDISK=1);
#  - legacy BIOS: GRUB (i386-pc) in the MBR and the gap before the
#    partition, which boots boot/vmdos.elf (Multiboot).
# Both read boot/grub/grub.cfg, which picks the entry for the platform and
# then reads boot/grub/custom.cfg if you made one (your own menu entries;
# never overwritten; with it, the menu waits 5 s). GRUB=0 (or no GRUB tools):
# UEFI only, vmdos.efi as BOOTX64.EFI. Updated in place unless FRESH=1.
ESP_FREE ?= 256
# ESP_FAT=32 (default): esp.img's partition is FAT32, its clusters as big as
# its size allows (16 KiB at 2000 MB), so it can be grown to fill a big USB
# stick and hold files past 2 GiB. ESP_FAT=16: FAT16 (at most ~4 GB), as
# before, for DOSes that don't know FAT32 (MS-DOS 6.22 booting from C:).
ESP_FAT  ?= 32
EXTRA_MB := $(if $(EXTRA),$(shell du -sm "$(EXTRA)" | cut -f1),0)
ESP_MB   ?= $(shell echo $$(( $(DISK_MB) + $(EXTRA_MB) + $(ISO_MB) + $(ESP_FREE) )))
GRUB_MKIMAGE ?= $(firstword $(shell command -v grub-mkimage grub2-mkimage 2>/dev/null))
GRUB_LIB ?= $(firstword $(wildcard /usr/lib/grub /usr/share/grub2 /usr/lib64/grub))
GRUB_OK  := $(and $(GRUB_MKIMAGE),$(wildcard $(GRUB_LIB)/i386-pc/boot.img),$(wildcard $(GRUB_LIB)/x86_64-efi/normal.mod))
GRUB     ?= $(if $(GRUB_OK),1,0)
# BIOS/CSM menu: "FreeDOS from C:, booted normally (no vmdos)" chainloads
# the partition's own FreeDOS boot sector (the one mkdisk.py writes), so C:
# boots as on a plain PC; the vmdos drivers in FDCONFIG.SYS stay out of memory.
# syslinux's memdisk (Debian/Ubuntu syslinux-common, Fedora syslinux): the
# BIOS/CSM menu's last entry boots floppy.img on the bare machine with it
# (real FreeDOS, no vmdos). Not found: no such entry.
MEMDISK  ?= $(firstword $(wildcard /usr/lib/syslinux/memdisk /usr/share/syslinux/memdisk /usr/lib/syslinux/bios/memdisk /usr/lib/syslinux/modules/bios/memdisk))
# linux16 for memdisk: its own module upstream (Debian, Ubuntu, Arch), part
# of linux.mod on Fedora/RHEL (no linux16.mod there). The entry tries
# linux16 and falls back to linux / initrd.
GRUB_LINUX16 = $(basename $(notdir $(wildcard $(GRUB_LIB)/i386-pc/linux16.mod $(GRUB_LIB)/i386-pc/linux.mod)))
MEMDISK_ENTRY = echo '  menuentry "FreeDOS from the built-in floppy, booted normally (no vmdos)" {'; \
	echo '    if linux16 /boot/memdisk floppy; then initrd16 /EFI/vmdos/floppy.img'; \
	echo '    else linux /boot/memdisk floppy; initrd /EFI/vmdos/floppy.img; fi'; echo '  }';
GRUB_MODS := part_msdos part_gpt fat normal configfile search search_fs_file test echo sleep chain multiboot boot \
             video video_fb all_video gfxterm videoinfo read
VMDOS_EFI_DIR := $(if $(filter 1,$(GRUB)),EFI/vmdos,EFI/BOOT)
# Rebuild esp.img when what goes on it changes (RAM disk on/off, ISO list, GRUB).
$(BUILD)/esp.opts: FORCE | $(BUILD)
	@echo '$(USE_RAM) $(ISO_C) $(GRUB) $(ESP_FAT) $(OEM_PATH) $(ESP_TYPE) $(MEMDISK)' > $@.new
	@cmp -s $@.new $@ && rm $@.new || mv $@.new $@
$(BUILD)/vmdos.cfg: FORCE | $(BUILD)
	@echo '$(KARGS_ALL)' > $@.new
	@cmp -s $@.new $@ && rm $@.new || mv $@.new $@
$(BUILD)/grub/early.cfg: | $(BUILD)
	@mkdir -p $(BUILD)/grub
	printf 'search --no-floppy --file --set=root /boot/vmdos.elf\nset prefix=($$root)/boot/grub\nconfigfile $$prefix/grub.cfg\n' > $@
# Rebuild the GRUB images when the modules they carry change.
$(BUILD)/grub/mods: FORCE | $(BUILD)
	@mkdir -p $(BUILD)/grub
	@echo '$(GRUB_MODS)' > $@.new
	@cmp -s $@.new $@ && rm $@.new || mv $@.new $@
$(BUILD)/grub/core.img: $(BUILD)/grub/early.cfg $(BUILD)/grub/mods
	$(GRUB_MKIMAGE) -O i386-pc -d $(GRUB_LIB)/i386-pc -o $@ -c $< -p /boot/grub biosdisk vbe vga $(GRUB_LINUX16) $(GRUB_MODS)
$(BUILD)/grub/BOOTX64.EFI: $(BUILD)/grub/early.cfg $(BUILD)/grub/mods
	$(GRUB_MKIMAGE) -O x86_64-efi -d $(GRUB_LIB)/x86_64-efi -o $@ -c $< -p /boot/grub efi_gop efi_uga $(GRUB_MODS)
# The fixed choices in the boot menu's screen resolution submenu.
GRUB_RES ?= 640x480 800x600 1024x768 1280x1024 1280x720 1920x1080
VGA_TITLE_ask := Ask: list the modes this screen has
# BIOS/CSM boots: GRUB sets the screen mode (gfxpayload), so vga= from KARGS
# is turned into that here; vga=N (a UEFI mode number) has no meaning there.
GRUB_ASK = echo '      set pager=1'; echo '      videoinfo'; echo '      set pager=0'; \
	echo '      echo "Size to use, as WIDTHxHEIGHT (e.g. 1024x768), then Enter (Enter alone: $(FB_W)x$(FB_H)):"'; \
	echo '      read vmdos_res'; \
	echo '      if [ -n "$${vmdos_res}" ]; then set gfxpayload=$${vmdos_res}x32$(comma)$${vmdos_res}; fi';
VGA_ARG := $(firstword $(patsubst vga=%,%,$(filter vga=%,$(KARGS_ALL))))
bios_vga = $(if $(filter ask,$(1)),$(GRUB_ASK),$(if $(filter max,$(1)),echo '      set gfxpayload=auto';,$(if $(findstring x,$(1)),echo '      set gfxpayload=$(1)x32$(comma)$(1)';)))
VGA_TITLE_max := Largest (usually the panel native size)
# video=vbe in KARGS (the card's own VGA BIOS, BIOS/CSM boots only): GRUB
# leaves the card in text mode instead of setting a framebuffer mode.
bios_video = $(if $(filter video=vbe,$(KARGS_ALL)),echo '    set gfxpayload=text';,$(call bios_vga,$(VGA_ARG)))
# The first three boot menu entries: the default gives the serial ports to
# DOS (serial=dos, no log on COM1); then no debugging (the log on COM1);
# then debugging (GRUB_DEBUG, the log on COM1 with more detail).
GRUB_DEBUG ?= debug=1
GRUB_ARGS_BASE  = $(filter-out serial=dos% debug=%,$(KARGS_ALL))
GRUB_ARGS_DOS   = $(strip $(GRUB_ARGS_BASE) serial=dos)
GRUB_ARGS_NODBG = $(GRUB_ARGS_BASE)
GRUB_ARGS_DBG   = $(strip $(GRUB_ARGS_BASE) $(GRUB_DEBUG))
$(BUILD)/grub/grub.cfg: FORCE | $(BUILD)
	@mkdir -p $(BUILD)/grub
	@{ echo '# vmdos boot menu (made by make esp: changes here are overwritten;'; \
	   echo '# put your own entries in /boot/grub/custom.cfg)'; \
	   echo 'insmod all_video'; \
	   echo 'set default=0'; \
	   echo 'set timeout=5'; \
	   echo 'if [ "$$grub_platform" = "efi" ]; then'; \
	   echo '  menuentry "FreeDOS (vmdos)" {'; \
	   echo '    chainloader /EFI/vmdos/vmdos.efi $(GRUB_ARGS_DOS)'; \
	   echo '  }'; \
	   echo '  menuentry "FreeDOS (vmdos), no debugging" {'; \
	   echo '    chainloader /EFI/vmdos/vmdos.efi $(GRUB_ARGS_NODBG)'; \
	   echo '  }'; \
	   echo '  menuentry "FreeDOS (vmdos), debug" {'; \
	   echo '    chainloader /EFI/vmdos/vmdos.efi $(GRUB_ARGS_DBG)'; \
	   echo '  }'; \
	   echo '  menuentry "FreeDOS (vmdos) noxms" {'; \
	   echo '    chainloader /EFI/vmdos/vmdos.efi $(KARGS_ALL) noxms'; \
	   echo '  }'; \
	   echo '  submenu "FreeDOS (vmdos), screen resolution" {'; \
	   $(foreach v,ask max $(GRUB_RES),echo '    menuentry "$(or $(VGA_TITLE_$(v)),$(v))" {'; \
	     echo '      chainloader /EFI/vmdos/vmdos.efi vga=$(v) $(KARGS_ALL)'; echo '    }';) \
	   echo '  }'; \
           echo '  menuentry "FreeDOS (vmdos) vmhv mode (for games and operating systems that insist on owning memory [aka Windows 98])" {'; \
           echo '    chainloader /EFI/vmdos/vmdos.efi $(KARGS_ALL) vmhv'; \
           echo '  }'; \
	   echo '  menuentry "FreeDOS (vmdos) with Voodoo 3" {'; \
	   echo '    chainloader /EFI/vmdos/vmdos.efi $(KARGS_ALL) voodoo3'; \
	   echo '  }'; \
	   echo '  menuentry "FreeDOS (vmdos), video card'"'"'s own BIOS (VBE, if its ROM has one), pick the card" {'; \
	   echo '    chainloader /EFI/vmdos/vmdos.efi $(filter-out video=% display=%,$(KARGS_ALL)) video=vbe display=ask'; \
	   echo '  }'; \
	   echo '  menuentry "VMDOS Command Shell (vmdos, no FreeDOS)" {'; \
	   echo '    chainloader /EFI/vmdos/vmdos.efi $(KARGS_ALL) shell=kernel'; \
	   echo '  }'; \
	   echo 'else'; \
	   echo '  menuentry "FreeDOS (vmdos)" {'; \
	   echo '    multiboot /boot/vmdos.elf $(GRUB_ARGS_DOS)'; \
	   $(bios_video) \
	   echo '    module /EFI/vmdos/$(if $(USE_RAM),dos.img dos.img,floppy.img floppy.img)'; \
	   echo '  }'; \
	   echo '  menuentry "FreeDOS (vmdos), no debugging" {'; \
	   echo '    multiboot /boot/vmdos.elf $(GRUB_ARGS_NODBG)'; \
	   $(bios_video) \
	   echo '    module /EFI/vmdos/$(if $(USE_RAM),dos.img dos.img,floppy.img floppy.img)'; \
	   echo '  }'; \
	   echo '  menuentry "FreeDOS (vmdos), debug" {'; \
	   echo '    multiboot /boot/vmdos.elf $(GRUB_ARGS_DBG)'; \
	   $(bios_video) \
	   echo '    module /EFI/vmdos/$(if $(USE_RAM),dos.img dos.img,floppy.img floppy.img)'; \
	   echo '  }'; \
	   echo '  menuentry "FreeDOS (vmdos) noxms" {'; \
	   echo '    multiboot /boot/vmdos.elf $(KARGS_ALL) noxms'; \
	   $(bios_video) \
	   echo '    module /EFI/vmdos/$(if $(USE_RAM),dos.img dos.img,floppy.img floppy.img)'; \
	   echo '  }'; \
	   echo '  submenu "FreeDOS (vmdos), screen resolution" {'; \
	   echo '    menuentry "$(VGA_TITLE_ask)" {'; \
	   echo '      multiboot /boot/vmdos.elf $(KARGS_ALL)'; \
	   $(GRUB_ASK) \
	   echo '      module /EFI/vmdos/$(if $(USE_RAM),dos.img dos.img,floppy.img floppy.img)'; echo '    }'; \
	   echo '    menuentry "$(VGA_TITLE_max)" {'; \
	   echo '      multiboot /boot/vmdos.elf $(KARGS_ALL)'; echo '      set gfxpayload=auto'; \
	   echo '      module /EFI/vmdos/$(if $(USE_RAM),dos.img dos.img,floppy.img floppy.img)'; echo '    }'; \
	   $(foreach r,$(GRUB_RES),echo '    menuentry "$(r)" {'; \
	     echo '      multiboot /boot/vmdos.elf $(KARGS_ALL)'; echo '      set gfxpayload=$(r)x32,$(r)'; \
	     echo '      module /EFI/vmdos/$(if $(USE_RAM),dos.img dos.img,floppy.img floppy.img)'; echo '    }';) \
	   echo '  }'; \
	   echo '  menuentry "FreeDOS (vmdos) with Voodoo 3" {'; \
	   echo '    multiboot /boot/vmdos.elf $(KARGS_ALL) voodoo3'; \
	   $(bios_video) \
	   echo '    module /EFI/vmdos/$(if $(USE_RAM),dos.img dos.img,floppy.img floppy.img)'; \
	   echo '  }'; \
	   echo '  menuentry "FreeDOS (vmdos), video card'"'"'s own BIOS (VBE, no scaling)" {'; \
	   echo '    multiboot /boot/vmdos.elf $(filter-out video=% vga=%,$(KARGS_ALL)) video=vbe'; \
	   echo '    set gfxpayload=text'; \
	   echo '    module /EFI/vmdos/$(if $(USE_RAM),dos.img dos.img,floppy.img floppy.img)'; \
	   echo '  }'; \
	   echo '  menuentry "FreeDOS (vmdos), video card'"'"'s own BIOS (VBE), pick the card" {'; \
	   echo '    multiboot /boot/vmdos.elf $(filter-out video=% vga=% display=%,$(KARGS_ALL)) video=vbe display=ask'; \
	   echo '    set gfxpayload=text'; \
	   echo '    module /EFI/vmdos/$(if $(USE_RAM),dos.img dos.img,floppy.img floppy.img)'; \
	   echo '  }'; \
	   echo '  menuentry "FreeDOS from C:, booted normally (no vmdos)" {'; \
	   echo '    chainloader +1'; \
	   echo '  }'; \
	   $(if $(MEMDISK),$(MEMDISK_ENTRY)) \
	   echo '  menuentry "VMDOS Command Shell (vmdos, no FreeDOS)" {'; \
	   echo '    multiboot /boot/vmdos.elf $(KARGS_ALL) shell=kernel'; \
	   $(bios_video) \
	   echo '    module /EFI/vmdos/$(if $(USE_RAM),dos.img dos.img,floppy.img floppy.img)'; \
	   echo '  }'; \
	   echo 'fi'; \
	   echo 'if [ -f $$prefix/custom.cfg ]; then source $$prefix/custom.cfg; fi'; } > $@.new
	@cmp -s $@.new $@ && rm $@.new || mv $@.new $@
# OEM_PATH=1 (default): the same boot program also as
# EFI/Microsoft/Boot/bootmgfw.efi, for firmware (some InsydeH2O Acer/HP/Lenovo
# laptops) that ignores boot entries and only starts the Windows Boot Manager
# path or EFI/BOOT/BOOTX64.EFI. vmdos.efi finds dos.img / vmdos.cfg in
# EFI/vmdos or EFI/BOOT when they aren't next to it; GRUB searches for its files.
OEM_PATH ?= 1
# ESP_TYPE: esp.img's MBR partition type. 0C (FAT32 LBA, active) with GRUB,
# as on Windows and Rufus BIOS+UEFI sticks: some InsydeH2O and other CSMs
# won't legacy-boot a disk whose active partition is EF, while UEFI firmware
# reads EFI/BOOT from any FAT partition. EF without GRUB (UEFI only).
ESP_TYPE ?= $(if $(filter 1,$(GRUB)),$(if $(filter 16,$(ESP_FAT)),0E,0C),EF)
ESP_OEM_FILE = $(if $(filter 1,$(OEM_PATH)),$(if $(filter 1,$(GRUB)),$(BUILD)/grub/BOOTX64.EFI,vmdos.efi)=EFI/Microsoft/Boot/bootmgfw.efi)
ESP_GRUB_DEPS  := $(if $(filter 1,$(GRUB)),vmdos.elf $(BUILD)/grub/core.img $(BUILD)/grub/BOOTX64.EFI $(BUILD)/grub/grub.cfg)
ESP_GRUB_FILES  = $(if $(filter 1,$(GRUB)),$(BUILD)/grub/BOOTX64.EFI=EFI/BOOT/BOOTX64.EFI vmdos.elf=boot/vmdos.elf \
                    $(BUILD)/grub/grub.cfg=boot/grub/grub.cfg $(if $(MEMDISK),$(MEMDISK)=boot/memdisk) --bios=$(GRUB_LIB)/i386-pc/boot.img$(comma)$(BUILD)/grub/core.img)
esp: esp.img
esp.img: vmdos.efi $(RAM_IMG) $(FLOPPY) $(DOS_DEPS) $(BUILD)/fat16.bin $(BUILD)/fat32lba.bin $(BUILD)/vmdos.cfg $(BUILD)/esp.opts $(BUILD)/extra.stamp tools/mkdisk.py $(ISO) $(ESP_GRUB_DEPS)
	$(if $(filter 1,$(GRUB)),,@echo "esp.img: UEFI only (GRUB=0, or grub-mkimage / GRUB's i386-pc and x86_64-efi modules not found)")
	python3 tools/mkdisk.py $(if $(FRESH),,--update) $(filter --bios=%,$(ESP_GRUB_FILES)) --type=$(ESP_TYPE) $(if $(filter 16,$(ESP_FAT)),--boot16=$(BUILD)/fat16.bin) $@ $(ESP_MB) $(BUILD)/fat32lba.bin \
	    $(DOS_FILES) vmdos.efi=$(VMDOS_EFI_DIR)/$(if $(filter 1,$(GRUB)),vmdos.efi,BOOTX64.EFI) \
	    $(if $(USE_RAM),dos.img=$(VMDOS_EFI_DIR)/dos.img) $(FLOPPY)=$(VMDOS_EFI_DIR)/floppy.img $(BUILD)/vmdos.cfg=$(VMDOS_EFI_DIR)/vmdos.cfg \
	    $(filter-out --bios=%,$(ESP_GRUB_FILES)) $(ESP_OEM_FILE) $(ISO_C) $(if $(EXTRA),"--contents=$(EXTRA)")
	$(if $(USE_RAM),,@MTOOLS_SKIP_CHECK=1 mdel -i $@@@1M ::/EFI/BOOT/dos.img ::/EFI/vmdos/dos.img 2>/dev/null || true)
	@touch $@

# make vdi: esp.img as a VirtualBox disk, vmdos.vdi (ESP_FREE=2000: that many
# MB free on it). Not over an existing one: that is the VM's C:, with what
# DOS wrote on it (FRESH=1 replaces it).
VDI ?= vmdos.vdi
vdi: esp.img
	@if [ -e "$(VDI)" ] && [ -z "$(FRESH)" ]; then \
	   echo "$(VDI) is there already, with what DOS wrote on it. FRESH=1 makes a new one, or VDI=other.vdi another."; exit 1; fi
	@command -v qemu-img >/dev/null || command -v VBoxManage >/dev/null || \
	  { echo "make vdi needs qemu-img (Debian/Ubuntu qemu-utils, Fedora qemu-img) or VirtualBox's VBoxManage"; exit 1; }
	rm -f "$(VDI)"
	if command -v qemu-img >/dev/null; then qemu-img convert -f raw -O vdi esp.img "$(VDI)"; \
	else VBoxManage convertfromraw esp.img "$(VDI)" --format VDI; fi
	@echo "$(VDI): give it to a VirtualBox VM as its hard disk (README.md, In VirtualBox)"

OVMF     ?= $(firstword $(wildcard /usr/share/ovmf/OVMF.fd /usr/share/OVMF/OVMF_CODE.fd /usr/share/edk2/ovmf/OVMF_CODE.fd /usr/share/qemu/OVMF.fd))
QDISPLAY ?=
QEMU_MEM ?= $(shell echo $$(( 512 + $(if $(ISO_RAM),$(ISO_MB),0) * 2 )))
# Sound card QEMU gives the machine: SOUND=hda (default), ac97, sb (a real SB16
# for vmdos to play through), or none. AUDIODEV: pa (PulseAudio / PipeWire),
# alsa, sdl, or wav (writes vmdos.wav).
SOUND    ?= hda
AUDIODEV ?= pa
comma    := ,
QAUDIO   := -audiodev $(if $(filter wav,$(AUDIODEV)),wav$(comma)path=vmdos.wav,$(AUDIODEV)),id=snd0
QSOUND_hda  := $(QAUDIO) -device intel-hda -device hda-duplex,audiodev=snd0
QSOUND_ac97 := $(QAUDIO) -device AC97,audiodev=snd0
QSOUND_sb   := $(QAUDIO) -device sb16,audiodev=snd0
QSOUND_none :=
# USB=1: keyboard and mouse on an xHCI controller (as on many UEFI PCs).
QUSB     := $(if $(filter 1,$(USB)),-device qemu-xhci -device usb-kbd -device usb-mouse)
# USBHOST=0079:0011 (vendor:product, as lsusb shows it; several with spaces):
# hands the PC's own USB devices (a gamepad ...) to the guest on an xHCI
# controller. QEMU needs access to /dev/bus/usb (root, or a udev rule).
comma    := ,
QUSBHOST := $(if $(USBHOST),-device qemu-xhci$(comma)id=hostxhci $(foreach d,$(USBHOST),-device usb-host$(comma)bus=hostxhci.0$(comma)vendorid=0x$(word 1,$(subst :, ,$(d)))$(comma)productid=0x$(word 2,$(subst :, ,$(d)))))
# NET=lan: the network card on a LAN shared by every QEMU started with
# NET=lan on this PC (UDP multicast), each with its own MAC: two of them play
# IPX games (VMPKT, VMIPX). Default: QEMU's user-mode network. NIC=e1000
# (default), e1000e, igb, rtl8139, virtio-net-pci, or usb (a USB Ethernet adapter, CDC-ECM, on
# an xHCI controller).
NIC      ?= e1000
QNETDEV_lan  := -netdev socket,id=vmnet,mcast=230.0.0.1:1234
QNETDEV_user := -netdev user,id=vmnet
QNETMAC  := $(if $(filter lan,$(NET)),$(comma)mac=52:54:00$(shell od -An -N3 -tx1 /dev/urandom | tr ' ' ':' | tr -d '\n'))
QNET     := -nic none $(QNETDEV_$(or $(NET),user)) $(if $(filter usb,$(NIC)),-device qemu-xhci$(comma)id=netxhci -device usb-net$(comma)netdev=vmnet$(comma)bus=netxhci.0,-device $(NIC)$(comma)netdev=vmnet)$(QNETMAC)
# KVM when /dev/kvm is usable, else plain emulation (ACCEL= to override)
ACCEL ?= -accel kvm -accel tcg
# SHARE=dir: that folder as virtio-9p tag "share" (SHARE_TAG=...): VMDOSNET V: share
QSHARE   := $(if $(SHARE),-virtfs local$(comma)path=$(SHARE)$(comma)mount_tag=$(or $(SHARE_TAG),share)$(comma)security_model=none)
QEMU_ARGS ?= $(ACCEL) -m $(QEMU_MEM) -serial stdio $(QNET) $(QSOUND_$(SOUND)) $(QUSB) $(QUSBHOST) $(QDISPLAY) $(QSHARE)
# C=disk: esp.img on an AHCI controller (C:), after the CD in the boot order.
BOOTDISK ?= 1
# DISK=virtio: on a virtio-blk disk instead (DISK=ide: IDE, DISK=nvme: NVMe).
DISK ?= ahci
QESP_ahci   = -device ahci,id=ahci -drive if=none,id=cdisk,format=raw,file=esp.img \
              -device ide-hd,drive=cdisk,bus=ahci.0,bootindex=$(BOOTDISK)
QESP_ide    = -drive if=none,id=cdisk,format=raw,file=esp.img -device ide-hd,drive=cdisk,bootindex=$(BOOTDISK)
QESP_virtio = -drive if=none,id=cdisk,format=raw,file=esp.img -device virtio-blk-pci,drive=cdisk,bootindex=$(BOOTDISK)
QESP_nvme   = -drive if=none,id=cdisk,format=raw,file=esp.img -device nvme,drive=cdisk,serial=vmdos,bootindex=$(BOOTDISK)
QESP  = $(QESP_$(DISK))
QDISK = $(if $(filter ram,$(C)),,$(QESP))
DISK_DEP := $(if $(filter ram,$(C)),,esp.img)

run: vmdos.elf $(RAM_IMG) $(FLOPPY) $(DISK_DEP)
	qemu-system-i386 -kernel vmdos.elf -initrd $(subst $(space),$(comma),$(strip $(if $(USE_RAM),dos.img,$(FLOPPY)) $(ISO_RAM))) \
	    -append "$(KARGS_ALL)" $(QDISK) $(QEMU_ARGS)
# VMHV (src/hv.c): boot straight into the AMD-V virtual machine. Needs a
# QEMU whose TCG applies nested paging to guests that haven't turned
# paging on (current QEMU; 8.2 doesn't), or KVM on an AMD host with
# nested virtualization. QEMU=path picks the binary; VMHV=2 types menu choice 2.
QEMU ?= qemu-system-i386
run-hv: vmdos.elf $(RAM_IMG) $(FLOPPY) $(DISK_DEP)
	$(QEMU) -cpu EPYC -kernel vmdos.elf -initrd $(subst $(space),$(comma),$(strip $(if $(USE_RAM),dos.img,$(FLOPPY)) $(ISO_RAM))) \
	    -append "$(KARGS_ALL) vmhv$(if $(VMHV),=$(VMHV))" $(QDISK) $(QEMU_ARGS)
run-iso: vmdos.iso $(DISK_DEP)
	qemu-system-i386 -drive if=none,id=cd0,media=cdrom,file=vmdos.iso -device ide-cd,drive=cd0,bootindex=0 \
	    $(QDISK) $(QEMU_ARGS)
run-efi: vmdos.iso $(DISK_DEP)
	qemu-system-x86_64 -bios $(OVMF) -drive if=none,id=cd0,media=cdrom,file=vmdos.iso -device ide-cd,drive=cd0,bootindex=0 \
	    $(QDISK) $(QEMU_ARGS)
run-efi-app: BOOTDISK = 0
run-efi-app: esp.img
	qemu-system-x86_64 -bios $(OVMF) $(QESP) $(QEMU_ARGS)
# esp.img on a SATA disk, legacy BIOS (SeaBIOS) boot through GRUB.
run-bios: BOOTDISK = 0
run-bios: esp.img
	qemu-system-i386 $(QESP) $(QEMU_ARGS)
# esp.img as a USB stick (xHCI), booted by the firmware, C: on the stick.
run-usb: esp.img
	qemu-system-x86_64 -bios $(OVMF) -device qemu-xhci,id=xhci \
	    -drive if=none,id=stick,format=raw,file=esp.img -device usb-storage,bus=xhci.0,drive=stick,bootindex=0 $(QEMU_ARGS)

# bash and the Unix tools are built from pinned sources (GNU's and suckless's
# git; gawk and gzip from GNU's; bzip2 from sourceware's, xz from Tukaani's,
# UnZip from Info-ZIP's release (a GitHub copy);
# e2fsprogs from kernel.org's), with the DJGPP cross compiler: one on PATH or in $(DJGPP), else
# tools/get-djgpp.sh fetches one into deps/djgpp. deps/ is kept by make clean
# (rm -rf deps rebuilds it all).
DJGPP_GCC := $(if $(DJGPP)$(shell command -v i586-pc-msdosdjgpp-gcc 2>/dev/null),,deps/djgpp/bin/i586-pc-msdosdjgpp-gcc)
deps/djgpp/bin/i586-pc-msdosdjgpp-gcc: tools/get-djgpp.sh
	sh tools/get-djgpp.sh deps/djgpp
deps/bash/BASH.EXE: tools/build-bash.sh third_party/bash/bash-5.3-djgpp.patch $(wildcard third_party/bash/dos/*) | $(DJGPP_GCC)
	sh tools/build-bash.sh
deps/sbase/.built: tools/build-sbase.sh third_party/sbase/sbase-dos.patch third_party/sbase/TOOLS \
		$(wildcard third_party/sbase/dos/* third_party/sbase/dos/include/*) | $(DJGPP_GCC)
	sh tools/build-sbase.sh && touch $@
deps/gawk/.built: tools/build-gawk.sh third_party/gawk/gawk-dos.patch \
		$(wildcard third_party/gawk/dos/* third_party/gawk/dos/include/*) | $(DJGPP_GCC)
	sh tools/build-gawk.sh && touch $@
deps/gzip/.built: tools/build-gzip.sh $(wildcard third_party/gzip/dos/* third_party/gzip/dos/include/*) | $(DJGPP_GCC)
	sh tools/build-gzip.sh && touch $@
deps/bzip2/.built: tools/build-bzip2.sh third_party/bzip2/dos/bzip2-dos.c | $(DJGPP_GCC)
	sh tools/build-bzip2.sh && touch $@
deps/xz/.built: tools/build-xz.sh $(wildcard third_party/xz/dos/*) | $(DJGPP_GCC)
	sh tools/build-xz.sh && touch $@
deps/unzip/UNZIP.EXE: tools/build-unzip.sh third_party/unzip/unzip-djgpp.patch | $(DJGPP_GCC)
	sh tools/build-unzip.sh
deps/e2fsprogs/.built: tools/build-e2fsprogs.sh third_party/e2fsprogs/e2fsprogs-dos.patch \
		$(wildcard third_party/e2fsprogs/dos/* third_party/e2fsprogs/dos/include/* third_party/e2fsprogs/dos/include/arpa/*) | $(DJGPP_GCC)
	sh tools/build-e2fsprogs.sh && touch $@
ifneq ($(EXT4TOOLS),)
$(E2FS_BIN): deps/e2fsprogs/.built ;
endif
ifneq ($(UNIX),)
$(SBASE_BIN): deps/sbase/.built ;
$(GAWK_BIN): deps/gawk/.built ;
$(filter deps/gzip/%,$(COMPRESS_BIN)): deps/gzip/.built ;
$(filter deps/bzip2/%,$(COMPRESS_BIN)): deps/bzip2/.built ;
$(filter deps/xz/%,$(COMPRESS_BIN)): deps/xz/.built ;
endif

clean:
	rm -rf build build-486 .vmdos-cpu vmdos.elf vmdos.iso vmdos.efi dos.img esp.img

# Rebuild net/bin (VMTCP, DHCP, PING, NSLOOKUP, NTPDATE, VMIPXBOX, VMDOSNET, VMWIFI) with Open
# Watcom. WATCOM=/path uses an installed copy; otherwise make watcom (run by
# make net) fetches one into .watcom/ the first time (tools/fetch-watcom.sh).
WATCOM ?= $(CURDIR)/.watcom
WATCOM_WPP = $(firstword $(wildcard $(WATCOM)/binl64/wpp $(WATCOM)/binl/wpp))
watcom:
ifeq ($(origin WATCOM),file)
	@[ -n "$(WATCOM_WPP)" ] || sh tools/fetch-watcom.sh "$(WATCOM)"
else
	@[ -n "$(WATCOM_WPP)" ] || { echo "WATCOM=$(WATCOM): no binl64/wpp or binl/wpp there" >&2; exit 1; }
endif
net: watcom
	$(MAKE) -C net install WATCOM=$(abspath $(WATCOM))
.PHONY: watcom net
# VMDESK.EXE: 32-bit, on DOS/32A (Open Watcom's copy as its stub: one file).
# dos/desk/art.h is committed; tools/mkdesk.py makes it.
desk: watcom
	cd dos/desk && PATH="$(abspath $(WATCOM))/binl64:$(abspath $(WATCOM))/binl:$$PATH" WATCOM="$(abspath $(WATCOM))" INCLUDE="$(abspath $(WATCOM))/h" \
	    sh -c 'wcc386 -zq -bt=dos -mf -5r -ot -s -w3 -fo=desk.o desk.c && wlink op q system dos32a option stub=$$WATCOM/binw/dos32a.exe name ../bin/VMDESK.EXE file desk.o option stack=64k'
	rm -f dos/desk/desk.o
.PHONY: desk

# Windows for Workgroups 3.11 on FreeDOS: build/wfw311-freedos.zip, for C:\WFW
# (dos/wfw/README.TXT; the FreeDOS kernel and SHARE from their sources).
wfw: watcom
	WATCOM="$(abspath $(WATCOM))" sh tools/build-wfw.sh
.PHONY: wfw

.PHONY: FORCE all iso efi esp vdi run run-hv run-iso run-efi run-efi-app run-usb run-bios clean
-include $(OBJS:.o=.d) $(KDOS_OBJS:.o=.d) $(LWEXT4_OBJS:.o=.d)

# ---- loadable modules (.VMD: src/vmd.h, src/module.cpp, modules/) ----
# Each is one relocatable object (ld -r) with vmdlib and libgcc in it; on C:
# in LIB\MODULES\<kind> (NIC, WIFI, VIDEO, ...), loaded by VMMOD LOAD name. Firmware for them goes in
# LIB\FIRMWARE under the Linux /lib/firmware paths.
MOD_CFLAGS := -m32 $(ARCH) -ffreestanding -fno-builtin -fno-pic -fno-pie -fno-stack-protector \
              -fcf-protection=none -mgeneral-regs-only -fno-asynchronous-unwind-tables -fno-common \
              -O2 -fno-strict-aliasing -fno-delete-null-pointer-checks -fno-tree-loop-distribute-patterns \
              -Wall -Wno-unused-parameter -MMD
$(BUILD)/modules/%.o: modules/%.c | $(BUILD)
	@mkdir -p $(dir $@)
	$(CC) $(MOD_CFLAGS) -c $< -o $@
$(BUILD)/modules/VMDTEST.VMD: $(BUILD)/modules/test/vmdtest.o $(BUILD)/modules/vmdlib.o
	ld -m elf_i386 -r -o $@ $^ $(LIBGCC)
modules: $(BUILD)/modules/VMDTEST.VMD
.PHONY: modules
-include $(wildcard $(BUILD)/modules/*.d $(BUILD)/modules/*/*.d)

# ATH9K.VMD: iPXE's ath9k, 802.11 stack and WPA (third_party/ipxe, with
# AR9565 support from Linux) around modules/ath9k/vmd_ipxe.c.
IPXE       := third_party/ipxe
IPXE_SRCS  := $(wildcard $(IPXE)/drivers/net/ath/*.c $(IPXE)/drivers/net/ath/ath9k/*.c) \
              $(addprefix $(IPXE)/,net/80211/net80211.c net/80211/rc80211.c net/80211/sec80211.c \
              net/80211/wpa.c net/80211/wpa_ccmp.c net/80211/wpa_tkip.c net/80211/wpa_psk.c net/eapol.c \
              net/ethernet.c crypto/sha1.c crypto/sha1extra.c crypto/hmac.c crypto/aes.c crypto/arc4.c \
              crypto/md5.c crypto/crc32.c crypto/ecb.c crypto/cbc.c crypto/gcm.c crypto/mdhash.c \
              crypto/aes_wrap.c crypto/crypto_null.c core/iobuf.c core/list.c core/refcnt.c)
IPXE_OBJS  := $(patsubst $(IPXE)/%.c,$(BUILD)/ipxe/%.o,$(IPXE_SRCS))
IPXE_CFLAGS := -m32 $(ARCH) -ffreestanding -fno-builtin -fno-pic -fno-pie -fno-stack-protector \
              -fcf-protection=none -mgeneral-regs-only -fno-asynchronous-unwind-tables -fno-common \
              -O2 -fno-strict-aliasing -fno-tree-loop-distribute-patterns -nostdinc -isystem $(shell $(CC) -m32 -print-file-name=include) \
              -I$(IPXE)/include -I$(IPXE) -I$(IPXE)/arch/x86/include -I$(IPXE)/arch/i386/include \
              -I$(IPXE)/arch/x86/include/pcbios -I$(IPXE)/arch/i386/include/pcbios \
              -include $(IPXE)/include/compiler.h -DARCH=i386 -DPLATFORM=pcbios -DPLATFORM_pcbios \
              -DSECUREBOOT=0 -DASM_TCHAR=@ -DASM_TCHAR_OPS=@ -w -MMD \
              $(if $(filter 1,$(ATH9K_DEBUG)),-DDBGLVL_MAX=1 -DDBGLVL_DEFAULT=1)
# ATH9K_DEBUG=1: iPXE's DBG() messages into the vmdos log (DMESG). Rebuild
# from clean (rm -rf $(BUILD)/ipxe) when switching.
$(BUILD)/ipxe/%.o: $(IPXE)/%.c | $(BUILD)
	@mkdir -p $(dir $@)
	$(CC) $(IPXE_CFLAGS) -DOBJECT=$(subst -,_,$(basename $(notdir $<))) -c $< -o $@
$(BUILD)/modules/ath9k/vmd_ipxe.o: modules/ath9k/vmd_ipxe.c src/vmd.h | $(BUILD)
	@mkdir -p $(dir $@)
	$(CC) $(IPXE_CFLAGS) -Wall -Wno-unused-parameter -DOBJECT=vmd_ipxe -c $< -o $@
$(BUILD)/modules/ATH9K.VMD: $(BUILD)/modules/ath9k/vmd_ipxe.o $(IPXE_OBJS) $(BUILD)/modules/vmdlib.o modules/vmd.ld
	ld -m elf_i386 -r -T modules/vmd.ld -o $@ $(filter %.o,$^) $(LIBGCC)
	@if nm $@ | grep -q ' U '; then echo "$@: undefined symbols:"; nm $@ | grep ' U '; rm -f $@; exit 1; fi
modules: $(BUILD)/modules/ATH9K.VMD
-include $(wildcard $(BUILD)/ipxe/*/*.d $(BUILD)/ipxe/*/*/*.d $(BUILD)/ipxe/*/*/*/*.d $(BUILD)/ipxe/*/*/*/*/*.d)

# RTLWIFI.VMD: Realtek's rtlwifi family of PCIe WiFi chips, ported from
# Linux rtlwifi: a core and a part per chip (modules/rtlwifi; Linux's headers
# and tables in third_party/rtlwifi), as an iPXE 802.11 driver around the
# same bridge as ATH9K.VMD (built again with its name) and iPXE's 802.11
# stack and WPA. So far: RTL8723BE (wants rtlwifi/rtl8723befw_36.bin in
# LIB\FIRMWARE, from linux-firmware).
RTLWIFI      := third_party/rtlwifi
RTLWIFI_CHIPS := rtl8723be
RTLWIFI_OBJS := $(BUILD)/modules/rtlwifi/vmd_ipxe.o $(BUILD)/modules/rtlwifi/rtl_core.o \
                $(foreach c,$(RTLWIFI_CHIPS),$(BUILD)/modules/rtlwifi/$(c).o \
                  $(BUILD)/modules/rtlwifi/$(c)_pwrseq.o $(BUILD)/modules/rtlwifi/$(c)_table.o)
$(BUILD)/modules/rtlwifi/vmd_ipxe.o: modules/ath9k/vmd_ipxe.c src/vmd.h | $(BUILD)
	@mkdir -p $(dir $@)
	$(CC) $(IPXE_CFLAGS) -Wall -Wno-unused-parameter -DOBJECT=vmd_ipxe \
	      -DVMD_NAME='"rtlwifi"' -DVMD_DESC='"Realtek WiFi (rtlwifi)"' -c $< -o $@
$(BUILD)/modules/rtlwifi/%.o: modules/rtlwifi/%.c modules/rtlwifi/rtl.h src/vmd.h | $(BUILD)
	@mkdir -p $(dir $@)
	$(CC) $(filter-out -w,$(IPXE_CFLAGS)) -I$(RTLWIFI) -Wall -Wno-unused-parameter -Werror -DOBJECT=$* -c $< -o $@
$(BUILD)/modules/rtlwifi/%_pwrseq.o: $(RTLWIFI)/%/pwrseq.c | $(BUILD)
	@mkdir -p $(dir $@)
	$(CC) $(IPXE_CFLAGS) -I$(RTLWIFI) -DOBJECT=$*_pwrseq -c $< -o $@
$(BUILD)/modules/rtlwifi/%_table.o: $(RTLWIFI)/%/table.c | $(BUILD)
	@mkdir -p $(dir $@)
	$(CC) $(IPXE_CFLAGS) -I$(RTLWIFI) -DOBJECT=$*_table -c $< -o $@
$(BUILD)/modules/RTLWIFI.VMD: $(RTLWIFI_OBJS) $(filter-out $(BUILD)/ipxe/drivers/%,$(IPXE_OBJS)) \
              $(BUILD)/modules/vmdlib.o modules/vmd.ld
	ld -m elf_i386 -r -T modules/vmd.ld -o $@ $(filter %.o,$^) $(LIBGCC)
	@if nm $@ | grep -q ' U '; then echo "$@: undefined symbols:"; nm $@ | grep ' U '; rm -f $@; exit 1; fi
modules: $(BUILD)/modules/RTLWIFI.VMD

# BCM43XX.VMD: Broadcom WiFi cards with their own firmware (Linux brcmfmac on
# PCIe: BCM4350, 4356, 4358, 43570, 43602, 4366, 4371 ...), ported from it
# (modules/bcm43xx; wants brcm/brcmfmac<chip>-pcie.bin in LIB\FIRMWARE). It
# names the other Broadcom cards (b43, brcmsmac), which it doesn't drive.
BCM_PARTS := bcm_chip bcm_msgbuf bcm_wifi bcm_wpa bcm_ident
$(addprefix $(BUILD)/modules/bcm43xx/,$(BCM_PARTS:=.o)): modules/bcm43xx/bcm.h src/vmd.h modules/vmdlib.h
$(BUILD)/modules/BCM43XX.VMD: $(addprefix $(BUILD)/modules/bcm43xx/,$(BCM_PARTS:=.o)) $(BUILD)/modules/vmdlib.o
	ld -m elf_i386 -r -o $@ $^ $(LIBGCC)
	@if nm $@ | grep -q ' U '; then echo "$@: undefined symbols:"; nm $@ | grep ' U '; rm -f $@; exit 1; fi
modules: $(BUILD)/modules/BCM43XX.VMD

# BRCMSMAC.VMD: Broadcom's SoftMAC PCIe cards (BCM43225, 43224, 4313): Linux's
# brcmsmac and bcma as they are (third_party/brcmsmac), on the part of the
# Linux kernel they use (modules/brcmsmac/linux.c), as an iPXE 802.11 driver
# around the same bridge as ATH9K.VMD. Wants brcm/bcm43xx-0.fw and
# brcm/bcm43xx_hdr-0.fw in LIB\FIRMWARE (linux-firmware).
SMAC        := third_party/brcmsmac
SMAC_B      := $(BUILD)/modules/brcmsmac
SMAC_SRCS   := $(addprefix $(SMAC)/,\
                 $(addprefix brcmsmac/,aiutils.c ampdu.c antsel.c channel.c dma.c mac80211_if.c main.c phy_shim.c pmu.c rate.c stf.c ucode_loader.c \
                   phy/phy_cmn.c phy/phy_lcn.c phy/phy_n.c phy/phy_qmath.c phy/phytbl_lcn.c phy/phytbl_n.c) \
                 $(addprefix bcma/,core.c driver_chipcommon.c driver_chipcommon_pmu.c driver_pci.c host_pci.c scan.c sprom.c) \
                 lib/cordic.c lib/utils.c) modules/brcmsmac/linux.c modules/brcmsmac/bcma_bus.c
SMAC_OBJS   := $(addprefix $(SMAC_B)/,$(notdir $(SMAC_SRCS:.c=.o)))
SMAC_CFLAGS := -m32 $(ARCH) -std=gnu11 -ffreestanding -fno-builtin -fno-pic -fno-pie -fno-stack-protector \
               -fcf-protection=none -mgeneral-regs-only -fno-asynchronous-unwind-tables -fno-common \
               -O2 -fno-strict-aliasing -fno-tree-loop-distribute-patterns -nostdinc -isystem $(shell $(CC) -m32 -print-file-name=include) \
               -Imodules/brcmsmac -Imodules/brcmsmac/stub -I$(SMAC)/inc-linux -I$(SMAC)/include -I$(SMAC)/brcmsmac \
               -I$(SMAC)/brcmsmac/phy -I$(SMAC)/bcma -D__KERNEL__ -DCONFIG_BCMA_HOST_PCI -DCONFIG_BCMA_DRIVER_PCI \
               -DCONFIG_BCMA_BLOCKIO -Wall -Wno-unused -Wno-format -Wno-address-of-packed-member -Wno-array-bounds -Wno-pointer-sign
define SMAC_RULE
$(SMAC_B)/$(notdir $(1:.c=.o)): $(1) $(wildcard modules/brcmsmac/*.h) src/vmd.h | $(BUILD)
	@mkdir -p $$(dir $$@)
	$$(CC) $$(SMAC_CFLAGS) -c $$< -o $$@
endef
$(foreach s,$(SMAC_SRCS),$(eval $(call SMAC_RULE,$(s))))
$(SMAC_B)/vmd_ipxe.o: modules/ath9k/vmd_ipxe.c src/vmd.h | $(BUILD)
	@mkdir -p $(dir $@)
	$(CC) $(IPXE_CFLAGS) -Wall -Wno-unused-parameter -DOBJECT=vmd_ipxe \
	      -DVMD_NAME='"brcmsmac"' -DVMD_DESC='"Broadcom WiFi (brcmsmac: BCM43225, 43224, 4313)"' -c $< -o $@
$(SMAC_B)/glue.o: modules/brcmsmac/brcmsmac.c modules/brcmsmac/smac.h src/vmd.h | $(BUILD)
	@mkdir -p $(dir $@)
	$(CC) $(filter-out -w,$(IPXE_CFLAGS)) -Wall -Wno-unused-parameter -Werror -DOBJECT=brcmsmac -c $< -o $@
$(BUILD)/modules/BRCMSMAC.VMD: $(SMAC_B)/vmd_ipxe.o $(SMAC_B)/glue.o $(SMAC_OBJS) $(filter-out $(BUILD)/ipxe/drivers/%,$(IPXE_OBJS)) \
              $(BUILD)/modules/vmdlib.o modules/vmd.ld
	ld -m elf_i386 -r -T modules/vmd.ld -o $@ $(filter %.o,$^) $(LIBGCC)
	@if nm $@ | grep -q ' U '; then echo "$@: undefined symbols:"; nm $@ | grep ' U '; rm -f $@; exit 1; fi
modules: $(BUILD)/modules/BRCMSMAC.VMD

# BRCMSIM.VMD: BRCMSMAC.VMD's code on a pretend BCM43225 (modules/brcmsim)
# with WIFISIM's access points, for QEMU's PCnet: not on C:.
SIM_B       := $(BUILD)/modules/brcmsim
define SMACSIM_RULE
$(SIM_B)/$(notdir $(1:.c=.o)): $(1) $(wildcard modules/brcmsmac/*.h) src/vmd.h | $(BUILD)
	@mkdir -p $$(dir $$@)
	$$(CC) $$(SMAC_CFLAGS) -DBRCMSMAC_SIM -c $$< -o $$@
endef
$(foreach s,$(SMAC_SRCS) modules/brcmsim/chip.c,$(eval $(call SMACSIM_RULE,$(s))))
$(SIM_B)/glue.o: modules/brcmsmac/brcmsmac.c modules/brcmsmac/smac.h src/vmd.h | $(BUILD)
	@mkdir -p $(dir $@)
	$(CC) $(filter-out -w,$(IPXE_CFLAGS)) -DBRCMSMAC_SIM -Wall -Wno-unused-parameter -Werror -DOBJECT=brcmsmac -c $< -o $@
$(SIM_B)/ap.o: modules/wifisim/wifisim.c | $(BUILD)
	@mkdir -p $(dir $@)
	$(CC) $(IPXE_CFLAGS) -DSIM_AP_ONLY -DOBJECT=wifisim -c $< -o $@
$(BUILD)/modules/BRCMSIM.VMD: $(SMAC_B)/vmd_ipxe.o $(SIM_B)/glue.o $(SIM_B)/ap.o $(SIM_B)/chip.o $(patsubst $(SMAC_B)/%,$(SIM_B)/%,$(SMAC_OBJS)) \
              $(filter-out $(BUILD)/ipxe/drivers/%,$(IPXE_OBJS)) $(BUILD)/modules/vmdlib.o modules/vmd.ld
	ld -m elf_i386 -r -T modules/vmd.ld -o $@ $(filter %.o,$^) $(LIBGCC)
	@if nm $@ | grep -q ' U '; then echo "$@: undefined symbols:"; nm $@ | grep ' U '; rm -f $@; exit 1; fi

# HSWHDMI.VMD: Intel Haswell and Broadwell graphics' HDMI port lit after boot (the
# panel's picture on it, and its sound): modules/hswhdmi, from Linux i915.
$(BUILD)/modules/HSWHDMI.VMD: $(BUILD)/modules/hswhdmi/hswhdmi.o $(BUILD)/modules/vmdlib.o
	ld -m elf_i386 -r -o $@ $^ $(LIBGCC)
modules: $(BUILD)/modules/HSWHDMI.VMD

# BSWHDMI.VMD: the same for Intel Braswell / Cherry Trail graphics (Celeron
# and Pentium N3xxx, J3xxx, Atom x5/x7): modules/bswhdmi, from Linux i915.
$(BUILD)/modules/BSWHDMI.VMD: $(BUILD)/modules/bswhdmi/bswhdmi.o $(BUILD)/modules/vmdlib.o
	ld -m elf_i386 -r -o $@ $^ $(LIBGCC)
modules: $(BUILD)/modules/BSWHDMI.VMD

# SKLHDMI.VMD: Intel Gen9 graphics (Skylake to Comet Lake): GPU scaling on
# the planes' scalers: modules/sklhdmi, from Linux i915.
$(BUILD)/modules/SKLHDMI.VMD: $(BUILD)/modules/sklhdmi/sklhdmi.o $(BUILD)/modules/vmdlib.o
	ld -m elf_i386 -r -o $@ $^ $(LIBGCC)
modules: $(BUILD)/modules/SKLHDMI.VMD

# SNBHDMI.VMD: Intel Sandy and Ivy Bridge graphics: GPU scaling on the panel
# fitters, sound on a lit HDMI port: modules/snbhdmi, from Linux i915.
$(BUILD)/modules/SNBHDMI.VMD: $(BUILD)/modules/snbhdmi/snbhdmi.o $(BUILD)/modules/vmdlib.o
	ld -m elf_i386 -r -o $@ $^ $(LIBGCC)
modules: $(BUILD)/modules/SNBHDMI.VMD

# NVHDMI.VMD: sound (and HDMI mode) on the HDMI monitor an NVIDIA card's
# firmware lit: modules/nvhdmi, from Linux nouveau.
$(BUILD)/modules/NVHDMI.VMD: $(BUILD)/modules/nvhdmi/nvhdmi.o $(BUILD)/modules/vmdlib.o
	ld -m elf_i386 -r -o $@ $^ $(LIBGCC)
modules: $(BUILD)/modules/NVHDMI.VMD

# RADHDMI.VMD: the same for AMD Radeons (Ryzen graphics, RX 5000 on):
# modules/radhdmi, from Linux amdgpu.
$(BUILD)/modules/RADHDMI.VMD: $(BUILD)/modules/radhdmi/radhdmi.o $(BUILD)/modules/vmdlib.o
	ld -m elf_i386 -r -o $@ $^ $(LIBGCC)
modules: $(BUILD)/modules/RADHDMI.VMD

# BCM43SIM.VMD: BCM43XX.VMD's code on a pretend BCM4350 (modules/bcm43sim),
# for QEMU with -device pcnet; tests/bcm43xx runs the same on the PC. Not put
# on C:.
$(BUILD)/modules/bcm43sim/%.o: modules/bcm43xx/%.c modules/bcm43xx/bcm.h src/vmd.h | $(BUILD)
	@mkdir -p $(dir $@)
	$(CC) $(MOD_CFLAGS) -DBCM_SIM -c $< -o $@
$(BUILD)/modules/bcm43sim/bcm43sim.o: modules/bcm43sim/bcm43sim.c modules/bcm43xx/bcm.h | $(BUILD)
	@mkdir -p $(dir $@)
	$(CC) $(MOD_CFLAGS) -DBCM_SIM -c $< -o $@
$(BUILD)/modules/BCM43SIM.VMD: $(addprefix $(BUILD)/modules/bcm43sim/,$(BCM_PARTS:=.o) bcm43sim.o) $(BUILD)/modules/vmdlib.o
	ld -m elf_i386 -r -o $@ $^ $(LIBGCC)
	@if nm $@ | grep -q ' U '; then echo "$@: undefined symbols:"; nm $@ | grep ' U '; rm -f $@; exit 1; fi

# WIFISIM.VMD: ATH9K.VMD's 802.11 side tested on a pretend card and access
# point (modules/wifisim), for QEMU with -device pcnet (and pcnet=off). Not put on C:.
$(BUILD)/modules/wifisim/wifisim.o: modules/wifisim/wifisim.c | $(BUILD)
	@mkdir -p $(dir $@)
	$(CC) $(IPXE_CFLAGS) -Wall -Wno-unused-parameter -DOBJECT=wifisim -c $< -o $@
$(BUILD)/modules/WIFISIM.VMD: $(BUILD)/modules/wifisim/wifisim.o $(BUILD)/modules/ath9k/vmd_ipxe.o \
              $(filter-out $(BUILD)/ipxe/drivers/%,$(IPXE_OBJS)) $(BUILD)/modules/vmdlib.o modules/vmd.ld
	ld -m elf_i386 -r -T modules/vmd.ld -o $@ $(filter %.o,$^) $(LIBGCC)
	@if nm $@ | grep -q ' U '; then echo "$@: undefined symbols:"; nm $@ | grep ' U '; rm -f $@; exit 1; fi
