// The instructions the JIT writes: their words with every field 0, as Power ISA Version 2.07B gives them in its table of
// instructions by mnemonic (Appendix I, PDF pages 1486 to 1514). A macro for each shape says which fields there are and
// their order, that of the assembler: T a target or source in bits 6-10, A and B registers in 11-15 and 16-20, S a source in
// 6-10 with the target in 11-15, F a field of the condition register.

// T, A, signed 16 bits
T_A_I(addi, 0x38000000) T_A_I(addis, 0x3C000000) T_A_I(mulli, 0x1C000000) T_A_I(subfic, 0x20000000)
// A, S, unsigned 16 bits
A_S_I(ori, 0x60000000) A_S_I(oris, 0x64000000) A_S_I(xori, 0x68000000) A_S_I(xoris, 0x6C000000)
A_S_I(andi_, 0x70000000)
// T, displacement, A
T_D_A(lbz, 0x88000000) T_D_A(stb, 0x98000000)
// the same with a displacement that is a multiple of 4
T_DS_A(ld, 0xE8000000) T_DS_A(std, 0xF8000000) T_DS_A(stdu, 0xF8000001)
// T, A, B
T_A_B(add, 0x7C000214) T_A_B(addc, 0x7C000014) T_A_B(adde, 0x7C000114) T_A_B(subf, 0x7C000050) T_A_B(subfc, 0x7C000010)
T_A_B(subfe, 0x7C000110) T_A_B(mulld, 0x7C0001D2) T_A_B(mullw, 0x7C0001D6) T_A_B(mulhd, 0x7C000092)
T_A_B(mulhdu, 0x7C000012) T_A_B(divd, 0x7C0003D2) T_A_B(divdu, 0x7C000392) T_A_B(divw, 0x7C0003D6)
T_A_B(divwu, 0x7C000396)
T_A_B(lbzx, 0x7C0000AE) T_A_B(lhzx, 0x7C00022E) T_A_B(lwzx, 0x7C00002E) T_A_B(ldx, 0x7C00002A)
T_A_B(lhbrx, 0x7C00062C) T_A_B(lwbrx, 0x7C00042C) T_A_B(ldbrx, 0x7C000428)
T_A_B(stbx, 0x7C0001AE) T_A_B(sthx, 0x7C00032E) T_A_B(stwx, 0x7C00012E) T_A_B(stdx, 0x7C00012A)
T_A_B(sthbrx, 0x7C00072C) T_A_B(stwbrx, 0x7C00052C) T_A_B(stdbrx, 0x7C000528)
T_A_B(lbarx, 0x7C000068) T_A_B(lharx, 0x7C0000E8) T_A_B(lwarx, 0x7C000028) T_A_B(ldarx, 0x7C0000A8)
T_A_B(stbcx_, 0x7C00056D) T_A_B(sthcx_, 0x7C0005AD) T_A_B(stwcx_, 0x7C00012D) T_A_B(stdcx_, 0x7C0001AD)
// T, A
T_A(neg, 0x7C0000D0)
// A, S, B
A_S_B(and_, 0x7C000038) A_S_B(andc, 0x7C000078) A_S_B(or_, 0x7C000378) A_S_B(orc, 0x7C000338) A_S_B(xor_, 0x7C000278)
A_S_B(nor, 0x7C0000F8) A_S_B(sld, 0x7C000036) A_S_B(srd, 0x7C000436) A_S_B(srad, 0x7C000634)
// A, S
A_S(extsb, 0x7C000774) A_S(extsh, 0x7C000734) A_S(extsw, 0x7C0007B4) A_S(cntlzd, 0x7C000074) A_S(popcntb, 0x7C0000F4)
A_S(popcntd, 0x7C0003F4)
// A, S, shift
A_S_H(srawi, 0x7C000670) A_S_H6(sradi, 0x7C000674)
// A, S, shift, first and last bit of the mask
A_S_H_B_E(rlwinm, 0x54000000) A_S_H_B_E(rlwimi, 0x50000000) A_S_B_B_E(rlwnm, 0x5C000000)
// A, S, shift, one end of the mask
A_S_H6_M(rldicl, 0x78000000) A_S_H6_M(rldicr, 0x78000004) A_S_H6_M(rldic, 0x78000008) A_S_H6_M(rldimi, 0x7800000C)
A_S_B_M(rldcl, 0x78000010)
// F, A, B; F, A, a constant
F_A_B(cmpd, 0x7C200000) F_A_B(cmpld, 0x7C200040) F_A_B(cmpw, 0x7C000000) F_A_B(cmplw, 0x7C000040)
F_A_I(cmpdi, 0x2C200000) F_A_I(cmpwi, 0x2C000000) F_A_U(cmpldi, 0x28200000) F_A_U(cmplwi, 0x28000000)
// T, A, B, a bit of the condition register
T_A_B_C(isel, 0x7C00001E)
// three bits of the condition register
C_C_C(crxor, 0x4C000182) C_C_C(cror, 0x4C000382) C_C_C(crorc, 0x4C000342)
// a register: the link and count registers are the special registers 8 and 9
ONE_T(mflr, 0x7C0802A6) ONE_T(mtlr, 0x7C0803A6) ONE_T(mtctr, 0x7C0903A6)
// nothing
WHOLE(sync, 0x7C0004AC) WHOLE(lwsync, 0x7C2004AC) WHOLE(blr, 0x4E800020) WHOLE(bctr, 0x4E800420)
WHOLE(bctrl, 0x4E800421)
