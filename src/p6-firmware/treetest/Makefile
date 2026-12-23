# treetest: the firmware layer's tree code as an ordinary program on the build machine (treetest.c's head).
#   make -C src/p6-firmware/treetest [O=<dir>]
# $(O)/treetest is the program (default out/, git-ignored). $(O)/src/ holds arch/ppc/powernv of OpenBIOS for
# PowerNV as the patches of build/openbios-mini/patches/powernv/ make it; they create the folder whole, so
# OpenBIOS itself is not needed.

O ?= out
o := $(abspath $(O))
patches := $(sort $(wildcard $(CURDIR)/../../../build/openbios-mini/patches/powernv/*.patch))
pnv := $(o)/src/arch/ppc/powernv
hdrs := $(CURDIR)/treetest.h $(wildcard $(CURDIR)/shim/*.h $(CURDIR)/shim/*/*.h) $(CURDIR)/../skitree.h $(CURDIR)/../payload.h

CC = cc
# the warnings left out: OpenBIOS's casts between pointers and 32-bit numbers, its unused functions, and
# attributes and assembly of the PowerPC compiler
CFLAGS = -std=gnu11 -O1 -g -Wall -fsanitize=address,undefined -fno-sanitize-recover=undefined
OFCFLAGS = $(CFLAGS) -Wno-int-to-pointer-cast -Wno-pointer-to-int-cast -Wno-unused-function -Wno-pointer-sign -Wno-asm-operand-widths \
	-I$(CURDIR)/shim -I$(CURDIR) -I$(o)/src/arch/ppc

$(o)/treetest: $(o)/treetest.o $(o)/layer.o $(o)/banks.o $(o)/tree970.o $(o)/handover.o $(o)/fdt.o
	$(CC) $(CFLAGS) -o $@ $^

$(o)/src/.applied: $(patches)
	rm -rf $(o)/src
	mkdir -p $(o)/src
	cd $(o)/src && for p in $(patches); do \
	  GIT_CEILING_DIRECTORIES=$(o) git apply --include='arch/ppc/powernv/*' "$$p" || exit 1; done
	touch $@

$(o)/layer.o: layer.c $(hdrs) | $(o)/src/.applied
	$(CC) $(CFLAGS) -I$(CURDIR)/.. -I$(CURDIR) -c -o $@ $<
$(o)/treetest.o: treetest.c $(hdrs) $(o)/src/.applied
	$(CC) $(OFCFLAGS) -c -o $@ $<
$(o)/banks.o: banks.c $(hdrs) $(o)/src/.applied
	$(CC) $(OFCFLAGS) -c -o $@ $<
$(o)/tree970.o: $(o)/src/.applied $(hdrs)
	$(CC) $(OFCFLAGS) -c -o $@ $(pnv)/tree970.c
$(o)/handover.o: $(o)/src/.applied $(hdrs)
	$(CC) $(OFCFLAGS) -c -o $@ $(pnv)/handover.c
# powernv_fdt is treetest.c's
$(o)/fdt.o: $(o)/src/.applied $(hdrs)
	$(CC) $(OFCFLAGS) -Dpowernv_fdt=treetest_unused_powernv_fdt -c -o $@ $(pnv)/fdt.c

.PHONY: clean
clean:
	rm -rf $(o)
