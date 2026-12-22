# P13 payload: the big-endian payload for skiboot (OPAL) on qemu-system-ppc64 -M powernv8: a 64-bit ELF
# that skiboot enters in 64-bit mode, holding a 32-bit part (built with -m32) that it drops into. Built
# with the cross GCC 16.2.0 for powerpc64-linux-gnu and binutils 2.47 (host builds per architecture,
# /Volumes/osport/common/docs/Notes.md "Host"). Output goes to $(O) (default out/, git-ignored).
#   make -C src/p13-payload [O=<dir>] [CROSS=<prefix>]
# $(O)/payload64.elf is the file to boot; $(O)/p32.elf is its 32-bit part, whose bytes ($(O)/p32.bin)
# p32.S includes at P32_BASE (p32-base.ld).

O ?= out
ifeq ($(shell uname -m),arm64)
CROSS ?= /Volumes/osport/common/gcc-ppc64-arm64/bin/powerpc64-linux-gnu-
else
CROSS ?= /Volumes/osport/common/gcc-ppc64/bin/powerpc64-linux-gnu-
endif
CC = $(CROSS)gcc
# objcopy of the binutils the compiler uses (its ld's folder)
OBJCOPY ?= $(dir $(shell $(CC) -print-prog-name=ld))powerpc64-linux-gnu-objcopy

COMMON_CFLAGS = -std=gnu11 -O2 -Wall -Wextra -Werror -ffreestanding -fno-builtin \
	-fno-stack-protector -fno-tree-loop-distribute-patterns -fno-asynchronous-unwind-tables \
	--param=min-pagesize=0

# 64-bit side
ARCH_FLAGS = -m64 -mbig-endian -mabi=elfv1 -mcpu=power8 -mcmodel=medium \
	-msoft-float -mno-altivec -mno-vsx
CFLAGS = $(ARCH_FLAGS) $(COMMON_CFLAGS)
ASFLAGS = $(ARCH_FLAGS) -Wa,--fatal-warnings
LDFLAGS = $(ARCH_FLAGS) -nostdlib -static -T ld.script -L$(CURDIR) -Wl,--build-id=none \
	-Wl,--no-warn-rwx-segments -Wl,--fatal-warnings -Wl,-Map,$(O)/payload64.map

# 32-bit part: SysV 32-bit ABI, no small-data area, no PIC
ARCH32_FLAGS = -m32 -mbig-endian -mcpu=power8 -msoft-float -mno-altivec -mno-vsx \
	-msdata=none -fno-pic -fno-pie
CFLAGS32 = $(ARCH32_FLAGS) $(COMMON_CFLAGS)
ASFLAGS32 = $(ARCH32_FLAGS) -Wa,--fatal-warnings -Wa,--noexecstack
LDFLAGS32 = $(ARCH32_FLAGS) -nostdlib -static -no-pie -T p32.ld -L$(CURDIR) -Wl,--build-id=none \
	-Wl,--no-warn-rwx-segments -Wl,--fatal-warnings -Wl,--orphan-handling=error \
	-Wl,-Map,$(O)/p32.map

OBJS = $(O)/entry.o $(O)/exc-vecs.o $(O)/opal.o $(O)/main.o $(O)/p32.o
OBJS32 = $(O)/m32/entry32.o $(O)/m32/opal32.o $(O)/m32/main32.o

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

$(O)/%.o: %.S payload.h | $(O)
	$(CC) $(ASFLAGS) -c -o $@ $<

$(O)/%.o: %.c payload.h | $(O)
	$(CC) $(CFLAGS) -c -o $@ $<

$(O)/payload64.elf: $(OBJS) ld.script p32-base.ld
	$(CC) $(LDFLAGS) -o $@ $(OBJS) -lgcc

clean:
	rm -f $(OBJS) $(OBJS32) $(O)/payload64.elf $(O)/payload64.map $(O)/p32.elf $(O)/p32.bin \
		$(O)/p32.map

.PHONY: all clean
