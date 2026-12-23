# A payload for skiboot (OPAL) on qemu-system-ppc64 -M powernv8 that runs little-endian: it is entered big-endian, changes
# over by rfid, asks OPAL for little-endian interrupts and takes a trap. Homebrew's clang compiles it and the cross
# binutils link it, as the trial of the kernel file in ../kernfile.
#   make -C src/p29-xnu/start [O=<dir>] [LLVM=<folder>] [LD=<ld>]
# $(O)/start.elf is the file to boot; $(O)/start-big.elf is the same without the request to OPAL, so that its trap is
# taken big-endian.

O ?= out
ifeq ($(shell uname -m),arm64)
LLVM ?= /opt/homebrew/opt/llvm/bin
LD = /Volumes/osport/common/binutils-ppc64-arm64/bin/powerpc64-linux-gnu-ld
else
LLVM ?= /usr/local/opt/llvm/bin
LD = /Volumes/osport/common/binutils-ppc64/bin/powerpc64-linux-gnu-ld
endif
CC = $(LLVM)/clang
COMMON = -mcpu=pwr8 -msoft-float -mno-altivec -mno-vsx -Wall -Wextra -Werror
LE = --target=powerpc64le-unknown-linux-gnu $(COMMON)
CFLAGS = $(LE) -std=gnu11 -O2 -ffreestanding -fno-builtin -fno-pic -mcmodel=medium -fno-stack-protector \
	-fno-asynchronous-unwind-tables

all: $(O)/start.elf $(O)/start-big.elf

$(O):
	mkdir -p $@

# The change to little-endian is itself big-endian code: its bytes are put into the little-endian files
$(O)/to_little.o: to_little.S | $(O)
	$(CC) --target=powerpc64-unknown-linux-gnu $(COMMON) -c -o $@ $<
$(O)/to_little.bin: $(O)/to_little.o
	$(LLVM)/llvm-objcopy -O binary -j .text $< $@
$(O)/entry.o: entry.S payload.h $(O)/to_little.bin
	$(CC) $(LE) -Wa,-I$(O) -c -o $@ $<
$(O)/main.o: main.c payload.h | $(O)
	$(CC) $(CFLAGS) -DLITTLE_ENDIAN_INTERRUPTS=1 -c -o $@ $<
$(O)/main-big.o: main.c payload.h | $(O)
	$(CC) $(CFLAGS) -DLITTLE_ENDIAN_INTERRUPTS=0 -c -o $@ $<

LINK = $(LD) -m elf64lppc -static -nostdlib --no-warn-rwx-segments --fatal-warnings -T ld.script
$(O)/start.elf: $(O)/entry.o $(O)/main.o ld.script
	$(LINK) -o $@ $(O)/entry.o $(O)/main.o
$(O)/start-big.elf: $(O)/entry.o $(O)/main-big.o ld.script
	$(LINK) -o $@ $(O)/entry.o $(O)/main-big.o

.PHONY: all
