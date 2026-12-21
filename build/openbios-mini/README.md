# Build/openbios-mini: status in this project

Written 2026-11-02, when this tree was repurposed to Mac OS X on the IBM S822 (see `the project's records`); the `powernv` mode added
2026-12-17.

**What this is.** The earlier AmigaOS project's step S22: 9 patches under `CONFIG_MINIG4`. They make OpenBIOS on qemu
`mac99` present a Mac Mini G4 (`PowerMac10,2`) device tree, so that the AmigaOS loaders could run against it. It is
built from either OpenBIOS tree in the corpus (`RUN.md` §1–2).

**What it is in this project:** the template for the per-board patch structure, and, through `patches/powernv/`, the
base of phase C's firmware layer: OpenBIOS for PowerNV, a 32-bit big-endian OpenBIOS target that the P6 payload carries
and enters under skiboot (OPAL) on qemu powernv8 and the S822.

## Modes of build.sh

`./build.sh [mini|upstream|baseline|powernv]` exports the base tree with `git archive` into `work/<mode>/src` (an earlier
`work/<mode>` is moved to `work/<mode>.prev.<pid>`), applies the mode's patches, builds in Docker and copies the image to
`out/`; the log is `logs/build_<mode>.log`. `work/`, `out/` and the logs are git-ignored.

| Mode | Base | Patches | `switch-arch` target | Output |
|---|---|---|---|---|
| `mini` (default) | osx360-openbios `d6f664856e18` (R/os/src/macosx/osx360/osx360-openbios) | `patches/*.patch` (0001–0009) | `qemu-ppc` | `out/openbios-ppc` |
| `upstream` | OpenBIOS `e5ac46dd24e6` (R/tools/openbios/openbios) | `patches/*.patch` | `qemu-ppc` | `out/openbios-ppc-upstream` |
| `baseline` | osx360-openbios `d6f664856e18` | none | `qemu-ppc` | `out/openbios-ppc-baseline` |
| `powernv` | osx360-openbios `d6f664856e18` | 0001–0005 and 0007 (not the AmigaOS-only 0006, 0008, 0009), then `patches/powernv/*.patch` | `powernv-ppc` | `out/openbios-powernv.elf` |

Docker: image `aos41femac/openbios-builder:bookworm` from `docker/Dockerfile` (on this Mac:
`sha256:83e6ccd58dabb8402cf1e6408ac16ea4baca9247edf0de2904d1275376cb39be`; powerpc-linux-gnu-gcc 12.2.0, GNU ld 2.40,
2026-12-17), run under OrbStack; build.sh starts OrbStack's daemon (`orb start`) when `docker info` fails.

build.sh applies the patches with `GIT_CEILING_DIRECTORIES` set: `git apply` run inside this project's repository skipped
every path ("Skipped patch") and the build went on unpatched; with it, every path applies (tests/p6/openbios_build.sh
checks the logs).

Test: `tests/p6/openbios_build.sh` builds `powernv` from a clean `work/` and `mini` once and checks the output
(records under `runs/P6/openbios_build/`).

## Patches

| Item | State |
|---|---|
| `patches/0001`–`0005` | The Mini identity and tree: root model/compatible, the PCI presentation, `ata-6`/`kauai-ata`, nodes and aliases. A template for presenting an Apple-shaped tree. All under `CONFIG_MINIG4`, which only `ppc_config.xml` sets: in the `powernv` build they compile to nothing. |
| `patches/0006`, `0008`, `0009` | **AmigaOS-loader-specific:** the loaders' `load-base` and heap defaults, 128 disk file handles for `slb_v2`, and a low-memory reservation for bboot. Not carried into `powernv`. |
| `patches/0007` | A client-interface call trace option (under `CONFIG_MINIG4`). Possibly useful for watching a BootX-like client [gk]. |
| `patches/powernv/0001` | `arch/ppc/powernv`, made from osx360's `arch/ppc/xbox360`: linked at 0x20800000 inside the range skiboot leaves to a payload (0x20000000 + 0x08000000, skiboot `include/mem-map.h` lines 139–140); SLB entries and a hash table as xbox360's `ofmem.c`, with POWER8's tlbie (MSR[SF] set around it, RB = VA) and PTE update order (Power ISA 2.07B); vectors copied from 0x100 on; the entry table at the image base + 0x10 (`powernv.h`) with the payload's console hooks, RAM size, initramfs, FDT, timebase and reserved ranges; `/console` (ttya) on the hooks; no Xenon devices. |
| `patches/powernv/0002` | Build plumbing: `switch-arch powernv-ppc`, `config/examples/ppc_powernv_config.xml`, `arch/ppc/build.xml` rules, `drivers/timer.c` and the `is_apple` declarations for `CONFIG_POWERNV`. |
| `patches/powernv/0003`–`0006` | Taken from the G5 OpenBIOS branches where the xbox360 target lacked it, each naming its origin commit: the whole 256 KiB hash table cleared (cat7-openbios `7d6cfda`), the vectors mapped 1:1 (cat7-openbios `216927e`), `/chosen cpu` (cat7-openbios `06f97da`), the timebase rate taken before anything waits (evanboonie-openbios `f3326d6`). Not taken: HID5 32-byte `dcbz` for an XCOFF client (evanboonie `c17b8c5`), a client-start matter of the kernel-load step, where D29 carries 32-byte `dcbz` in xnu's source; the 970MP `ppc_defs` entry (evanboonie `0e85a09`) and the U3/K2 nodes, which belong to `arch/ppc/qemu`'s CPU table and tree, not this target; cat7 `c2a34a8` (own memory without the client's SDR1), since this target places its memory at link-time addresses. |
| `patches/powernv/0007`–`0011` | The 970-class Apple device tree of src/p6-firmware/tree-970.txt, as the PowerMac7,2 boot ROM builds it: skiboot's flattened tree read in place (`fdt.c`); then, in `tree970.c`, the root (model, compatible, cells, bus clock), a `PowerPC,970` node per thread skiboot reports, `/memory` reg from skiboot's memory nodes, `/chosen`, the aliases and `/openprom` model. |
| `patches/powernv/0012` | `flush_icache_range` and `flush_dcache_range` count their steps in the 128-byte lines they step by; the xbox360 original goes on past the end of the range. |
| `patches/powernv/0013` | The start of the Mac OS X kernel in the initrd (`macosx.c`, `powernv_start_kernel` in `start.S`): "Starting a kernel" below. |
| `patches/powernv/0014` | The interrupt controllers in the 970-class tree (src/p6-firmware/tree-970.txt): skiboot's interrupt sources node, its presenter nodes and the PSI bridges, copied as root children with `interrupt-parent` translated to this tree's phandle, and the root's unit addresses written `hi,lo`. Without an `interrupt-parent` xnu takes the machine for an Old World Mac and reads a 68k ROM at 0xFFC00010 (`tests/p6/apple_platform.sh`). |
| `patches/powernv/0020` | `boot` also takes a bundle: the kernel with a driver package and a memory disk in one initrd ("Starting a kernel" below). |

## Starting a kernel (powernv)

`boot` at the "0 > " prompt starts the kernel the payload hands over as its initrd (QEMU's `-initrd`; petitboot's kexec in
P7); `setenv boot-args <args>` before it gives the kernel's command line. Without an initrd, `boot` goes on to
`boot-device`. The kernel is a thin ppc Mach-O or a fat file with a ppc slice, and it is not changed in memory (D29). An
initrd that is not one, or that does not fit, is reported and the prompt comes back ("Aborted.").

The initrd may also be a bundle, which `src/p6-firmware/bundle.py -o <bundle> [--drivers <mkext>] [--disk <image>]
<kernel>` makes (at most 128 MiB, what QEMU takes): the kernel with a driver package, a disk image, or both. The layer
puts them on the pages after the kernel's last segment, before `boot_args`, where xnu maps them and takes no free memory
from (the reason in patch 0020), and names them in `/chosen/memory-map`: `DriversPackage-<address>` and `RAMDisk`, which
xnu makes `/dev/md0`. A bundle shorter than its header says is refused.

In memory, for a kernel alone: the segments at their addresses, `boot_args` (Version 2) on the next page, the flattened device tree on the one
after, then `topOfKernelData`; the frame buffer (1024 x 768 x 32) at 0x1e000000. The kernel's memory banks leave out
skiboot's memory, the payload's and OpenBIOS's (0x20000000–0x20d00000), the frame buffer and a G5's I/O hole
(0x80000000–0xffffffff), and are cut so that xnu can map each as one block. The
initrd must lie between 0x1e300000 and 2 GiB, where OpenBIOS reads it. A kernel that returns, as xnu does on a processor
its `processor_types` does not know, ends in the line "the kernel returned (PVR ...), halted".

Test: `tests/p6/kernel_entry.sh` stops the 10A190 kernel at its entry and checks registers, `boot_args` and tree;
`tests/p6/bundle.sh` does so with bundles and compares the driver package and the disk in memory.

## Outputs

| Item | State |
|---|---|
| `out/openbios-ppc`, `-upstream`, `-baseline`, `-s11` | 32-bit big-endian PowerPC OpenBIOS images for qemu `mac99`, built for the AmigaOS bench (`file`: ELF 32-bit MSB PowerPC). Not registered for this project's use. |
| `out/openbios-powernv.elf` | OpenBIOS for PowerNV: ELF 32-bit MSB PowerPC, one load segment at 0x20800000, entry `_entry`; the image the P6 firmware layer (src/p6-firmware/) carries at its link address and enters; tests/p6/prompt.sh boots it to the "0 > " prompt, tests/p6/devtree.sh checks its device tree, tests/p6/kernel_entry.sh the start of a kernel. |
| `RUN.md` | The earlier project's run record: AmigaOS loader runs and the patch description (§2). The run logs, screenshots, scripts and evidence it cites are in `To-Be-Deleted/Build/openbios-mini/`. |
