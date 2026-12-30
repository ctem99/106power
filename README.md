# 106power

Operating system for IBM Power that runs the programs of Mac OS X. The first machine is the IBM Power System S822, a server with
POWER8 processors.

The kernel, the drivers and the startup from the machine's firmware belong to the project. The kernel is built from the source of
xnu that Apple published. Libraries, programs and desktop come from an installed release of Mac OS X. Mac OS X 10.5.8 Leopard
runs on the S822 from its own disk, without another system beneath it.

The last PowerPC Macs contain the PowerPC 970 (G5). POWER8 executes PowerPC programs directly, so that they require no
emulator. One exception is known: the instruction `dcbz` clears 128 bytes on POWER8 (IBM, *POWER8 Processor User's Manual*
v1.3, section 3.5.7.7), whereas programs for Mac OS X expect 32 bytes. The kernel depends on further properties of the 970 and requires changes.

The repository contains the source of three parts and of the tools that build them:

- firmware that presents the S822 in the form that Mac OS X expects
- a kernel adapted to POWER8
- kernel extensions for the hardware of the S822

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

The target is an operating system of its own for IBM Power on which the programs of the Mac releases run. No release is its base.
The first release covers the PowerPC programs of Mac OS X 10.0 to 10.6.

Releases of Mac OS X that run on the project's kernel:

| Release | On the S822 | In QEMU |
|---|---|---|
| Mac OS X 10.5.8 Leopard | Desktop, from its own disk | Desktop, from its own disk |
| Mac OS X 10.6 Snow Leopard, Apple's builds 10A96 and 10A190 for PowerPC | Not run | Desktop, from their own disks |

Requirements:

- The system shall run on the S822 without Linux, a virtual machine or an emulator beneath it. QEMU serves development
  only.
- The system shall set no limit of its own on memory, processors or threads.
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
2. Driver for the AMD Radeon R7 430, developed against a model of the card in QEMU. It runs on the card of the S822.

### Programs for other processors

The translation engine (`src/p18-engine`) translates x86 code to POWER8 code ahead of time and stores the result on disk. Static
x86-64 programs for Linux run translated, programs with threads included. Code that a program writes or changes while it runs is
translated at that moment. Signals, 32-bit x86 programs and programs for Mac OS X are not supported.

## Status

State of 30 December 2026. The first table holds what has been shown on S822 #1. The second table holds what has been shown on
emulated machines, and names the S822 where a part has been shown there too.

### On the S822

The kernel is the 64-bit kernel, started directly under OPAL. A figure comes from one run unless the row states otherwise.

| Part | State | Result |
|---|---|---|
| 64-bit kernel | Shown | Runs on 160 of 160 threads with 512 GiB of memory, and counts 1 node, 2 processors, 4 chips and 20 cores. A program that keeps all 160 threads busy gives the right sums. The service processor did not reset the machine in 25 minutes of operation |
| Leopard 10.5.8 from its own disk | Shown | Starts from a volume of 570 GB on the SAS adapter to the desktop with Finder and Dock. ssh logins work. 2 GB are written at 153 MB/s and 187 MB/s in two runs. A copied file of 200 MB has the same checksum |
| Driver for the R7 430 | Shown | The kernel's text and the desktop appear at 1920 × 1200. petitboot has started the card before the kernel in this case. The start of the card by the driver itself is shown on the same card with QEMU between card and kernel: start-up program, memory controller and a mode of 1920 × 1200 at 60 Hz over DisplayPort. Software draws the picture |
| Driver for IBM's SAS RAID adapter 57D7 | Shown | The adapter is ready 23.7 s after its start. The driver reads volumes of the project and writes to the one that a boot argument names. It leaves the other volumes alone. A write of 4096 bytes with `fsync` takes 6.29 ms to 7.02 ms, the mean of 200 writes in each of three runs. The loss of power during a write was not tried |
| Driver for the Broadcom BCM5719 | Shown | Finds the 8 ports of both chips. A port receives its address by DHCP after 1 s. 59,228,160 bytes received and 33,554,432 bytes sent have the same checksums in two runs, at 11.4 MB/s over a link of 100 Mbit/s. Over a link of 1000 Mbit/s, 40 MiB arrive in 2 s with the same checksum |
| Driver for the USB 3 controller TUSB73x0 | Shown in part | Finds a wireless receiver with one keyboard and one pointing device, and a storage device. Input from the receiver has not been observed yet |
| Shutdown | Shown | Leopard writes out its disk and switches the S822 off by itself, in 39 s and 41 s in two runs |
| Kernel and drivers compiled on the S822 | Shown | Leopard with Xcode 3.1.4 compiles the kernel in 36 s and the drivers in 104 s, with 40 compilers at once. The S822 starts them from the startup partition of its own disk to the desktop. The firmware layer of this start was built on the development Mac |
| Work of many threads at once | Shown in part | With the kernel's locks divided, 160 processes make 54,146,006 empty system calls per second, against 379,483 before. 20 compilers at once translate 187 small C files per second, against 34 before. More compilers are slower: 103 files per second with 160 |

Known limits on the S822:

- Large Ethernet frames are lost while all eight ports are active, because the receive queues of the ports hold almost all network
  buffers of the kernel. They pass after the seven ports without a cable are switched off.
- 4 of 16 starts by `kexec` stopped in the Linux of petitboot, before the firmware layer.
- The system stopped once, with 160 compilers and a DTrace script that followed stack frames running. The cause is not shown on
  the S822. In QEMU the same script ended the kernel through a read of a wrong address, and the kernel now answers such a read
  with an error.
- System Profiler gives 8 MB of video memory for the R7 430, which has 2048 MB. Seen with QEMU between card and kernel.

### On emulated machines

| Part | State | Result |
|---|---|---|
| Payload under OPAL | Shown | Starts in 64-bit mode, changes to 32-bit mode, writes to the console |
| OpenBIOS on `powernv8` | Shown | Reaches its prompt and accepts commands |
| Device tree of the 970 class | Shown | Has the properties and values that xnu reads |
| Firmware layer started from any address, as `kexec` leaves it | Shown | A stand-in for `kexec` places the layer and the kernel; the layer moves both and starts the kernel. On the S822 the `kexec` of petitboot starts the layer |
| Device tree of an IBM Power System S822L in the firmware layer | Shown | The layer's code, run as a program on the Mac, turns the file of 20 cores, 160 threads and 128 GiB into the kernel's tree with every value kept. A 32-bit kernel gets no RAM between 2 and 4 GiB |
| Kernel start | Shown | xnu-1228.15.4 starts through the firmware layer and prints its version |
| Kernel start without a typed command | Shown | An entry of petitboot starts the layer and the 64-bit kernel with the entry's arguments. A damaged file is refused with a message. On the S822 an entry of petitboot starts both as well |
| Start from a startup disk | Shown | petitboot reads its menu from the FAT partition of the disk and starts the layer and the 64-bit kernel without a key. After a set whose kernel stops, the next start takes the set before. On the S822 the kernel starts from the startup partition of the disk; the return to the set before is shown in QEMU only |
| Leopard from the startup disk | Shown | petitboot starts the installed Leopard from its own disk, without a file given to QEMU and without a typed word, to the desktop. Programs open and take input. Shutdown, a second start and a restart work. Leopard also starts from its own disk on the S822 |
| Command prompt | Shown | A shell runs from a memory disk and executes programs. One thread is in use. The prompt takes no keyboard input |
| Apple's platform driver | Shown | AppleMacRISC4PE runs unchanged up to the search for the root device |
| Platform driver built from Apple's source | Shown | AppleMacRISC4PE with 3 patches starts the boot processor and does not wait for parts that POWER8 lacks. It works together with the driver of the interrupt controller. The kernel reaches the same prompt. One thread is in use |
| PCI bus and emulated Radeon 9700 on `powernv8` | Shown | The console appears on the card, and Apple's driver starts its accelerator |
| DMA and interrupts for PCI devices on `powernv8` | Shown | QEMU's test device `edu` copies blocks to and from memory, and each of its interrupts reaches the driver once |
| Leopard 10.5.4 on `mac99` | Shown | The desktop runs on the emulated Radeon 9700 with Quartz Extreme and Core Image |
| xnu-1228.15.4 built from source, without the changes for POWER8 | Shown | Has every function of PowerDarwin's kernel and starts PowerDarwin on `mac99` |
| Changes for POWER8 in the source of xnu | Shown | The kernel built from source with the 6 changes reaches the same prompt on `powernv8`. The same kernel starts PowerDarwin on `mac99` |
| Programs that use the 32-byte `dcbz` | Shown | The kernel replaces the instruction in memory when the program first executes the page, and clears 32 bytes when the replacement traps. The program's file stays unchanged. On the S822 one case is shown: at a page without access the instruction gives a 32-bit program the signal of an ordinary store |
| Kernel extensions built on the development Mac | Shown | Load and run in a PowerPC guest |
| Snow Leopard kernel, build 10A190 | Shown in part | Starts on `powernv8` and stops where no platform driver matches. The builds run on the 64-bit kernel instead |
| Strict POWER8 mode of the project's QEMU | Shown | Keeps an old address translation until the correct instruction removes it, and reports instructions that POWER8 executes differently. Raises the interrupt of POWER8 at an instruction that does not accept a single-precision denormal |
| x86 decoder | Shown | Agrees with LLVM and GNU objdump in 135,911,409 cases, except for listed differences |
| Translation of x86-64 programs ahead of time | Shown in part | Static Linux programs, among them busybox and bash, give the same output as in QEMU's x86-64 emulation. A second start uses the translation kept on disk. Programs with 8 threads run. Shown in emulation, not on a real POWER8: the order in which its processors see the accesses of others is not shown |
| Translation while a program runs | Shown in part | Single instructions, x87, MMX and SSE to SSE4.2 included, give the results captured on x86 processors. Programs that write, change and compile x86 code while they run give the same output as in QEMU's x86-64 emulation. Several threads make code at the same time, and one changes code that others run |
| Leopard 10.5.8 from its own disk on `powernv8` | Shown | Apple's AHCI driver runs an emulated AHCI disk. The single-user prompt appears, and a file written there is still there after a new start |
| Leopard's desktop on `powernv8` | Shown | Started with one command, on the emulated Radeon 9700 with 1 thread and 16 GB. Programs open and take input. Restart and shutdown work, and the disk keeps its contents. In some starts most icons of the Dock are not drawn |
| 64-bit kernel | Shown | xnu-1504.15.3 for 64-bit PowerPC runs Leopard's desktop from its disk with 16 GB. Software draws the picture, since Apple's 32-bit graphics drivers do not load in this kernel. The kernel runs on the S822 too |
| Memory of the 64-bit kernel | Shown | On emulated machines with 4 to 128 GiB a program writes and reads back 3 to 6 GiB without an error, also with the memory of a second chip at 32 TiB. Leopard's desktop runs with 1 TiB, most of it unused. On the S822 the kernel has 512 GiB |
| Threads of the 64-bit kernel | Shown | Leopard runs on 2 processors with 16 threads in total. System Profiler counts processors, cores and threads separately. On the S822 the kernel runs on 160 threads |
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
| Driver for the R7 430 on a model of the card | Shown | In Leopard on the 64-bit kernel the driver starts a model of the card in QEMU from its power-on: the start-up program of the card's own ROM, the memory controller, a mode over DisplayPort. The kernel's text and Leopard's desktop, drawn by software, appear on it. A damaged ROM is refused |
| Driver for the SAS RAID adapter 57D7 on a model of the adapter | Shown | Leopard starts from a volume of the model to the desktop. A file of 1 GiB has the same checksum in the guest and outside. Files stay right through resets, unanswered requests and failed commands during writes. Volumes that no boot argument names cannot be written |
| Driver for the BCM5719 on a model of the chip | Shown | Four ports receive addresses by DHCP. 1 GiB passes in each direction with the same checksum. Frames of 9014 bytes pass in both directions |
| USB 3 | Shown | Leopard takes the input of a keyboard and a mouse on an xHCI controller, among them a model of the TUSB73x0. 100 MB copied to a USB stick and back have the same checksum. Sound, cameras and sleep are not shown |
| Programs of Leopard on Snow Leopard, build 10A190 | Shown in part | Dock, Finder and SystemUIServer of 10.5.8 run on the libraries of 10A190 with four added libraries. 289 of 319 command-line programs of 10.5.8 answer `--help` as on 10.5.8 |

## Test machines

| Machine | Role |
|---|---|
| S822 #1 | Target of the port |
| S822 #2 | Second server |
| Development Mac | Build machine; runs QEMU |

### S822 #1 and S822 #2

Both servers are of model 8284-22A. S822 #2 has the specifications and connections of S822 #1, without a graphics card and
without a SAS adapter. Source: the records of the machines from November 2026, and readings on S822 #1 from December 2026.

| Item | S822 #1 | S822 #2 |
|---|---|---|
| Processors | 2 × POWER8 with 10 cores each at 3.42 GHz; 20 cores, 160 threads | Not recorded |
| Memory | 512 GiB | As S822 #1 |
| Firmware | FW860.30, OPAL with petitboot 1.4.2 | Not recorded |
| Graphics | AMD Radeon R7 430 (Oland, PCI ID 1002:6611); IBM GXT145 | None |
| Ethernet | 2 × Broadcom BCM5719, 8 ports of 1 Gb/s in total | 2 × Broadcom BCM5719, 8 ports of 1 Gb/s in total |
| Fibre Channel | Emulex adapter, not in use | Not recorded |
| Storage | IBM SAS RAID adapter 57D7 with 8 SAS disks | None |
| USB | Texas Instruments TUSB73x0 (xHCI), 2 USB 3.0 ports at the front | Not recorded |
| Console | Serial over LAN through the service processor (IPMI) | Not recorded |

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

Development takes place on the development Mac. S822 #1 runs the system and compiles its kernel and drivers.

| Tool | Version | Use |
|---|---|---|
| QEMU | 11.1.4 | `powernv8`: the POWER8 machine; `mac99`: a Power Mac for guests |
| Project's QEMU | 11.1.4 with patches | Power Mac G5 machine, Radeon cards, Screamer sound device and strict POWER8 mode |
| GCC | 16.2.0 for `powerpc64-linux-gnu` | Firmware layer and payloads |
| binutils | 2.47 for `powerpc64-linux-gnu` | Assembler and linker for these |
| gdb | 18.1 for `powerpc64-linux-gnu` | Kernel debugging through QEMU |
| Docker | | OpenBIOS, and the test bench of the translation engine |
| Apple gcc | 4.2.1, from the 10A190 disc | Kernel extensions and xnu, under Rosetta |
| Xcode | 3.1.4 | Kernel and drivers compiled on the S822, in Leopard |
| LLVM | 23.1.7 | Tests of the translation engine |

## Source

### Firmware

| Folder | Content |
|---|---|
| `src/p13-payload` | First payload for POWER8 under OPAL: start, exception vectors, OPAL calls, change to 32-bit mode |
| `src/p6-firmware` | Firmware layer, made from this payload. `bundle.py` joins kernel, drivers and memory disk into one file; `tree-970.txt` defines the device tree |
| `build/openbios-mini` | Patches and build script of OpenBIOS. `patches/powernv` holds the POWER8 part |
| `src/p35-startup` | Startup disk in an image file, for petitboot. `disk.sh` makes it: a GUID partition table, a FAT partition, and a copy of a Mac OS X volume. `grow.sh` makes it as large as the disk it is written to. `set.sh` puts the firmware layer, the kernel and its drivers on the FAT partition, keeps the set before, and lists each file on the disk that is not from Apple. `live.sh` puts a set there over ssh while the disk's own system runs. `beside.sh` keeps the sets on a disk whose machine starts another system by default |
| `src/p6-kexec` | Start of the firmware layer and a kernel by `kexec` from petitboot's own Linux in QEMU |

### Kernel and drivers

| Folder | Content |
|---|---|
| `src/p6-xnu` | `trialpatch.py`: the 6 changes; `p8scan.py`: the list of instructions; `tools.sh`: the tools that Apple's makefiles require; `build.sh`: the kernel built from Apple's source, with or without the project's patches |
| `src/p6-root` | Memory disk with a shell and test programs |
| `src/p20-xnu` | The 64-bit kernel: patches for xnu-1504.15.3, `build.sh`, and `drivers.sh`, which builds and packs its kernel extensions |
| `src/p20-measure` | Memory disk with a program that measures the kernel's work per second and finds the locks that many processors wait for |
| `src/p20-kextd` | `kextd`, `kextload`, `kextunload` and `kextstat` for Leopard on the 64-bit kernel, and the pages of System Profiler for an IBM machine: Extensions, Hardware, Cluster, Firmware, Vital Product Data, Sensors and Accelerators |
| `src/p39-cluster` | `powerclusterd` and `powercluster`: the service by which joined machines know each other, and its command. `PROTOCOL.md`: what the machines say to each other |
| `src/p6-gdb` | gdb commands for 32-bit and 64-bit xnu: function names, back trace, panic, registers. `trace.sh`: the last functions that a kernel ran, and the functions that it reached. `core.py`: a program's core file with all registers of a POWER8, for the same gdb |
| `src/p17-kexts` | Drivers for `powernv8`. `PowerNVPCI` drives the PCI host bridge, `PowerNVXICS` the interrupt controller. `PowerNVPower` restarts the machine and switches it off, `PowerNVEvents` takes the interrupts of OPAL and passes on the power key, `PowerNVSensors` reads its sensors and service indicators. `AppleMacRISC4PE` is Apple's platform driver with patches for POWER8. `PowerNVAHCI` drives AHCI disks. `PowerNVIPR` drives the volumes of IBM's SAS RAID adapter 57D7, which are read-only unless a boot argument names them. `PowerNVBCM5719` drives the four ports of the Broadcom BCM5719 network chip, `PowerNVE1000e` the Intel 82574L. For the 64-bit kernel: Apple's driver families, USB with an xHCI driver among them, file systems, `BootCache` and PPP with PPPoE, L2TP and PPTP, built from their source with patches, and an own `DiskImages` |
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
| `src/p38-snowleopard` | Comparison of Mac OS X 10.6.8 with Apple's PowerPC builds, part by part (`parts.tsv`). `build.py` builds libraries of 10.6.8 for 64-bit PowerPC from Apple's source. `forms` holds the libraries by which 10A190 serves programs of 10.5.8 |

### Translation engine

| Folder | Content |
|---|---|
| `src/p18-engine` | x86 decoder (`decode`), the table of the instruction forms (`instructions.tsv`), translation ahead of time through LLVM (`lift`), translation while a program runs (`jit`), the runtime for Linux programs (`runtime`), and the translations kept on disk (`cache`) |

### Programs of macOS 27

These programs run on the development Mac.

| Folder | Content |
|---|---|
| `src/p32-metal` | Lists of the shaders in Metal libraries, and scenes drawn by Metal and by Vulkan for comparison |
| `src/p48-windows` | Window server that answers the messages of macOS 27 and writes each window as a picture |
| `src/p49-services` | Service manager that answers the look-up messages of macOS 27 from a list of permitted names |

### Little-endian kernel

| Folder | Content |
|---|---|
| `src/p29-xnu` | Start code of a little-endian kernel, and the tool that writes its file |

### S822

| Folder | Content |
|---|---|
| `src/p7-first` | `first.sh`, which switches an S822 on through its service processor, starts the firmware layer and the kernel by `kexec`, follows the console and runs programs there. `rehearse.sh` does the same with an emulated S822. `to-disk.py` writes a startup disk to a volume of the S822 |
| `src/p15-gentoo` | Installation of Gentoo Linux on the S822 in 6 steps, with kernel configuration and patches. The command `drive.sh` does all the steps from a Mac over the network and the console. Not run on the S822 |

The labels `p2` to `p49` number the parts of the project. The numbers do not state the order of work.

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
