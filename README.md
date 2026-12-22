# 106power

Port of Mac OS X for PowerPC to the IBM Power System S822 (POWER8).

Targets, in order:

1. Mac OS X 10.5.8 Leopard
2. Mac OS X 10.6 Snow Leopard, Apple's builds for PowerPC
3. macOS 27, as a second system beside them

The finished system starts from petitboot and runs on the machine itself. Development takes place in QEMU, on its POWER8
machine `powernv8`.

## Status

State of 22 December 2026. Everything listed as shown is shown in QEMU. Nothing has run on the S822 yet.

| Step | State |
|---|---|
| Firmware layer on `powernv8` | Shown: starts under OPAL and hands the machine to the kernel |
| Kernel xnu-1228.15.4 (Mac OS X 10.5.8), PowerDarwin's build with patches | Shown: reaches a command prompt from a memory disk, on one thread, without keyboard input |
| Emulated Radeon 9700 on `powernv8` | Shown: displays the console |
| Emulated Radeon 9700 on `mac99` (Power Mac) | Shown: displays the Leopard desktop with Apple's drivers |
| DMA and interrupts, platform driver, xnu built from source, update to 10.5.8, strict POWER8 mode in QEMU | In progress |
| Leopard desktop on `powernv8` | Not started |
| Driver for the AMD Radeon R7 430 | Not started |
| Start on the S822 | Not started |

## Test machines

Two IBM Power System S822 servers, model 8284-22A. S822 #1 is the target of the port. S822 #2 has the same
specifications, without a graphics card and without a SAS adapter.

### Fitted

Source: the records of S822 #1 from November 2026.

| Item | S822 #1 |
|---|---|
| Firmware | FW860.30, OPAL with petitboot |
| Graphics | AMD Radeon R7 430 (Oland, PCI ID 1002:6611); IBM GXT145 |
| Ethernet | 2 × Broadcom BCM5719, 4 ports of 1 Gb/s each |
| Fibre Channel | Emulex adapter, not in use |
| Storage | SAS adapter with SAS disks |
| USB | Texas Instruments TUSB73x0 (xHCI), 2 USB 3.0 ports at the front |
| Console | Serial over LAN through the service processor (IPMI) |
| Host system | Gentoo Linux, ppc64 big-endian |
| Processor modules, number of cores | Not recorded |
| Installed memory | Not recorded |

### Model 8284-22A

Source: IBM, *Power System S822 Technical Overview and Introduction*, REDP-5102, sections 1.1 to 1.4 and 2.1.6; threads
per core: IBM, *POWER8 Processor User's Manual* v1.3, section 1.1.

| Item | Specification |
|---|---|
| Processor | 1 or 2 POWER8 modules: 4 cores at 3.02 GHz, 6 at 3.89 GHz, 8 at 4.15 GHz or 10 at 3.42 GHz per module |
| Threads | 8 per core (SMT8), at most 160 |
| Cache | L2: 512 KB per core; L3: 8 MB per core; L4: at most 128 MB, in the memory buffers |
| Memory | 16 CDIMM slots, DDR3 ECC at 1600 MHz, at most 1024 GB |
| PCIe slots | Gen3, low profile, hot-swap: 9 with two modules (4 × 16, 5 × 8 lanes), 6 with one (2 × 16, 4 × 8 lanes) |
| Drive bays | 12 SFF, or 8 SFF with 6 bays for 1.8-inch SSDs |
| Power supplies | 2 × 1400 W, redundant, 200 V to 240 V AC |
| Chassis | 2U rack mount, 443 mm × 755 mm × 87 mm, at most 28.6 kg |

## Source

| Folder | Content |
|---|---|
| `src/p13-payload` | First payload for POWER8 under OPAL, base of the firmware layer |
| `src/p6-firmware` | Firmware layer |
| `build/openbios-mini` | OpenBIOS for PowerNV, the Open Firmware part of the firmware layer |
| `src/p6-xnu` | Tools and patches for xnu |
| `src/p6-root` | Memory disk with the first shell |
| `src/p6-gdb` | Kernel debugging with gdb |
| `src/p17-kexts` | Kernel extensions for `powernv8` |
| `src/p4-cards` | Start script for the emulated graphics card on `mac99` |
| `src/p16-qemu` | Patches and build script of the project's QEMU |
| `src/p18-engine` | Translation engine for x86 and arm64 programs; at present the x86 decoder |
| `src/p2-guests` | Installation and start of Mac OS X guests |
| `src/p2-kextbuild` | Build of PowerPC kernel extensions on a Mac |
| `src/p2-snowleopard` | PowerPC parts for Snow Leopard |
| `src/sl-powernv8` | Trial of the Snow Leopard kernel on `powernv8` |
| `src/p15-gentoo` | Installation of the host system on the S822 |
| `tests` | Tests, one folder per part; the head of each script states what it shows |

## Build

1. Build OpenBIOS in Docker: `build/openbios-mini/build.sh powernv`
2. Build the firmware layer: `make -C src/p6-firmware`
3. Build both and start them in QEMU: `tests/p6/prompt.sh`

Requirements:

- GCC 16.2.0 and binutils 2.47 for `powerpc64-linux-gnu`
- QEMU 11.1.4
- Docker

The scripts expect the toolchain, the sources of other projects and the Mac OS X installation discs at fixed paths on
the development Mac. Some tests also read checksums that are not part of this repository. Apple's software is not
included; the scripts read it from the installation discs.
