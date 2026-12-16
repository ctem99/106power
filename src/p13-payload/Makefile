# P13 payload: the 64-bit big-endian payload for skiboot (OPAL) on qemu-system-ppc64 -M powernv8.
# Built with the cross GCC of the project's records D14 and binutils 2.47 (host builds per architecture,
# /Volumes/osport/common/docs/Notes.md "Host"). Output goes to $(O) (default out/, git-ignored).
#   make -C src/p13-payload [O=<dir>] [CROSS=<prefix>]

O ?= out
ifeq ($(shell uname -m),arm64)
CROSS ?= /Volumes/osport/common/gcc-ppc64-arm64/bin/powerpc64-linux-gnu-
else
CROSS ?= /Volumes/osport/common/gcc-ppc64/bin/powerpc64-linux-gnu-
endif
CC = $(CROSS)gcc

ARCH_FLAGS = -m64 -mbig-endian -mabi=elfv1 -mcpu=power8 -mcmodel=medium \
	-msoft-float -mno-altivec -mno-vsx
CFLAGS = $(ARCH_FLAGS) -std=gnu11 -O2 -Wall -Wextra -Werror -ffreestanding -fno-builtin \
	-fno-stack-protector -fno-tree-loop-distribute-patterns -fno-asynchronous-unwind-tables \
	--param=min-pagesize=0
ASFLAGS = $(ARCH_FLAGS) -Wa,--fatal-warnings
LDFLAGS = $(ARCH_FLAGS) -nostdlib -static -T ld.script -Wl,--build-id=none \
	-Wl,--no-warn-rwx-segments -Wl,--fatal-warnings -Wl,-Map,$(O)/payload64.map

OBJS = $(O)/entry.o $(O)/exc-vecs.o $(O)/opal.o $(O)/main.o

all: $(O)/payload64.elf

$(O):
	mkdir -p $(O)

$(O)/%.o: %.S payload.h | $(O)
	$(CC) $(ASFLAGS) -c -o $@ $<

$(O)/%.o: %.c payload.h | $(O)
	$(CC) $(CFLAGS) -c -o $@ $<

$(O)/payload64.elf: $(OBJS) ld.script
	$(CC) $(LDFLAGS) -o $@ $(OBJS) -lgcc

clean:
	rm -f $(OBJS) $(O)/payload64.elf $(O)/payload64.map

.PHONY: all clean
