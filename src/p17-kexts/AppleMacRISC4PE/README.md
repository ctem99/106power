# AppleMacRISC4PE for POWER8 under OPAL

The platform driver of Mac OS X for a kernel that the firmware layer (`src/p6-firmware`) starts. The base is Apple's
AppleMacRISC4PE, tag AppleMacRISC4PE-204.0.9 (APSL). The patches of this folder remove the parts that need the hardware of a
Power Mac G5 and bring the processor driver to the device tree of skiboot.

The kext keeps the identifier of Apple's kext and replaces it in the driver package. `src/p6-firmware/mkext.py` makes this package.

## Build

| Command | Result |
|---|---|
| `build.sh -H <headers> -o <folder> [-j <jobs>]` | `AppleMacRISC4PE.kext` for ppc. `<headers>` is the folder of the Kernel.framework headers |
| `build.sh -K <headers> -o <folder> [-j <jobs>]` | `AppleMacRISC4PE.kext` for ppc64. `<headers>` is the folder `EXPORT_HDRS` of the 64-bit kernel, which `src/p20-xnu/build.sh` builds |

`build.sh` exports the source from Apple's repository at each build and applies the patches in the order of their names.

## Files

| File | Content |
|---|---|
| `patches/0001` | `MacRISC4PE` without SPU, U3, power management unit, DART, MPIC, platform functions, platform plug-ins and the corrections for mac-io devices. The root power domain is that of `IOPlatformExpert`. The machine dozes and does not sleep |
| `patches/0002` | `MacRISC4CPU` on the processor nodes of skiboot, without the wait for KeyLargo, MPIC, U3 and PMU and without the synchronization of time bases. The boot processor is registered with the kernel and started |
| `patches/0003` | No wait of 30 seconds for a clock where the device tree has none |
| `patches/0004` | The power parent of a device is its nearest provider in the power plane. Without this a USB controller stays suspended when its hub needs power |
| `Info.plist` | Property list of the kext, version 2.0.4d106. The project file of the tag holds only parts of it |

The head of each patch names the removed parts and the lines of xnu or skiboot on which the change rests.

## Base classes

The classes of Apple stay in use. After the patches they hold about 500 lines, which IOKit requires of any platform driver. IOKit
matches them by names that the device tree contains ("MacRISC4", "cpu"). Their superclass `ApplePlatformExpert` is part of the
kernel.

The kext links against `com.apple.kernel.iokit`, `com.apple.kernel.libkern` and `com.apple.kernel.mach`. The class `IOCPU` is in no
KPI of xnu-1228.15.4: `config/System6.0.exports` contains it, `config/IOKit.exports` and `config/Unsupported.exports` do not. The
loader of the kernel refuses a kext that links against both kinds (`libsa/kext.cpp`, line 467).

## Interrupts

`MacRISC4CPU` makes the `IOCPUInterruptController` of the processors. The driver of the interrupt controller for devices is a
separate kext, `src/p17-kexts/PowerNVXICS`, and registers with this `IOCPUInterruptController`.

`MacRISC4CPU` waits for this registration (`waitQuiet`) before it starts the boot processor. An interrupt that arrives between the
start and the registration has no handler. It is neither accepted nor ended and arrives again at once.

## Processors

Each thread in the device tree has a `MacRISC4CPU` with its number and its PIR. Only the boot processor is registered with the
kernel. Further processors require these parts, each marked in `MacRISC4CPU.cpp`:

| Part | Requirement |
|---|---|
| `startCPU` | `OPAL_START_CPU` with the PIR and the reset vector of the kernel, called through `callPlatformFunction("ml_opal_call")` (`src/p6-xnu/patches/0501-opal-calls.patch`) |
| `signalCPU`, `ipi_handler` | Signals between threads through the interrupt presenters. Each further thread sets the priority of its own presenter |
| `numCPUs` | The number of processors that start, in place of 1. `IOCPUInterruptController` waits until this number of processors is present |
| Idle | The nap instruction of POWER8 in `machine_idle`. Until then `supports_nap` is 0 |

## Not included

- A clock driver
- Restart and power off: `src/p17-kexts/PowerNVPower`
