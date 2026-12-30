# 106power

Port of Mac OS X for PowerPC to the IBM Power System S822, a server with POWER8 processors.

The last PowerPC Macs contain the PowerPC 970 (G5). POWER8 executes PowerPC programs directly, so that the port requires no
emulator. One exception is known: the instruction `dcbz` clears 128 bytes on POWER8 (IBM, *POWER8 Processor User's Manual*
v1.3, section 3.5.7.7), whereas programs for Mac OS X expect 32 bytes. The kernel depends on further properties of the 970 and requires changes.

The port consists of three parts:

- firmware that presents the S822 in the form that Mac OS X expects
- a kernel adapted to POWER8
- kernel extensions for the hardware of the S822

The repository contains the source of these parts and of the tools that build them.

- [Targets](#targets)
- [Method](#method)
- [Status](#status)
- [Test machines](#test-machines)
- [Development environment](#development-environment)
- [Source](#source)
- [Build and start](#build-and-start)
- [Origin and licences](#origin-and-licences)
- [Terms](#terms)

## Targets

| Order | System | Reached when |
|---|---|---|
| 1 | Mac OS X 10.5.8 Leopard | The Leopard desktop runs on the S822, started from petitboot, with its picture on the R7 430 |
| 2 | Mac OS X 10.6 Snow Leopard, Apple's builds 10A96 and 10A190 for PowerPC | The system runs on the same kernel as Leopard |

Requirements for both targets:

- The system shall run on the S822 without Linux, a virtual machine or an emulator beneath it. QEMU serves development
  only.
- The port shall set no limit of its own on memory, processors or threads.
- The system shall use all 8 threads of each core.
- The system firmware of the S822 shall remain unchanged. Every start shall go through petitboot.

## Method

### Startup

1. OPAL initialises the machine. In QEMU, skiboot performs this step.
2. petitboot starts the firmware layer as a kernel image. In QEMU, skiboot starts it directly.
3. The firmware layer (`src/p6-firmware`) starts in 64-bit mode, reads the device tree of OPAL, and enters OpenBIOS in 32-bit
   big-endian mode.
4. OpenBIOS (`build/openbios-mini`) provides Open Firmware. It presents a device tree of the PowerPC 970 class, places the
   kernel, the driver package and the memory disk, and enters the kernel.
5. The kernel (xnu) starts IOKit, which matches the kernel extensions of `src/p17-kexts` and those of Apple, and mounts the root volume.

The firmware layer receives the kernel, the driver package and the memory disk as one file. The arguments of the petitboot entry
become the command line of the kernel, and the kernel starts without a typed command. The prompt of OpenBIOS comes instead after a
key, with the argument `prompt`, without arguments, or when the file is missing or damaged.

A startup disk holds both the installed system and what petitboot needs to start it: the firmware layer, and the kernel with its
drivers, on a FAT partition beside the Mac OS X volume. The kernel's arguments name the volume by the UUID of its partition.

### Kernel

| Stage | Kernel | Purpose |
|---|---|---|
| Trial | xnu-1228.15.4 (Mac OS X 10.5.8), 32-bit, PowerDarwin's build with 6 changes written into the binary (`src/p6-xnu/trialpatch.py`) | Finds what POWER8 requires |
| 32-bit | xnu-1228.15.4 built from Apple's source (`src/p6-xnu/build.sh`) | Carries the changes for POWER8 in source (`src/p6-xnu/patches`) and still starts on `mac99` |
| Present | xnu-1504.15.3 (Mac OS X 10.6.8) as a 64-bit PowerPC kernel (`src/p20-xnu/build.sh`) | Runs Leopard and Apple's Snow Leopard builds without the memory limits of a 32-bit kernel |

The 6 changes of the trial and of the 32-bit kernel:

| Change | Reason |
|---|---|
| Processor version | The kernel does not recognise POWER8 and returns to the firmware layer |
| Clearing of memory by `dcbz` | `dcbz` clears 128 bytes on POWER8; the kernel expects 32 |
| Hypervisor state at `rfid` | Without the change the kernel leaves hypervisor state, and its next access to a hypervisor register fails |
| Serial controller | The kernel searches for a controller that exists only in Macs |
| Fault register at segment faults | POWER8 leaves an old value in the register, and the kernel repeats the fault endlessly |
| Segment entry for copies to and from programs | POWER8 rejects an address with bits the 970 ignores |

The 32-bit kernel also uses 32 segment entries, as many as POWER8 has; the 970 has 64. It writes its text to the console of the
machine's firmware (OPAL) as well as to the screen, from the first line to a panic.

`src/p6-xnu/p8scan.py` lists the instructions of a kernel that POWER8 executes differently from the 970: 974 places in
PowerDarwin's xnu-1228.15.4.

### Graphics

1. Emulated ATI Radeon 9700 in the project's QEMU. Leopard contains Apple's drivers for this card.
2. Driver for the AMD Radeon R7 430, developed against a model of the card in QEMU.

### Programs for other processors

The translation engine (`src/p18-engine`) translates x86 code to POWER8 code ahead of time and stores the result on disk. Static
x86-64 programs for Linux run translated, programs with threads included. Code that a program writes or changes while it runs is
translated at that moment. Signals, 32-bit x86 programs and programs for Mac OS X are not supported.

## Status

State of 29 December 2026. All results come from QEMU. No part has been run on the S822.

| Part | State | Result |
|---|---|---|
| Payload under OPAL | Shown | Starts in 64-bit mode, changes to 32-bit mode, writes to the console |
| OpenBIOS on `powernv8` | Shown | Reaches its prompt and accepts commands |
| Device tree of the 970 class | Shown | Has the properties and values that xnu reads |
| Firmware layer started from any address, as `kexec` leaves it | Shown | A stand-in for `kexec` places the layer and the kernel; the layer moves both and starts the kernel |
| Device tree of an IBM Power System S822L in the firmware layer | Shown | The layer's code, run as a program on the Mac, turns the file of 20 cores, 160 threads and 128 GiB into the kernel's tree with every value kept. A 32-bit kernel gets no RAM between 2 and 4 GiB |
| Kernel start | Shown | xnu-1228.15.4 starts through the firmware layer and prints its version |
| Kernel start without a typed command | Shown | An entry of petitboot starts the layer and the 64-bit kernel with the entry's arguments. A damaged file is refused with a message |
| Start from a startup disk | Shown | petitboot reads its menu from the FAT partition of the disk and starts the layer and the 64-bit kernel without a key. After a set whose kernel stops, the next start takes the set before |
| Leopard from the startup disk | Shown | petitboot starts the installed Leopard from its own disk, without a file given to QEMU and without a typed word, to the desktop. Programs open and take input. Shutdown, a second start and a restart work |
| Command prompt | Shown | A shell runs from a memory disk and executes programs. One thread is in use. The prompt takes no keyboard input |
| Apple's platform driver | Shown | AppleMacRISC4PE runs unchanged up to the search for the root device |
| Platform driver built from Apple's source | Shown | AppleMacRISC4PE with 3 patches starts the boot processor and does not wait for parts that POWER8 lacks. It works together with the driver of the interrupt controller. The kernel reaches the same prompt. One thread is in use |
| PCI bus and emulated Radeon 9700 on `powernv8` | Shown | The console appears on the card, and Apple's driver starts its accelerator |
| DMA and interrupts for PCI devices on `powernv8` | Shown | QEMU's test device `edu` copies blocks to and from memory, and each of its interrupts reaches the driver once |
| Leopard 10.5.4 on `mac99` | Shown | The desktop runs on the emulated Radeon 9700 with Quartz Extreme and Core Image |
| xnu-1228.15.4 built from source, without the changes for POWER8 | Shown | Has every function of PowerDarwin's kernel and starts PowerDarwin on `mac99` |
| Changes for POWER8 in the source of xnu | Shown | The kernel built from source with the 6 changes reaches the same prompt on `powernv8`. The same kernel starts PowerDarwin on `mac99` |
| Programs that use the 32-byte `dcbz` | Shown | The kernel replaces the instruction in memory when the program first executes the page, and clears 32 bytes when the replacement traps. The program's file stays unchanged. Shown in QEMU, not on a real POWER8 |
| Kernel extensions built on the development Mac | Shown | Load and run in a PowerPC guest |
| Snow Leopard kernel, build 10A190 | Shown in part | Starts on `powernv8` and stops where no platform driver matches. The builds run on the 64-bit kernel instead |
| Strict POWER8 mode of the project's QEMU | Shown | Keeps an old address translation until the correct instruction removes it, and reports instructions that POWER8 executes differently. Raises the interrupt of POWER8 at an instruction that does not accept a single-precision denormal |
| x86 decoder | Shown | Agrees with LLVM and GNU objdump in 135,911,409 cases, except for listed differences |
| Translation of x86-64 programs ahead of time | Shown in part | Static Linux programs, among them busybox and bash, give the same output as in QEMU's x86-64 emulation. A second start uses the translation kept on disk. Programs with 8 threads run. Shown in emulation, not on a real POWER8: the order in which its processors see the accesses of others is not shown |
| Translation while a program runs | Shown in part | Single instructions, x87, MMX and SSE to SSE4.2 included, give the results captured on x86 processors. Programs that write, change and compile x86 code while they run give the same output as in QEMU's x86-64 emulation. Several threads make code at the same time, and one changes code that others run |
| Leopard 10.5.8 from its own disk on `powernv8` | Shown | Apple's AHCI driver runs an emulated AHCI disk. The single-user prompt appears, and a file written there is still there after a new start |
| Leopard's desktop on `powernv8` | Shown | Started with one command, on the emulated Radeon 9700 with 1 thread and 16 GB. Programs open and take input. Restart and shutdown work, and the disk keeps its contents. In some starts most icons of the Dock are not drawn |
| 64-bit kernel | Shown | xnu-1504.15.3 for 64-bit PowerPC runs Leopard's desktop from its disk with 16 GB. Software draws the picture, since Apple's 32-bit graphics drivers do not load in this kernel |
| Memory of the 64-bit kernel | Shown | On emulated machines with 4 to 128 GiB a program writes and reads back 3 to 6 GiB without an error, also with the memory of a second chip at 32 TiB. Leopard's desktop runs with 1 TiB, most of it unused |
| Threads of the 64-bit kernel | Shown | Leopard runs on 2 processors with 16 threads in total. System Profiler counts processors, cores and threads separately |
| Panic of the 64-bit kernel | Shown | After a panic the machine restarts by itself, and the next start shows the last messages and the text of the panic. A processor that takes no more timer interruptions is named in a message. The text is lost when the restart clears the memory |
| Programs in little-endian byte order | Shown | The 64-bit kernel runs each thread of a program in big-endian or little-endian order, and a thread changes its order by itself. A static little-endian program for 64-bit PowerPC runs in Leopard. A static x86-64 program without SSE, translated to POWER8 code, runs there in either order and gives the same output. On the emulated Power Mac G5, whose processor has one order, the kernel refuses the other one with an error. Shown in QEMU, not on a real POWER8 |
| Registers of POWER8 for programs | Shown | A program uses VSX with its 64 registers, the target address register, the data stream control register, the registers of event-based branches, and each rounding of decimal numbers. Each thread keeps its own through switches, signals, page faults and forks. `sysctl hw.optional` names what the processor has and the kernel serves. Transactions, branch history and the counters end the program with an illegal instruction. Shown in QEMU, not on a real POWER8 |
| Machine without a graphics card | Shown | Leopard on the 64-bit kernel starts without any display device, is used over ssh and by a login on the serial console, and shuts down. The same disk starts to its desktop with a card. The login on the serial console is there with a card too. Shown on an emulated machine |
| Machines joined to a cluster | Shown | Two emulated machines on one cable, one of them without a graphics card, find each other without an address set by hand. System Profiler on each lists both with their processors, memory, versions and links, and shows a machine that was switched off as down. Not tried between real machines |
| File systems of the 64-bit kernel | Shown | Leopard reads and writes HFS+, FAT and NTFS disks, mounts audio CDs, attaches disk images, and mounts Windows shares and WebDAV folders. An NTFS disk is mounted read-only until it is mounted again for writing. The shares came from servers in the guest itself |
| 64-bit kernel on a Power Mac G5 | Shown on an emulated machine | Leopard's single-user shell runs on two PowerPC 970FX from the installed disk. Apple's drivers of the platform, the interrupt controller, the PCI bridges, the USB ports and the SATA disk are built for 64-bit PowerPC. The desktop does not run on it |
| PPP on the 64-bit kernel | Shown | Leopard connects over pseudo terminals, and to a second emulated machine over PPPoE, L2TP without IPsec and PPTP with encryption. Neither machine needs a graphics device for it. No modem and no provider was called |
| Snow Leopard, builds 10A96 and 10A190, on the 64-bit kernel | Shown | Both start from their own disks to the desktop, which accepts input. Software draws the picture |
| OpenGL driver of the project for the Radeon 9700 | Shown | A 64-bit program draws through Mesa in Leopard on the emulated G5 machine. Not in use on `powernv8` |
| Programs in the ROM of the R7 430 | Shown | The start of the card and the tables of one mode set, 1024x768, run to their end as a program on the Mac, with no card. A big-endian build writes the same log. The answers of the card are invented where a program waits |
| Driver for the R7 430 | Shown on a model of the card | In Leopard on the 64-bit kernel the driver starts a model of the card in QEMU from its power-on: the start-up program of the card's own ROM, the memory controller, a mode over DisplayPort. The kernel's text and Leopard's desktop, drawn by software, appear on it. A damaged ROM is refused. Not tried on a real card |

## Test machines

| Machine | Role |
|---|---|
| S822 #1 | Target of the port |
| S822 #2 | Second server |
| Development Mac | Build machine; runs QEMU |

### S822 #1 and S822 #2

Both servers are of model 8284-22A. S822 #2 has the specifications and connections of S822 #1, without a graphics card and
without a SAS adapter. Source: the records of the machines from November 2026.

| Item | S822 #1 | S822 #2 |
|---|---|---|
| Processors | 2 × POWER8 with 10 cores each at 3.42 GHz; 20 cores, 160 threads | Not recorded |
| Memory | Capacity not recorded | As S822 #1 |
| Firmware | FW860.30, OPAL with petitboot | Not recorded |
| Graphics | AMD Radeon R7 430 (Oland, PCI ID 1002:6611); IBM GXT145 | None |
| Ethernet | 2 × Broadcom BCM5719, 8 ports of 1 Gb/s in total | 2 × Broadcom BCM5719, 8 ports of 1 Gb/s in total |
| Fibre Channel | Emulex adapter, not in use | Not recorded |
| Storage | SAS adapter with SAS disks | None |
| USB | Texas Instruments TUSB73x0 (xHCI), 2 USB 3.0 ports at the front | Not recorded |
| Console | Serial over LAN through the service processor (IPMI) | Not recorded |
| Host system | Gentoo Linux, ppc64 big-endian | None recorded |

### Development Mac

| Item | Specification |
|---|---|
| Model | MacBook Pro (MacBookPro18,2) |
| Processor | Apple M1 Max, 10 cores |
| Memory | 64 GB |
| System | macOS 27.2.1 (26B131) |

### Emulated machines

Configurations of QEMU for development. QEMU emulates the processor in software (TCG).

| Machine | Processor | Memory | Use |
|---|---|---|---|
| `powernv8` | POWER8, 1 thread | 2 GB | Firmware layer, kernel, drivers |
| `powernv8` | POWER8, 1 thread | 16 GB | Leopard with its desktop |
| `powernv8` | 2 POWER8 processors, 16 threads in total | 16 GB | Leopard on the 64-bit kernel |
| `powernv8` | POWER8, 2 cores with 8 threads each | 5 GB | Memory above 4 GB; device tree with 16 threads |
| `mac99` | PowerPC G4 | 2 GB; 1 GB with the emulated Radeon 9700 | Leopard, PowerDarwin and Snow Leopard guests |
| `mac99` as Power Mac G5 | 2 PowerPC 970FX | 2 GB | Leopard's single-user shell on the 64-bit kernel |

### Model 8284-22A

Source: IBM, *Power System S822 Technical Overview and Introduction*, REDP-5102, sections 1.1 to 1.4 and 2.1.6; threads
per core: IBM, *POWER8 Processor User's Manual* v1.3, section 1.1.

| Item | Specification |
|---|---|
| Processor | 1 or 2 POWER8 modules: 4 cores at 3.02 GHz, 6 at 3.89 GHz, 8 at 4.15 GHz or 10 at 3.42 GHz per module |
| Threads | 8 per core (SMT8), at most 160 |
| Cache | L2: 512 KB per core; L3: 8 MB per core; L4: at most 128 MB per module, in the memory buffers |
| Memory | 16 CDIMM slots, DDR3 ECC at 1600 MHz, at most 1024 GB |
| PCIe slots | Gen3, low profile, hot-swap: 9 with two modules (4 × 16, 5 × 8 lanes), 6 with one (2 × 16, 4 × 8 lanes) |
| Drive bays | 12 SFF, or 8 SFF with 6 bays for 1.8-inch SSDs |
| Power supplies | 2 × 1400 W, redundant, 200 V to 240 V AC |
| Chassis | 2U rack mount, 443 mm × 755 mm × 87 mm, at most 28.6 kg |

## Development environment

Development takes place on the development Mac. S822 #1 serves trials.

| Tool | Version | Use |
|---|---|---|
| QEMU | 11.1.4 | `powernv8`: the POWER8 machine; `mac99`: a Power Mac for guests |
| Project's QEMU | 11.1.4 with patches | Power Mac G5 machine, Radeon cards, Screamer sound device and strict POWER8 mode |
| GCC | 16.2.0 for `powerpc64-linux-gnu` | Firmware layer and payloads |
| binutils | 2.47 for `powerpc64-linux-gnu` | Assembler and linker for these |
| gdb | 18.1 for `powerpc64-linux-gnu` | Kernel debugging through QEMU |
| Docker | | OpenBIOS, and the test bench of the translation engine |
| Apple gcc | 4.2.1, from the 10A190 disc | Kernel extensions and xnu, under Rosetta |
| LLVM | 23.1.7 | Tests of the translation engine |

## Source

### Firmware

| Folder | Content |
|---|---|
| `src/p13-payload` | First payload for POWER8 under OPAL: start, exception vectors, OPAL calls, change to 32-bit mode |
| `src/p6-firmware` | Firmware layer, made from this payload. `bundle.py` joins kernel, drivers and memory disk into one file; `tree-970.txt` defines the device tree |
| `build/openbios-mini` | Patches and build script of OpenBIOS. `patches/powernv` holds the POWER8 part |
| `src/p35-startup` | Startup disk in an image file, for petitboot. `disk.sh` makes it: a GUID partition table, a FAT partition, and a copy of a Mac OS X volume. `grow.sh` makes it as large as the disk it is written to. `set.sh` puts the firmware layer, the kernel and its drivers on the FAT partition, keeps the set before, and lists each file on the disk that is not from Apple. `live.sh` puts a set there over ssh while the disk's own system runs |

### Kernel and drivers

| Folder | Content |
|---|---|
| `src/p6-xnu` | `trialpatch.py`: the 6 changes; `p8scan.py`: the list of instructions; `tools.sh`: the tools that Apple's makefiles require; `build.sh`: the kernel built from Apple's source, with or without the project's patches |
| `src/p6-root` | Memory disk with a shell and test programs |
| `src/p20-xnu` | The 64-bit kernel: patches for xnu-1504.15.3, `build.sh`, and `drivers.sh`, which builds and packs its kernel extensions |
| `src/p20-kextd` | `kextd`, `kextload`, `kextunload` and `kextstat` for Leopard on the 64-bit kernel, and the pages of System Profiler for an IBM machine: Extensions, Hardware, Cluster, Firmware, Vital Product Data, Sensors and Accelerators |
| `src/p39-cluster` | `powerclusterd` and `powercluster`: the service by which joined machines know each other, and its command. `PROTOCOL.md`: what the machines say to each other |
| `src/p6-gdb` | gdb commands for 32-bit and 64-bit xnu: function names, back trace, panic, registers. `trace.sh`: the last functions that a kernel ran, and the functions that it reached. `core.py`: a program's core file with all registers of a POWER8, for the same gdb |
| `src/p17-kexts` | Drivers for `powernv8`. `PowerNVPCI` drives the PCI host bridge, `PowerNVXICS` the interrupt controller. `PowerNVPower` restarts the machine and switches it off, `PowerNVEvents` takes the interrupts of OPAL and passes on the power key, `PowerNVSensors` reads its sensors and service indicators. `AppleMacRISC4PE` is Apple's platform driver with patches for POWER8. `PowerNVAHCI` drives AHCI disks. `PowerNVIPR` drives the volumes of IBM's SAS RAID adapter 57D7, which are read-only unless a boot argument names them. `PowerNVBCM5719` drives the four ports of the Broadcom BCM5719 network chip, `PowerNVE1000e` the Intel 82574L. For the 64-bit kernel: Apple's driver families, file systems, `BootCache` and PPP with PPPoE, L2TP and PPTP, built from their source with patches, and an own `DiskImages` |
| `src/p2-kextbuild` | Toolchain and build script for PowerPC kernel extensions |
| `src/sl-powernv8` | Loader for the trial of the Snow Leopard kernel |

### Guests and emulation

| Folder | Content |
|---|---|
| `src/p16-qemu` | Patches and build script of the project's QEMU |
| `src/p2-guests` | Start, recording and unattended installation of Mac OS X guests |
| `src/p10-atom` | The programs in the ROM of the Radeon R7 430, run without the card; list of the registers they use |
| `src/p4-cards` | Start of Leopard with the emulated Radeon 9700 |
| `src/p4-r7430` | The driver for the Radeon R7 430, made on the hardware library of Firebrand. The model of the card is in `src/p16-qemu/patches/r7430` |
| `src/p36-leopard` | `run.sh`, which starts Leopard or a Snow Leopard build on `powernv8` with one command, Leopard also by petitboot from a startup disk; its disk and driver package; a QEMU plugin that finds each 32-byte `dcbz` a guest executes |
| `src/p40-g5` | Leopard on the 64-bit kernel on an emulated Power Mac G5: `run.sh`, which starts it with one command, its boot disk, and patches that bring Apple's drivers for the G5 to 64-bit PowerPC |
| `src/p36-accel`, `src/p36-gl`, `src/p36-r300` | The project's driver for the emulated Radeon 9700: kernel extension, OpenGL bundle made from Mesa, and a trial of Mesa's r300 driver on the card's model |
| `src/p2-snowleopard` | List of the PowerPC parts that Snow Leopard needs, with their state in each build, the adaptation of `ApplePMU.kext`, and `build.sh`, which builds the missing kernel extensions from Apple's source with the patches here |

### Translation engine

| Folder | Content |
|---|---|
| `src/p18-engine` | x86 decoder (`decode`), the table of the instruction forms (`instructions.tsv`), translation ahead of time through LLVM (`lift`), translation while a program runs (`jit`), the runtime for Linux programs (`runtime`), and the translations kept on disk (`cache`) |

### Little-endian kernel

| Folder | Content |
|---|---|
| `src/p29-xnu` | Start code of a little-endian kernel, and the tool that writes its file |

### S822

| Folder | Content |
|---|---|
| `src/p15-gentoo` | Installation of Gentoo Linux on the S822 in 6 steps, with kernel configuration and patches. The command `drive.sh` does all the steps from a Mac over the network and the console. Not run on the S822 |

The labels `p2` to `p18` number the parts of the project. The numbers do not state the order of work.

## Build and start

1. Build OpenBIOS: `build/openbios-mini/build.sh powernv`\
   Result: `build/openbios-mini/out/openbios-powernv.elf`
2. Build the firmware layer: `make -C src/p6-firmware`\
   Result: `src/p6-firmware/out/payload64.elf`
3. Start the firmware layer in QEMU:\
   `qemu-system-ppc64 -M powernv8 -m 2G -nographic -kernel src/p6-firmware/out/payload64.elf`\
   Result: the prompt `0 >` of OpenBIOS on the console

`src/p6-xnu/build.sh plain` builds the kernel xnu-1228.15.4 from Apple's source and prints the folder that contains
`mach_kernel`. This kernel has no changes for POWER8. It runs on `mac99`. `src/p6-xnu/build.sh patched` builds the kernel with
the changes. It runs on `powernv8` through the firmware layer and on `mac99`.

The compiler paths are those of the development Mac. `CROSS=<prefix>` selects another compiler in step 2.

## Origin and licences

- Apple's software is not included. The scripts read it from the installation discs. `src/p2-guests/leopard-screens`
  contains small screen images of the installer, by which the unattended installation recognises its steps.
- Patches for QEMU and OpenBIOS name the project and commit of their origin and remain under the licences of those projects.
- The driver for the R7 430 contains the hardware library of [Firebrand](https://github.com/jbettcher-wg/firebrand) (MIT). The build
  takes it from its repository. The ROM of the card is not included, nor is the microcode of AMD that the driver loads into the
  memory controller: `oland_mc.bin` and `si58_mc.bin` from the folder `amdgpu` of
  [linux-firmware](https://gitlab.com/kernel-firmware/linux-firmware), named with `MICROCODE`.
- The repository has no licence file.

## Terms

| Term | Meaning |
|---|---|
| Firmware layer | The project's program between OPAL and Mac OS X |
| Driver package | A file that contains the kernel extensions for the start (mkext) |
| Guest | A Mac OS X system that runs in QEMU |
| IOKit | The driver architecture of Mac OS X |
| Kernel extension | A module that the kernel loads, in most cases a driver |
| Memory disk | A volume in memory that serves as root volume |
| OPAL | The firmware of POWER machines that start an operating system directly, without IBM's hypervisor PowerVM |
| OpenBIOS | An open implementation of Open Firmware |
| petitboot | The boot menu of OPAL machines |
| `mac99`, `powernv8` | Machines of QEMU: a Power Mac, and a POWER8 machine with OPAL |
| PowerDarwin | A Darwin 9.8 system for PowerPC, built from the sources Apple published |
| S822 | The IBM Power System S822, model 8284-22A |
| skiboot | The program that implements OPAL |
| xnu | The kernel of Mac OS X and macOS |
