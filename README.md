# 106power

Mac OS X for PowerPC, ported to the IBM Power System S822 (POWER8). Leopard 10.5.8 comes first, then Apple's Snow Leopard
builds for PowerPC, and macOS 27 as a second system later. The system is to run on the machine itself, started from
petitboot. Until then it is developed on a Mac, in QEMU's POWER8 machine (`powernv8`).

## Where it stands (22 December 2026)

- Works in QEMU: the 10.5.8 kernel (from PowerDarwin, patched) starts through the project's firmware layer and reaches a
  command prompt from a memory disk. It uses one processor thread and takes no keyboard input yet.
- Works in QEMU: an emulated Radeon 9700 shows the firmware's and the kernel's picture on the POWER8 machine. On QEMU's
  Power Mac machine the same card draws Leopard's desktop with Apple's own drivers.
- Works on this Mac: the 10.5.8 kernel is built from Apple's source, and PowerDarwin starts with it on QEMU's Power Mac
  machine.
- Being worked on: disk and interrupt access for real devices, the platform driver, that kernel's changes for POWER8,
  Leopard updated to 10.5.8, and a stricter POWER8 mode in QEMU.
- Not yet: Leopard's desktop on POWER8, the driver for the AMD Radeon R7 430, and any start on the S822 itself.

## Source

| Folder | What it is |
|---|---|
| `src/p13-payload` | the first program for bare POWER8; the base of the firmware layer |
| `src/p6-firmware` | the firmware layer: starts under OPAL and hands the machine to Mac OS X |
| `build/openbios-mini` | OpenBIOS for PowerNV, the Open Firmware part of that layer |
| `src/p6-xnu` | tools and patches for Apple's kernel, xnu |
| `src/p6-root` | the small memory disk with the first shell |
| `src/p6-gdb` | kernel debugging with gdb |
| `src/p17-kexts` | drivers for the POWER8 machine |
| `src/p4-cards` | the emulated graphics card on a Power Mac guest |
| `src/p16-qemu` | patches that make the project's QEMU |
| `src/p18-engine` | the translation engine for Intel and arm64 programs: its x86 decoder so far |
| `src/p2-guests` | installing and running Mac OS X guests |
| `src/p2-kextbuild` | building PowerPC kernel extensions on a Mac |
| `src/p2-snowleopard` | PowerPC parts for Snow Leopard |
| `src/sl-powernv8` | the first trial of Snow Leopard's kernel on POWER8 |
| `src/p15-gentoo` | installing Linux on the S822 |
| `tests` | the checks, a folder for each part; the head of each script says what it shows |

## Building

    build/openbios-mini/build.sh powernv      # OpenBIOS, in Docker
    make -C src/p6-firmware                   # the firmware layer, with OpenBIOS in it
    tests/p6/prompt.sh                        # builds both and starts them in QEMU

These need a GCC cross compiler and binutils for `powerpc64-linux-gnu`, QEMU 11.1.4 and Docker. The scripts expect them,
the sources of other projects and the Mac OS X discs at fixed places on the development Mac. A few tests also look
up checksums in working notes that are kept there and not here. Nothing of Apple's system is
included: the scripts take it from discs you own.
