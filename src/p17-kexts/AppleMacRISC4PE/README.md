# AppleMacRISC4PE for POWER8 under OPAL

The platform driver of the port, for a kernel started through the firmware layer (src/p6-firmware/): Apple's AppleMacRISC4PE,
tag AppleMacRISC4PE-204.0.9 (APSL), with the patches here. `build.sh` takes the source out of Apple's repository at each build;
its head says how it is called. It replaces Apple's kext, whose identifier it keeps, in a driver package made by
src/p6-firmware/mkext.py. tests/p6/platform_driver.sh is its check.

| File | What |
|---|---|
| `patches/0001` | MacRISC4PE without what it asks of a G5: the SPU, U3, power-mgt, the DART, the MPICs, platform functions, the platform plug-ins, the corrections for mac-io devices. The power domains are IOPlatformExpert's own; the machine dozes and never sleeps |
| `patches/0002` | MacRISC4CPU on the processors of skiboot's tree: no wait for KeyLargo, MPIC, U3 and PMU, no search for a way to synchronize time bases; the boot processor is registered with the kernel and started |
| `patches/0003` | no wait of 30 seconds for a clock where the tree has none |
| `Info.plist` | written here, since the tag's project file gives it only in parts; version 2.0.4d106 |

Each patch says in its head what it removes and which lines of xnu or skiboot that rests on.

## Apple's classes, patched

Apple's classes were kept and not replaced by some of our own. What is left of them after the patches, about 500 lines, is what
IOKit asks of any platform driver, and it is matched by names the tree gives already ("MacRISC4", "cpu"). ApplePlatformExpert,
the class below, is in the kernel; nothing it does stands in the way, but for the clock (patch 0003). A class of our own would
have come to the same functions.

It links against com.apple.kernel.iokit, .libkern and .mach and not against the com.apple.kpi ones: the class IOCPU is in no
KPI of xnu-1228.15.4 (config/System6.0.exports has it, config/IOKit.exports and Unsupported.exports do not), and the kernel's
loader refuses to mix the two (libsa/kext.cpp line 467).

## One processor so far

Every thread of the tree gets its MacRISC4CPU, which knows its number and its PIR; only the boot processor's is registered
with the kernel. For the others these are missing, each marked in MacRISC4CPU.cpp:

- startCPU: OPAL_START_CPU with the PIR and the kernel's reset vector; for that a kext must be able to call OPAL
- signalCPU, and ipi_handler as the handler of the interprocessor interrupt: the interrupt presenters of the tree
- numCPUs, now 1, for IOCPUInterruptController: it waits until as many processors have come as it was told
- idle: supports_nap stays 0 until machine_idle uses POWER8's nap instruction

Also not here: a clock driver, restart and power off. The interrupt controller for devices is a kext of its own, as the PCI host
bridges are (src/p17-kexts/PowerNVPCI/); IOCPUInterruptController, which this driver makes, is the processors' side it hooks into.
