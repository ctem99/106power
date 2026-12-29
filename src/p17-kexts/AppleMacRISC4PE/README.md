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
| `patches/0005` | Built for ppc64, `MacRISC4CPU` starts the thread of every processor node and signals it through its interrupt presenter |
| `patches/0006` | A processor that the kernel stops goes back to the firmware and can be started again |
| `patches/0007` | `MacRISC4CPU` counts only the nodes below `/cpus` that have a PIR; the node of the processors' features is none |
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

Each thread in the device tree has a `MacRISC4CPU` with its number and its PIR.

The 64-bit kernel uses every thread. A kernel thread waits until all nodes have their driver. Then it registers and starts the
processors in the order of their numbers:

| Part | Method |
|---|---|
| `startCPU` | `OPAL_START_CPU` with the PIR and the start address that the kernel gives |
| `signalCPU` | The interrupt presenter of the target. `PowerNVXICS` gives it through `callPlatformFunction("xics_signals")` |
| `initCPU` | The new thread enables its interrupt vector and opens its presenter, at each start |
| `quiesceCPU` | The thread closes its presenter and calls `ml_ppc_sleep` of the kernel, which gives it back to the firmware (`OPAL_RETURN_CPU`) |

The boot argument `cpus=` limits the number of processors. The kernel refuses the registration of each further one, and the driver
continues with the next. At the end the driver writes `MacRISC4CPU: N of M threads run` to the console.

`processor_exit` stops a processor and `processor_start` starts it again. The firmware answers `OPAL_START_CPU` with
`OPAL_WRONG_STATE` until the thread has arrived there. `startCPU` repeats the call for up to one second. The boot processor
receives the interrupts of all devices and does not stop.

The 32-bit kernel uses the boot processor only.

## Not included

- A clock driver
- Restart and power off: `src/p17-kexts/PowerNVPower`
