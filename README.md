# 106power

Port of Mac OS X for PowerPC to the IBM Power System S822, a server with POWER8 processors.

Apple's last Macs with PowerPC processors used the PowerPC 970 (G5). POWER8 executes the
programs of these Macs directly. The known exception is `dcbz`, an instruction that clears memory and clears more on
POWER8. The kernel depends on more details of the 970 and requires changes. Mac OS X therefore needs no emulator on this
machine. It needs firmware that presents the machine in the form Mac OS X expects, a
kernel adapted to POWER8, and drivers for the machine's hardware. This repository holds these parts, the tools that build
them and the tests that check them.

- [Targets](#targets)
- [Method](#method)
- [macOS 27](#macos-27)
- [Status](#status)
- [Test machines](#test-machines)
- [Development environment](#development-environment)
- [Source](#source)
- [Build and start](#build-and-start)
- [Tests](#tests)
- [Origin and licences](#origin-and-licences)
- [Terms](#terms)

## Targets

| Order | System | Reached when |
|---|---|---|
| 1 | Mac OS X 10.5.8 Leopard | The Leopard desktop runs on the S822, started from petitboot, with its picture on the R7 430 |
| 2 | Mac OS X 10.6 Snow Leopard, Apple's builds 10A96 and 10A190 for PowerPC | The system runs on the same kernel as Leopard |
| 3 | macOS 27 | The complete system runs on the S822 beside the other two and is selected at startup (see [macOS 27](#macos-27)) |

Rules that hold for all three:

- The system runs on the machine itself, with no Linux, no virtual machine and no emulator beneath it. QEMU serves
  development only.
- The port sets no limit of its own on memory, processors or threads. All 8 threads of each core are to be used.
- The system firmware of the S822 is not changed. Every start goes through petitboot.

## Method

### Startup

1. OPAL, the firmware of the S822, initialises the machine. In QEMU its open implementation skiboot does the same.
2. petitboot starts the firmware layer as a kernel image. In QEMU skiboot starts it directly.
3. The firmware layer (`src/p6-firmware`) starts in 64-bit mode, reads the device tree of OPAL and enters OpenBIOS in 32-bit
   big-endian mode.
4. OpenBIOS (`build/openbios-mini`) provides Open Firmware. It presents a device tree of the PowerPC 970 class, places the
   kernel, the driver package and the memory disk, and enters the kernel.
5. The kernel (xnu) starts IOKit, which matches the drivers of `src/p17-kexts` and those of Apple, and mounts the root volume.

At present the kernel, the drivers and the memory disk are passed to the firmware layer as one file. A start from an
installed system on a disk is planned.

### Kernel

| Stage | Kernel | Purpose |
|---|---|---|
| Present | xnu-1228.15.4 (Mac OS X 10.5.8), 32-bit, PowerDarwin's build with 6 changes written into the binary | Finds what POWER8 requires |
| In progress | xnu-1228.15.4 built from Apple's source (`src/p6-xnu/build.sh`) | Carries the changes for POWER8 in source; the build is complete, the changes are not yet made |
| Planned | xnu-1504.15.3 (Mac OS X 10.6.8) as a 64-bit PowerPC kernel | Runs Leopard and Snow Leopard without the memory limits of a 32-bit kernel |

The 6 changes of the present stage (`src/p6-xnu/trialpatch.py`):

| Change | Reason |
|---|---|
| Processor version | The kernel does not know POWER8 and returns to the firmware |
| Clearing of memory by `dcbz` | `dcbz` clears 128 bytes on POWER8; the kernel expects 32 |
| Hypervisor state at `rfid` | The kernel would leave hypervisor state, and its next access to a hypervisor register would fail |
| Serial controller | The kernel looks for a controller that only Macs have |
| Fault register at segment faults | POWER8 leaves an old value in the register, and the kernel repeats the fault without end |
| Segment entry for copies to and from programs | POWER8 rejects an address with bits the 970 ignores |

`src/p6-xnu/p8scan.py` lists every instruction of a kernel that POWER8 treats differently from the 970. For
xnu-1228.15.4 it lists 974 places.

### Graphics

Development starts with an emulated ATI Radeon 9700 in the project's QEMU, for which Leopard contains Apple's drivers. The
driver for the AMD Radeon R7 430 of the S822 follows. It is developed first against a model of the card in QEMU, then on the
card.

### Programs for other processors

A translation engine (`src/p18-engine`) is to run programs for Intel processors on Mac OS X for PowerPC, as Rosetta runs PowerPC
programs on Intel Macs. It translates x86 code to POWER8 code ahead of time and keeps the result on disk. A second stage
reads arm64 code, which macOS 27 requires.

## macOS 27

**Definition.** The third target is macOS 27 as Apple ships it, on the S822: Apple's kernel source built for POWER8, and on it
Apple's own programs, among them launchd, WindowServer, loginwindow, Finder, Dock and the system applications. It is
neither a virtual machine nor a system that imitates macOS.

**State.** Planned. A study of the way is complete. This repository holds no code for macOS 27 except the x86 decoder of the
translation engine, which serves all three targets. Leopard has precedence.

**Approach.**

| Part | Approach |
|---|---|
| Kernel | Apple's published xnu (at present xnu-12377.121.6, macOS 26; the source of macOS 27 once published), compiled natively for POWER8 with a new machine layer |
| Byte order | Little-endian, which POWER8 supports. Leopard and Snow Leopard remain big-endian |
| Memory pages | 16 KB, each made of four 4 KB hardware pages |
| Apple's programs and libraries | Exist only as arm64 and x86_64 code. The translation engine translates the arm64 code to POWER8 code ahead of time |
| Kernel extensions without published source | Translated from the arm64 kernel file, or replaced |
| Graphics | First the software compositor of WindowServer, then a Metal driver for the R7 430 made from Mesa |

**Stages.**

| Stage | Shown when |
|---|---|
| 1. Kernel | xnu starts in QEMU on all threads, mounts a root volume from memory and runs a native test program |
| 2. Translation engine for arm64 | Translated arm64 programs give the results of an arm64 processor |
| 3. Command line | Apple's launchd starts zsh, and `sw_vers` prints the version |
| 4. Desktop | The login window accepts a user, and Finder and Dock appear, drawn by software |
| 5. Metal | WindowServer draws through the R7 430 |
| 6. S822 | The system starts from petitboot; Safari, TextEdit and System Settings run; an arm64 and an x86_64 program of other makers run |

**Difference from the first two targets.** Leopard and Snow Leopard contain PowerPC programs, which POWER8 executes
directly. macOS 27 contains none. Its kernel runs natively, and its programs run translated.

## Status

State of 22 December 2026. All results are from QEMU. Nothing has run on the S822 yet.

| Part | State | Result | Test |
|---|---|---|---|
| Payload under OPAL | Shown | Starts in 64-bit mode, changes to 32-bit mode, writes to the console | `tests/p13` |
| OpenBIOS on `powernv8` | Shown | Reaches its prompt and accepts commands | `tests/p6/prompt.sh` |
| Device tree of the 970 class | Shown | Has the properties and values that xnu reads | `tests/p6/devtree.sh` |
| Kernel start | Shown | xnu-1228.15.4 starts through the firmware layer and prints its version | `tests/p6/powerdarwin_kernel.sh` |
| Command prompt | Shown | A shell runs from a memory disk and executes programs. One thread is in use. The prompt takes no keyboard input | `tests/p6/md0_prompt.sh` |
| Apple's platform driver | Shown | AppleMacRISC4PE runs unchanged up to the search for the root device | `tests/p6/apple_platform.sh` |
| PCI bus and emulated Radeon 9700 on `powernv8` | Shown | The console appears on the card, and Apple's driver starts its accelerator | `tests/p4/emulated_cards.sh` |
| Leopard 10.5.4 on `mac99` | Shown | The desktop runs on the emulated Radeon 9700 with Quartz Extreme and Core Image | `tests/p4/emulated_cards.sh` |
| xnu-1228.15.4 built from source, without the changes for POWER8 | Shown | Has every function of PowerDarwin's kernel and starts PowerDarwin on `mac99` | `tests/p6/xnu_build.sh` |
| Changes for POWER8 in the source of xnu | Not started | | |
| Kernel extensions built on the development Mac | Shown | Load and run in a PowerPC guest | `tests/p2/kextload.sh` |
| Snow Leopard kernel, build 10A190 | Shown in part | Starts on `powernv8` and stops where no platform driver matches | `tests/sl-powernv8/boot.sh` |
| x86 decoder | Shown | Agrees with LLVM and GNU objdump in 135,911,409 cases, except for the differences listed in `tests/p18/decoder/differ.tsv` | `tests/p18/decoder.sh` |
| DMA and interrupts for PCI devices | In progress | | |
| Platform driver built from Apple's source | In progress | | |
| Update of the Leopard guest to 10.5.8 | In progress | | |
| POWER8 mode of QEMU that reports what the processor leaves undefined | In progress | | |
| Leopard from a disk, then its desktop, on `powernv8` | Not started | | |
| Use of all threads | Not started | | |
| Driver for the R7 430 | Not started | | |
| Start on the S822 | Not started | | |
| macOS 27 | Not started | | |

## Test machines

| Machine | Role |
|---|---|
| S822 #1 | Target of the port |
| S822 #2 | Second server, planned as an extension of S822 #1 in memory and processors |
| Development Mac | Build host; runs every test in QEMU |

### S822 #1 and S822 #2

Both are IBM Power System S822 servers, model 8284-22A. S822 #2 has the same specifications and connections as S822 #1, but no
graphics card and no SAS adapter. Source: the records of the machines from November 2026.

| Item | S822 #1 | S822 #2 |
|---|---|---|
| Processors | POWER8; number of modules and cores not recorded | As S822 #1 |
| Memory | Capacity not recorded | As S822 #1 |
| Firmware | FW860.30, OPAL with petitboot | Not recorded |
| Graphics | AMD Radeon R7 430 (Oland, PCI ID 1002:6611); IBM GXT145 | None |
| Ethernet | 2 × Broadcom BCM5719, 8 ports of 1 Gb/s in total | 2 × Broadcom BCM5719, 8 ports of 1 Gb/s in total |
| Fibre Channel | Emulex adapter, not in use | Not recorded |
| Storage | SAS adapter with SAS disks | None; start over the network from a disk of S822 #1 planned |
| USB | Texas Instruments TUSB73x0 (xHCI), 2 USB 3.0 ports at the front | Not recorded |
| Console | Serial over LAN through the service processor (IPMI) | Not recorded |
| Host system | Gentoo Linux, ppc64 big-endian | None recorded |

Planned connection of the two servers: 4 SFP+ adapters in each, and the free 1 Gb/s ports. It is not part of the port and not
yet in place.

### Development Mac

| Item | Specification |
|---|---|
| Model | MacBook Pro (MacBookPro18,2) |
| Processor | Apple M1 Max, 10 cores |
| Memory | 64 GB |
| System | macOS 27.2.1 (26B131) |

### Emulated machines

The tests run these configurations of QEMU on the development Mac. The processor is emulated in software (TCG).

| Machine | Processor | Memory | Use |
|---|---|---|---|
| `powernv8` | POWER8, 1 thread | 2 GB | Firmware layer, kernel, drivers |
| `powernv8` | POWER8, 2 cores with 8 threads each | 5 GB | Memory above 4 GB; device tree with 16 threads |
| `mac99` | PowerPC G4 | 2 GB; 1 GB with the emulated Radeon 9700 | Leopard, PowerDarwin and Snow Leopard guests |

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

## Development environment

Development takes place on the Mac described above. S822 #1 serves for trials.

| Tool | Version | Use |
|---|---|---|
| QEMU | 11.1.4 | `powernv8`: the POWER8 machine; `mac99`: a Power Mac for guests |
| Project's QEMU | 11.1.4 with patches | Adds a Power Mac G5 machine, the Radeon cards and Screamer sound |
| GCC | 16.2.0 for `powerpc64-linux-gnu` | Firmware layer and payloads |
| binutils | 2.47 for `powerpc64-linux-gnu` | Assembler and linker for these |
| gdb | 18.1 for `powerpc64-linux-gnu` | Kernel debugging through QEMU |
| Docker | | OpenBIOS, and the test bench of the translation engine |
| Apple gcc | 4.2.1, from the 10A190 disc | Kernel extensions and xnu; runs under Rosetta |
| LLVM | 23.1.7 | Tests of the translation engine |

## Source

### Firmware

| Folder | Content |
|---|---|
| `src/p13-payload` | First payload for POWER8 under OPAL: start, exception vectors, OPAL calls, change to 32-bit mode |
| `src/p6-firmware` | Firmware layer, made from this payload. `bundle.py` joins kernel, drivers and memory disk into one file; `tree-970.txt` defines the device tree |
| `build/openbios-mini` | Patches and build script of OpenBIOS. `patches/powernv` holds the POWER8 part |

### Kernel and drivers

| Folder | Content |
|---|---|
| `src/p6-xnu` | `trialpatch.py`: the 6 changes; `p8scan.py`: the list of instructions; `tools.sh`: the tools that Apple's makefiles require; `build.sh`: the kernel built from Apple's source, with or without the project's patches |
| `src/p6-root` | Memory disk with a shell and test programs |
| `src/p6-gdb` | gdb commands for xnu: function names, back trace, panic, registers |
| `src/p17-kexts` | Drivers for `powernv8`. `PowerNVPCI` drives the PCI host bridge |
| `src/p2-kextbuild` | Toolchain and build script for PowerPC kernel extensions |
| `src/sl-powernv8` | Loader for the trial of the Snow Leopard kernel |

### Guests and emulation

| Folder | Content |
|---|---|
| `src/p16-qemu` | Patches and build script of the project's QEMU |
| `src/p2-guests` | Start, recording and unattended installation of Mac OS X guests |
| `src/p4-cards` | Start of Leopard with the emulated Radeon 9700 |
| `src/p2-snowleopard` | List of the PowerPC parts that Snow Leopard needs, with their state in each build, and the adaptation of `ApplePMU.kext` |

### Translation engine

| Folder | Content |
|---|---|
| `src/p18-engine` | x86 decoder (`decode`) and the table of the instruction forms to translate (`instructions.tsv`) |

### S822

| Folder | Content |
|---|---|
| `src/p15-gentoo` | Installation of Gentoo Linux on the S822 in 6 steps, with kernel configuration and patches. Not yet run on the machine |

The labels `p2` to `p18` number the parts of the project in the order in which they were defined, not in the order of work.

## Build and start

1. Build OpenBIOS: `build/openbios-mini/build.sh powernv`\
   Result: `build/openbios-mini/out/openbios-powernv.elf`
2. Build the firmware layer: `make -C src/p6-firmware`\
   Result: `src/p6-firmware/out/payload64.elf`
3. Start the firmware layer in QEMU:\
   `qemu-system-ppc64 -M powernv8 -m 2G -nographic -kernel src/p6-firmware/out/payload64.elf`\
   Result: the prompt `0 >` of OpenBIOS on the console

`tests/p6/prompt.sh` carries out the three steps and checks the result. `tests/p6/md0_prompt.sh` starts the kernel up to the
command prompt. It requires PowerDarwin's disk image.

The kernel is built separately: `src/p6-xnu/build.sh plain` compiles xnu-1228.15.4 and prints the folder that holds
`mach_kernel`. It is not adapted to POWER8 yet and starts on `mac99` only.

Compiler paths are set to those of the development Mac. `CROSS=<prefix>` selects another compiler in step 2.

## Tests

- Each script in `tests` checks one result. The comment at its head states what the script checks, what it requires and when it
  succeeds.
- Exit status: 0 only when every check passes.
- Each run writes its commands, versions, checksums, console output and screen images to a folder in `runs`, which is not
  part of the repository.
- Many tests include a counter-check: a deliberately wrong copy that the test must reject.
- The tests expect tools, sources and installation discs at fixed paths on the development Mac. Some read checksums that are
  not part of this repository. They do not run elsewhere without changes.

## Origin and licences

- Apple's software is not included. The scripts read it from the installation discs. `src/p2-guests/leopard-screens` holds
  small screen images of the installer, by which the unattended installation recognises its steps.
- Patches for QEMU and OpenBIOS name the project and commit of their origin and remain under the licences of those projects.
- The repository itself has no licence file yet.

## Terms

| Term | Meaning |
|---|---|
| Firmware layer | The project's program between OPAL and Mac OS X |
| Guest | A Mac OS X system that runs in QEMU |
| IOKit | The driver system of Mac OS X |
| Memory disk | A volume held in memory that serves as root volume |
| OPAL | The firmware of POWER machines that start an operating system directly, without IBM's hypervisor PowerVM |
| OpenBIOS | A free implementation of Open Firmware |
| petitboot | The boot menu of OPAL machines |
| `mac99`, `powernv8` | Machines of QEMU: a Power Mac, and a POWER8 machine with OPAL |
| PowerDarwin | A Darwin 9.8 system for PowerPC, built from the sources Apple published |
| S822 | The IBM Power System S822, model 8284-22A |
| skiboot | The open implementation of OPAL |
| xnu | The kernel of Mac OS X and macOS |
