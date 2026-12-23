/*
 * Read before every file: the arm64 headers stand in for a machine layer that is not written yet, and these are the
 * compiler's arm builtins they use, as PowerPC instructions (barriers) or as functions the trial leaves absent.
 */
#ifndef PPC64LE_TRIAL_H
#define PPC64LE_TRIAL_H

#ifndef __ASSEMBLER__
extern unsigned long long arm_rsr64_absent(const char *);
extern void arm_wsr64_absent(const char *, unsigned long long);

#define __builtin_arm_rsr64(name)       arm_rsr64_absent(name)
#define __builtin_arm_wsr64(name, v)    arm_wsr64_absent(name, v)
#define __builtin_arm_dsb(kind)         __asm__ volatile ("sync" : : : "memory")
#define __builtin_arm_dmb(kind)         __asm__ volatile ("sync" : : : "memory")
#define __builtin_arm_isb(kind)         __asm__ volatile ("isync" : : : "memory")
#endif

#endif
