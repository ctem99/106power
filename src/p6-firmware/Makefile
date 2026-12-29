# P6 firmware layer: the big-endian payload skiboot (OPAL) starts on qemu-system-ppc64 -M powernv8, and
# petitboot's kexec on the S822 (P7): a 64-bit ELF that skiboot enters in 64-bit mode, holding a 32-bit
# part (built with -m32: the entry glue and OpenBIOS's console hooks) and OpenBIOS for PowerNV's bytes at
# their link address, which it enters in 32-bit big-endian mode with MSR[HV] set. Made from
# src/p13-payload/Makefile. Built with the cross GCC 16.2.0 for powerpc64-linux-gnu and binutils 2.47
# (host builds per architecture, /Volumes/osport/common/docs/Notes.md "Host"). Output goes to $(O)
# (default out/, git-ignored).
#   make -C src/p6-firmware [O=<dir>] [CROSS=<prefix>] [OFW=<openbios-powernv.elf>]
# $(O)/payload64.elf is the file to boot; $(O)/p32.elf is its 32-bit part (bytes $(O)/p32.bin at
# P32_BASE, p32-base.ld); $(O)/ofw.bin is OFW's load segment and $(O)/ofw.ld its address and entry.
# OFW defaults to build/openbios-mini/out/openbios-powernv.elf (build/openbios-mini/build.sh powernv).

O ?= out
OFW ?= $(CURDIR)/../../build/openbios-mini/out/openbios-powernv.elf
ifeq ($(shell uname -m),arm64)
CROSS ?= /Volumes/osport/common/gcc-ppc64-arm64/bin/powerpc64-linux-gnu-
else
CROSS ?= /Volumes/osport/common/gcc-ppc64/bin/powerpc64-linux-gnu-
endif
CC = $(CROSS)gcc
# objcopy and readelf of the binutils the compiler uses (its ld's folder)
OBJCOPY ?= $(dir $(shell $(CC) -print-prog-name=ld))powerpc64-linux-gnu-objcopy
READELF ?= $(dir $(shell $(CC) -print-prog-name=ld))powerpc64-linux-gnu-readelf

COMMON_CFLAGS = -std=gnu11 -O2 -Wall -Wextra -Werror -ffreestanding -fno-builtin \
	-fno-stack-protector -fno-tree-loop-distribute-patterns -fno-asynchronous-unwind-tables \
	--param=min-pagesize=0

# 64-bit side
ARCH_FLAGS = -m64 -mbig-endian -mabi=elfv1 -mcpu=power8 -mcmodel=medium \
	-msoft-float -mno-altivec -mno-vsx
CFLAGS = $(ARCH_FLAGS) $(COMMON_CFLAGS)
ASFLAGS = $(ARCH_FLAGS) -Wa,--fatal-warnings
LDFLAGS = $(ARCH_FLAGS) -nostdlib -static-pie -T ld.script -L$(CURDIR) -L$(abspath $(O)) -Wl,--build-id=none \
	-Wl,--no-warn-rwx-segments -Wl,--fatal-warnings -Wl,-Map,$(O)/payload64.map

# 32-bit part: SysV 32-bit ABI, no small-data area, no PIC
ARCH32_FLAGS = -m32 -mbig-endian -mcpu=power8 -msoft-float -mno-altivec -mno-vsx \
	-msdata=none -fno-pic -fno-pie
CFLAGS32 = $(ARCH32_FLAGS) $(COMMON_CFLAGS)
ASFLAGS32 = $(ARCH32_FLAGS) -Wa,--fatal-warnings -Wa,--noexecstack
LDFLAGS32 = $(ARCH32_FLAGS) -nostdlib -static -no-pie -T p32.ld -L$(CURDIR) -Wl,--build-id=none \
	-Wl,--no-warn-rwx-segments -Wl,--fatal-warnings -Wl,--orphan-handling=error \
	-Wl,-Map,$(O)/p32.map

OBJS = $(O)/entry.o $(O)/exc-vecs.o $(O)/opal.o $(O)/main.o $(O)/p32.o $(O)/ofw.o
OBJS32 = $(O)/m32/entry32.o $(O)/m32/opal32.o $(O)/m32/hooks32.o

all: $(O)/payload64.elf

$(O) $(O)/m32:
	mkdir -p $@

$(O)/m32/%.o: %.S payload.h | $(O)/m32
	$(CC) $(ASFLAGS32) -c -o $@ $<

$(O)/m32/%.o: %.c payload.h | $(O)/m32
	$(CC) $(CFLAGS32) -c -o $@ $<

$(O)/p32.elf: $(OBJS32) p32.ld p32-base.ld
	$(CC) $(LDFLAGS32) -o $@ $(OBJS32) -lgcc

$(O)/p32.bin: $(O)/p32.elf
	$(OBJCOPY) -O binary $< $@

$(O)/p32.o: p32.S $(O)/p32.bin | $(O)
	$(CC) $(ASFLAGS) -DP32_BIN='"$(O)/p32.bin"' -c -o $@ $<

# OpenBIOS for PowerNV: exactly one load segment, ELF32 big-endian PowerPC, linked where it runs
# (virtual = physical address); its address and entry go to ofw.ld for ld.script.
$(O)/ofw.ld: $(OFW) | $(O)
	$(READELF) -hlW $< | awk ' \
		/^ *Class:/ { cls = $$2 } \
		/^ *Data:/ { be = ($$0 ~ /big endian/) } \
		/^ *Machine:/ { mach = $$2 } \
		/^ *Entry point address:/ { entry = $$4 } \
		$$1 == "LOAD" { n++; vaddr = $$3; paddr = $$4 } \
		END { if (cls != "ELF32" || !be || mach != "PowerPC" || n != 1 || vaddr != paddr || entry == "") { \
			print "ofw.ld: $< is not an ELF32 big-endian PowerPC file with one load segment at its physical address" > "/dev/stderr"; exit 1 } \
		      printf "/* written by the Makefile from %s */\nOFW_BASE = %s;\nOFW_ENTRY = %s;\n", "$<", vaddr, entry }' > $@.tmp
	mv $@.tmp $@

$(O)/ofw.bin: $(OFW) | $(O)
	$(OBJCOPY) -O binary $< $@

$(O)/ofw.o: ofw.S $(O)/ofw.bin | $(O)
	$(CC) $(ASFLAGS) -DOFW_BIN='"$(O)/ofw.bin"' -c -o $@ $<

$(O)/%.o: %.S payload.h | $(O)
	$(CC) $(ASFLAGS) -c -o $@ $<

$(O)/%.o: %.c payload.h skitree.h kept.h | $(O)
	$(CC) $(CFLAGS) -c -o $@ $<

# Checked: every relocation left is the one kind entry.S applies, and the one segment lies in the file where
# skiboot, which runs the file in place at 0x20000000, needs it.
$(O)/payload64.elf: $(OBJS) ld.script p32-base.ld $(O)/ofw.ld
	$(CC) $(LDFLAGS) -o $@.tmp $(OBJS) -lgcc
	$(READELF) -rlW $@.tmp | awk ' \
		$$3 ~ /^R_PPC64_/ { r++; if ($$3 != "R_PPC64_RELATIVE") { print "payload64.elf: relocation " $$3 " at " $$1 > "/dev/stderr"; bad = 1 } } \
		$$1 == "LOAD" { n++; if ($$2 != "0x001000" || $$3 != "0x0000000020001000") bad = 1 } \
		END { if (bad || !r || n != 1) { print "payload64.elf: not one segment at offset 0x1000 for 0x20001000 with R_PPC64_RELATIVE alone" > "/dev/stderr"; exit 1 } }'
	mv $@.tmp $@

clean:
	rm -f $(OBJS) $(OBJS32) $(O)/payload64.elf $(O)/payload64.map $(O)/p32.elf $(O)/p32.bin \
		$(O)/p32.map $(O)/ofw.bin $(O)/ofw.ld

.PHONY: all clean
