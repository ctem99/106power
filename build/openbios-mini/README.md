# OpenBIOS for the firmware layer

`build.sh` builds OpenBIOS from an existing source tree and the patches of this folder. The mode `powernv` builds OpenBIOS for
PowerNV, a 32-bit big-endian target. The firmware layer (`src/p6-firmware`) contains this image and enters it under OPAL, on QEMU's
machine `powernv8` and on the S822.

The other modes build OpenBIOS for QEMU's machine `mac99` with the device tree of a Mac mini G4 (`PowerMac10,2`). They come from a
project for AmigaOS and serve the port as a pattern for patches that present an Apple device tree.

The variables at the head of `build.sh` name the folders of the source trees.

## Modes

`./build.sh [mini|upstream|baseline|powernv]` carries out these steps:

1. Export the source tree with `git archive` to `work/<mode>/src`. An existing `work/<mode>` is moved to
   `work/<mode>.prev.<pid>`.
2. Apply the patches of the mode.
3. Build in Docker.
4. Copy the image to `out/`. The log is `logs/build_<mode>.log`.

Git ignores `work/`, `out/` and the logs.

| Mode | Base | Patches | `switch-arch` target | Output |
|---|---|---|---|---|
| `mini` (default) | osx360-openbios `d6f664856e18` | `patches/*.patch` (0001–0009) | `qemu-ppc` | `out/openbios-ppc` |
| `upstream` | OpenBIOS `e5ac46dd24e6` | `patches/*.patch` | `qemu-ppc` | `out/openbios-ppc-upstream` |
| `baseline` | osx360-openbios `d6f664856e18` | none | `qemu-ppc` | `out/openbios-ppc-baseline` |
| `powernv` | osx360-openbios `d6f664856e18` | 0001–0005 and 0007 (without 0006, 0008 and 0009), then `patches/powernv/*.patch` | `powernv-ppc` | `out/openbios-powernv.elf` |

Docker image: `aos41femac/openbios-builder:bookworm`, built from `docker/Dockerfile`. State on the development Mac on
17 December 2026: `sha256:83e6ccd58dabb8402cf1e6408ac16ea4baca9247edf0de2904d1275376cb39be`, powerpc-linux-gnu-gcc 12.2.0, GNU ld
2.40. The image runs under OrbStack. `build.sh` starts OrbStack (`orb start`) when `docker info` fails.

`build.sh` sets `GIT_CEILING_DIRECTORIES` before it applies the patches. Without this setting, `git apply` inside another
repository skips every path ("Skipped patch"), and the build continues without the patches.

## Patches

| Patch | Content |
|---|---|
| `patches/0001`–`0005` | Device tree of the Mac mini G4: model and compatible of the root, PCI nodes, `ata-6` and `kauai-ata`, aliases. The code depends on `CONFIG_MINIG4`, which only `ppc_config.xml` sets. In the mode `powernv` it has no effect |
| `patches/0006`, `0008`, `0009` | For AmigaOS loaders only: defaults of `load-base` and heap, 128 disk file handles for `slb_v2`, reservation of low memory for bboot. Not used in the mode `powernv` |
| `patches/0007` | Option to trace the calls of the client interface. The code depends on `CONFIG_MINIG4` |
| `patches/powernv/0001` | Folder `arch/ppc/powernv`, made from osx360's `arch/ppc/xbox360`. The image is linked at 0x20800000, in the range that skiboot leaves to a payload (0x20000000, length 0x08000000; skiboot `include/mem-map.h`, lines 139 to 140). SLB entries and hash table follow `ofmem.c` of xbox360, with `tlbie` and the update order of POWER8 (Power ISA 2.07B). The vectors are copied from 0x100 on. The entry table at image base + 0x10 (`powernv.h`) holds the console hooks of the payload, RAM size, initramfs, device tree, timebase and reserved ranges. `/console` (ttya) uses the hooks. Xenon devices are left out |
| `patches/powernv/0002` | Build files: `switch-arch powernv-ppc`, `config/examples/ppc_powernv_config.xml`, rules in `arch/ppc/build.xml`, `drivers/timer.c` and the declarations of `is_apple` for `CONFIG_POWERNV` |
| `patches/powernv/0003`–`0006` | Taken from OpenBIOS branches for the G5; each patch names its commit of origin. Clearing of the whole 256 KiB hash table (cat7-openbios `7d6cfda`), 1:1 mapping of the vectors (cat7-openbios `216927e`), `/chosen` property `cpu` (cat7-openbios `06f97da`), timebase rate set before the first wait (evanboonie-openbios `f3326d6`) |
| `patches/powernv/0007`–`0011` | Device tree of the PowerPC 970 class, defined in `src/p6-firmware/tree-970.txt` after the boot ROM of the PowerMac7,2. `fdt.c` reads the flattened tree of skiboot in place. `tree970.c` makes the root (model, compatible, cells, bus clock), one `PowerPC,970` node (`PowerPC,POWER8` since `0170`) per thread that skiboot reports, `reg` of `/memory`, `/chosen`, the aliases and the model of `/openprom` |
| `patches/powernv/0012` | `flush_icache_range` and `flush_dcache_range` count in cache lines of 128 bytes. The original of xbox360 exceeds the end of the range |
| `patches/powernv/0013` | Start of the Mac OS X kernel in the initrd (`macosx.c`, `powernv_start_kernel` in `start.S`); see [Start of a kernel](#start-of-a-kernel) |
| `patches/powernv/0014` | Interrupt controllers in the device tree: the interrupt sources, the presenters and the PSI bridges of skiboot as children of the root, with `interrupt-parent` translated to the phandles of this tree, and unit addresses in the form `hi,lo`. Without an `interrupt-parent`, xnu treats the machine as an Old World Mac and reads a 68k ROM at 0xFFC00010 |
| `patches/powernv/0020` | `boot` accepts a bundle: kernel, driver package and memory disk in one initrd; see [Start of a kernel](#start-of-a-kernel) |
| `patches/powernv/0030` | PCI host bridges, their devices and a display device (`pci.c`): bus numbers, base addresses and bridge windows, which skiboot leaves unset on `powernv8`, and the nodes `/pciex`, `/pciex/pci` and those of the devices |
| `patches/powernv/0031` | DMA and interrupts of PCI devices: one endpoint for each bridge, with a DMA window that shows all RAM at equal bus addresses, and the four legacy interrupts of the bridge routed to the thread that starts the kernel. The kernel starts with LPCR[LPES] = 1, by which external interrupts use SRR0 and SRR1 |
| `patches/powernv/0040` | Room for 64 reserved ranges, where the entry table held eight. A running skiboot, with a HOMER image per chip and its allocations per memory node, reports more. The list lies in `.data`; the entry table, version 3, gives its address and room |
| `patches/powernv/0041` | `reg` of `/memory` holds 4 TiB, before 512 GiB; memory that has no room is named on the console. `0150` removes the limit |
| `patches/powernv/0070` | OPAL's clock, `/ibm,opal/rtc`, as skiboot describes it. `src/p17-kexts/PowerNVClock` reads and sets the date through it |
| `patches/powernv/0080` | The window of the PCI bridge is not moved when a start before a restart has moved it already. QEMU otherwise loses the window, and the restart ends in a checkstop |
| `patches/powernv/0090` | OPAL's NVRAM, `/ibm,opal/nvram`, as skiboot describes it, and under QEMU with the empty property `os-may-write`. `src/p17-kexts/PowerNVNVRAM` keeps Mac OS X's variables in a partition of its own there, and writes only where the node has that property |
| `patches/powernv/0100` | Start of a 64-bit kernel (`load_kernel64` in `macosx.c`, `powernv_put_real` in `start.S`); see [Start of a kernel](#start-of-a-kernel) |
| `patches/powernv/0110` | A 64-bit kernel gets all memory: its banks and the ranges in use in `/chosen/powernv,memory` (`handover.c`, `handover.h`), driver package, disk image and frame buffer at the top of memory; see [Start of a kernel](#start-of-a-kernel). The list of reserved ranges has no fixed length: the entry table, version 4, gives the address of a list that the payload makes |
| `patches/powernv/0120` | A 64-bit kernel gets the whole address of the display's frame buffer, also where the window of its bridge lies above 4 GiB; see [Start of a kernel](#start-of-a-kernel) |
| `patches/powernv/0130` | The node of every Ethernet card has the empty property `built-in`. Mac OS X counts only such a card as its own and makes the machine's UUID, `IOPlatformUUID`, from its address |
| `patches/powernv/0150` | Memory without a limit, and its slots. The root has two size cells, where a G5 has one, so `reg` of `/memory` has one entry for each range of skiboot's memory nodes, and `reg` of the other children of the root is as long as skiboot's. `/memory` has `ram-layout-architecture`, `bank-sizes` and `slot-names`, from which System Profiler shows the slots: one for each memory module that skiboot found, with its place, size, kind, part number and serial number. If skiboot names no modules, as under QEMU, each memory node is one slot |
| `patches/powernv/0160` | The console line that counts the nodes of `/cpus` calls them threads: the tree has one node for each hardware thread |
| `patches/powernv/0170` | The nodes of `/cpus` are named `PowerPC,POWER8`, as skiboot names them, and no longer `PowerPC,970` |
| `patches/powernv/0180` | The kernel starts without a typed word (`autostart.c`), and a startup file that is missing or damaged is named; see [Start of a kernel](#start-of-a-kernel) |
| `patches/powernv/0190` | A card's own ROM has an address: the BAR at 0x30 lies in the window like the others, closed, and is the last entry of the node's `reg` and `assigned-addresses` |
| `patches/powernv/0200` | Interrupts of a PCI device as after a reset: in each function the interrupt line is on, and MSI and MSI-X are off. The Linux of petitboot leaves an AHCI controller with its line off and MSI on |
| `patches/powernv/0260` | A range for the text that a 64-bit kernel keeps over a restart. The entry table, version 5, names it; it is a range in use of the kind 6. The node `dump` of OPAL (restart with memory preserved) is copied |
| `patches/powernv/0262` | The root node has `serial-number` in the form of a Power Mac G5, where the machine names one, and the processors the `cpu-version` of a 970; the processor's own version is in `powernv,cpu-version`. |
| `patches/powernv/0265` | `/cpus` has the node `ibm,powerpc-cpu-features` of skiboot with all nodes and properties below it, unchanged. The kernel takes from it what the processors can do |
| `patches/powernv/0270` | Address translation on a POWER9: the hash table is found by a partition table (PTCR), since a POWER9 has no SDR1 |
| `patches/powernv/0275` | A property whose name has more than 31 characters, for which the kernel's tree has no room, is left out alone; it ended the list of its node's properties before, so that `/ibm,opal` came without its interrupts and `ibm,heartbeat-ms` |
| `patches/powernv/0276` | `/ibm,opal` has `interrupts` and `interrupt-parent` with a skiboot before 6.0 too, made of its `opal-interrupts` |

Not taken from the branches for the G5:

- 32-byte `dcbz` through HID5 for an XCOFF client (evanboonie-openbios `c17b8c5`). The port changes `dcbz` in xnu.
- The entry of the 970MP in `ppc_defs` (evanboonie-openbios `0e85a09`) and the U3 and K2 nodes. They belong to `arch/ppc/qemu`.
- Own memory without the SDR1 of the client (cat7-openbios `c2a34a8`). The memory of this target has fixed addresses.

## Start of a kernel

This section applies to the mode `powernv`.

The arguments of the loader, `/chosen/bootargs` in the tree of skiboot, become the command line of the kernel (`boot-args`). In
petitboot they are the words after the kernel's name in the line `linux` of an entry, in QEMU the value of `-append`. With
arguments and an initrd the kernel starts without a typed word. The prompt comes instead in these cases:

- A key is pressed before the kernel starts. OpenBIOS waits 2 seconds for one; a key pressed earlier counts too.
- The arguments contain the word `prompt`. The kernel does not get this word.
- There are no arguments.
- The initrd is missing or damaged. A message on the console says so.

At the prompt:

1. Set the command line of the kernel, where required: `setenv boot-args <args>`. It replaces the arguments of the loader.
2. Start the kernel: `boot`

The kernel comes from the initrd of the payload, which QEMU takes with `-initrd` and petitboot with kexec. Without an initrd,
`boot` continues with `boot-device`.

The initrd holds one of these:

- A kernel: a Mach-O file for ppc or ppc64, or a universal file with such a part. From a universal file with both, OpenBIOS takes
  the ppc part. OpenBIOS does not change the kernel in memory.
- A bundle, made by `src/p6-firmware/bundle.py -o <bundle> [--drivers <mkext>] [--disk <image>] <kernel>`: the kernel with a driver
  package, a disk image, or both. The limit is 128 MiB, the largest initrd that QEMU accepts.

An initrd of another kind, one that does not fit, a bundle shorter than its header states and a bundle with a wrong Adler-32 sum
are refused with a message, and the prompt returns (after `boot` with "Aborted."). `bundle.py` writes the sum into the header.
A kernel without a bundle has no sum, so damage behind its header is not found.

Memory layout:

| Content | Address |
|---|---|
| Segments of the kernel | As stated in the kernel file |
| Driver package, disk image | On the pages after the last segment |
| `boot_args`, version 2 | On the next page |
| Flattened device tree | On the page after `boot_args` |
| `topOfKernelData` | On the page after the device tree |
| Frame buffer, 1024 × 768 × 32 | 0x1e000000 |
| Initrd | Between 0x1e300000 and 2 GiB |

`/chosen/memory-map` names the driver package (`DriversPackage-<address>`) and the disk image (`RAMDisk`). xnu provides the disk
image as `/dev/md0`.

The memory banks of the kernel leave out the memory of skiboot, the payload and OpenBIOS (0x20000000–0x20d00000), the frame
buffer and the I/O range of a G5 (0x80000000–0xffffffff). Each bank has at most 256 MiB or a multiple of 32 MiB, so that xnu maps
it as one block.

A ppc64 kernel starts in 64-bit mode. Its segments can also be in free memory above the frame buffer, including memory above 4 GiB.
OpenBIOS refuses a segment that is partly in one of these areas and partly outside. For such a kernel, the ranges in
`/chosen/memory-map` are two 64-bit numbers, base and size. `boot_args` is the same as for a ppc kernel, with 32-bit fields.

The memory layout of a ppc64 kernel differs in these points:

- `boot_args` and the device tree follow the last segment below the frame buffer's usual address, 0x1e000000. `topOfKernelData` is
  the end of the device tree.
- The driver package, the disk image and a frame buffer in RAM are in the highest free memory of the chip that starts the kernel, in
  this order from the top. `/chosen/memory-map` gives their addresses, the frame buffer as `FrameBuffer`. If the frame buffer, in
  RAM or of a display, is above 4 GiB, its address in `boot_args` is 0.
- `/chosen/powernv,memory` describes all memory. Each of its two properties is a list, of any length, of three 64-bit numbers:

| Property | Content |
|---|---|
| `banks` | Base, size and chip of each memory bank, as skiboot gives them. Nothing is left out. If skiboot names no chip, all bits of the chip are 1 |
| `ranges-in-use` | Base, size and kind of each range that is not free. The first is the kernel's, from 0 to `topOfKernelData` |

| Kind | Use of the memory | Free for the kernel |
|---|---|---|
| 1 | skiboot and its data | Never |
| 2 | Payload and OpenBIOS, skiboot's device tree | After the start |
| 3 | Driver package, frame buffer in RAM | After their last use |
| 4 | Disk image, table for the DMA of the devices | While not in use |
| 5 | Kernel, `boot_args`, device tree | – |
| 6 | Messages and text of a panic, kept over a restart; the payload shows them at the next start | For this use |

The banks in `boot_args` also leave out these ranges, but they are at most 11. A 64-bit kernel takes its memory from
`/chosen/powernv,memory`.

A kernel that does not recognise the processor returns. OpenBIOS then reports "the kernel returned (PVR ...), halted".

## Images

| Image | Content |
|---|---|
| `out/openbios-powernv.elf` | OpenBIOS for PowerNV: ELF 32-bit MSB PowerPC, one load segment at 0x20800000, entry `_entry`. |
| `out/openbios-ppc`, `out/openbios-ppc-upstream`, `out/openbios-ppc-baseline` | OpenBIOS for `mac99`: ELF 32-bit MSB PowerPC. The port does not use these images |
