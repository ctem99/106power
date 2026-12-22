# make [O=<dir>] [LINUX=<Linux source tree>]: atomrun for this machine, in O (default out/, git-ignored);
# make ppc64: the same program big-endian, atomrun.ppc64 there, for ppc64 Linux (qemu-ppc64), without a C library.
O ?= out
LINUX ?= /Volumes/osport/resources/os/src/linux/linux
TOOLS ?= /Volumes/osport/common
CROSS ?= $(TOOLS)/gcc-ppc64-arm64/bin/powerpc64-linux-gnu-gcc
WARN = -Wall -Wno-unused -Wno-pointer-sign -Wno-address-of-packed-member -Wno-format -Wno-parentheses -Wno-absolute-value
FLAGS = -std=gnu11 -O1 -g -ffreestanding -fno-strict-aliasing $(WARN) -I$(O)/linux -I. -include kernel.h
SOURCES = atomrun.c os.c kernel.h os.h extract.sh Makefile

all: $(O)/atomrun
ppc64: $(O)/atomrun.ppc64

$(O)/linux/done: extract.sh
	./extract.sh $(LINUX) $(O)/linux
	touch $@

$(O)/atomrun: $(SOURCES) $(O)/linux/done
	$(CC) $(FLAGS) -c atomrun.c -o $(O)/atomrun.o
	$(CC) $(FLAGS) -c $(O)/linux/atom.c -o $(O)/atom.o
	$(CC) -O1 -g -Wall -c os.c -o $(O)/os.o
	$(CC) -o $@ $(O)/atomrun.o $(O)/atom.o $(O)/os.o

$(O)/atomrun.ppc64: $(SOURCES) $(O)/linux/done
	$(CROSS) $(FLAGS) -mcpu=power8 -static -nostdlib -o $@ atomrun.c $(O)/linux/atom.c os.c

clean:
	rm -rf $(O)
.PHONY: all ppc64 clean
