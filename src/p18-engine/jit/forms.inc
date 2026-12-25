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
T_A_B(lqarx, 0x7C000228) T_A_B(stqcx_, 0x7C00016D)
// the cache line at A + B; T is the kind of access that is foretold
T_A_B(dcbt, 0x7C00022C) T_A_B(dcbtst, 0x7C0001EC) T_A_B(dcbf, 0x7C0000AC)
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
// a register: the link and count registers are the special registers 8 and 9, the time base is 268
ONE_T(mflr, 0x7C0802A6) ONE_T(mtlr, 0x7C0803A6) ONE_T(mtctr, 0x7C0903A6) ONE_T(mftb, 0x7C0C42A6)
// nothing
WHOLE(sync, 0x7C0004AC) WHOLE(lwsync, 0x7C2004AC) WHOLE(blr, 0x4E800020) WHOLE(bctr, 0x4E800420)
WHOLE(bctrl, 0x4E800421)
// Vector registers, by the numbers VMX has for them: the words of the forms of VSX have the bits set that say so.
// T, A, B
T_A_B(vaddubm, 0x10000000) T_A_B(vadduhm, 0x10000040) T_A_B(vadduwm, 0x10000080) T_A_B(vaddudm, 0x100000C0)
T_A_B(vsububm, 0x10000400) T_A_B(vsubuhm, 0x10000440) T_A_B(vsubuwm, 0x10000480) T_A_B(vsubudm, 0x100004C0)
T_A_B(vaddsbs, 0x10000300) T_A_B(vaddshs, 0x10000340) T_A_B(vaddubs, 0x10000200) T_A_B(vadduhs, 0x10000240)
T_A_B(vsubsbs, 0x10000700) T_A_B(vsubshs, 0x10000740) T_A_B(vsububs, 0x10000600) T_A_B(vsubuhs, 0x10000640)
T_A_B(vminub, 0x10000202) T_A_B(vminuh, 0x10000242) T_A_B(vminuw, 0x10000282) T_A_B(vminsb, 0x10000302)
T_A_B(vminsh, 0x10000342) T_A_B(vminsw, 0x10000382) T_A_B(vmaxub, 0x10000002) T_A_B(vmaxuh, 0x10000042)
T_A_B(vmaxuw, 0x10000082) T_A_B(vmaxsb, 0x10000102) T_A_B(vmaxsh, 0x10000142) T_A_B(vmaxsw, 0x10000182)
T_A_B(vavgub, 0x10000402) T_A_B(vavguh, 0x10000442) T_A_B(vcmpequb, 0x10000006) T_A_B(vcmpequh, 0x10000046)
T_A_B(vcmpequw, 0x10000086) T_A_B(vcmpequd, 0x100000C7) T_A_B(vcmpgtsb, 0x10000306) T_A_B(vcmpgtsh, 0x10000346)
T_A_B(vcmpgtsw, 0x10000386) T_A_B(vcmpgtsd, 0x100003C7) T_A_B(vcmpequw_, 0x10000486) T_A_B(vmulesh, 0x10000348)
T_A_B(vmulosh, 0x10000148) T_A_B(vmuleuh, 0x10000248) T_A_B(vmulouh, 0x10000048) T_A_B(vmulouw, 0x10000088)
T_A_B(vmulosw, 0x10000188) T_A_B(vmuluwm, 0x10000089) T_A_B(vsum4ubs, 0x10000608) T_A_B(vsum2sws, 0x10000688)
T_A_B(vbpermq, 0x1000054C) T_A_B(vslh, 0x10000144) T_A_B(vslw, 0x10000184) T_A_B(vsld, 0x100005C4)
T_A_B(vsrh, 0x10000244) T_A_B(vsrw, 0x10000284) T_A_B(vsrd, 0x100006C4) T_A_B(vsrab, 0x10000304)
T_A_B(vsrah, 0x10000344) T_A_B(vsraw, 0x10000384) T_A_B(vmrghb, 0x1000000C) T_A_B(vmrghh, 0x1000004C)
T_A_B(vmrghw, 0x1000008C) T_A_B(vmrglb, 0x1000010C) T_A_B(vmrglh, 0x1000014C) T_A_B(vmrglw, 0x1000018C) T_A_B(vmrgew, 0x1000078C) T_A_B(vmrgow, 0x1000068C) T_A_B(vpkshss, 0x1000018E)
T_A_B(vpkshus, 0x1000010E) T_A_B(vpkswss, 0x100001CE) T_A_B(vpkswus, 0x1000014E) T_A_B(vpkuwum, 0x1000004E)
T_A_B(vpkudum, 0x1000044E) T_A_B(lvsl, 0x7C00000C) T_A_B(lxvd2x, 0x7C000699) T_A_B(stxvd2x, 0x7C000799)
T_A_B(lxsdx, 0x7C000499) T_A_B(stxsdx, 0x7C000599) T_A_B(xxland, 0xF0000417) T_A_B(xxlandc, 0xF0000457)
T_A_B(xxlor, 0xF0000497) T_A_B(xxlorc, 0xF0000557) T_A_B(xxlxor, 0xF00004D7)
// T, B; T, B, the number of a lane
T_B(vupkhsb, 0x1000020E) T_B(vupkhsh, 0x1000024E) T_B(vupkhsw, 0x1000064E)
T_B_N(vsplth, 0x1000024C) T_B_N(vspltw, 0x1000028C) T_B_N(xxspltw, 0xF0000293)
// T, signed 5 bits
T_N(vspltisb, 0x1000030C) T_N(vspltish, 0x1000034C) T_N(vspltisw, 0x1000038C)
// T, A, B, a third register or a number
T_A_B_C(vperm, 0x1000002B) T_A_B_C(vsldoi, 0x1000002C) T_A_B_C(vmladduhm, 0x10000022) T_A_B_C(vmsumshm, 0x10000028)
T_A_B_C(vmhraddshs, 0x10000021) T_A_B_C(xxsel, 0xF000003F)
T_A_B_H(xxpermdi, 0xF0000057) T_A_B_H(xxsldwi, 0xF0000017)
// between a general register and the left half of a vector register
A_S(mfvsrd, 0x7C000067)
T_A(mtvsrd, 0x7C000167)
// Registers of VSX by their numbers there: the vector register n is 32 + n, the floating-point register n is n.
namespace vsx {
// T, A, B
X_T_A_B(xvadddp, 0xF0000300) X_T_A_B(xvsubdp, 0xF0000340) X_T_A_B(xvmuldp, 0xF0000380) X_T_A_B(xvdivdp, 0xF00003C0)
X_T_A_B(xvaddsp, 0xF0000200) X_T_A_B(xvsubsp, 0xF0000240) X_T_A_B(xvmulsp, 0xF0000280) X_T_A_B(xvdivsp, 0xF00002C0)
X_T_A_B(xsadddp, 0xF0000100) X_T_A_B(xssubdp, 0xF0000140) X_T_A_B(xsmuldp, 0xF0000180) X_T_A_B(xsdivdp, 0xF00001C0)
X_T_A_B(xvcmpeqdp, 0xF0000318) X_T_A_B(xvcmpgtdp, 0xF0000358) X_T_A_B(xvcmpgedp, 0xF0000398)
X_T_A_B(xvcmpeqsp, 0xF0000218) X_T_A_B(xvcmpgtsp, 0xF0000258) X_T_A_B(xvcmpgesp, 0xF0000298)
X_T_A_B(xxmrghw, 0xF0000090) X_T_A_B(xxmrglw, 0xF0000190) X_T_A_B(xxlor, 0xF0000490) X_T_A_B(xxlxor, 0xF00004D0) X_T_A_B(xxlnor, 0xF0000510)
// T, A, B, a number; T, A, B, the register of the choice
X_T_A_B_H(xxpermdi, 0xF0000050) X_T_A_B_H(xxsldwi, 0xF0000010)
X_T_A_B_C(xxsel, 0xF0000030)
// T, B; T, B, the number of a lane
X_T_B(xvsqrtdp, 0xF000032C) X_T_B(xvsqrtsp, 0xF000022C) X_T_B(xssqrtdp, 0xF000012C)
X_T_B(xvcvsxwdp, 0xF00003E0) X_T_B(xvcvsxwsp, 0xF00002E0) X_T_B(xscvsxddp, 0xF00005E0) X_T_B(xscvdpspn, 0xF000042C)
X_T_B(fcfids, 0xEC00069C)                        // of registers 0 to 31 alone
X_T_B(xscvspdpn, 0xF000052C) X_T_B(xscvdpsp, 0xF0000424) X_T_B(xvcvspdp, 0xF0000724)
X_T_B(xvcvdpsp, 0xF0000624) X_T_B(xvcvspsxws, 0xF0000260) X_T_B(xvcvdpsxws, 0xF0000360) X_T_B(xscvdpsxds, 0xF0000560)
X_T_B(xvrspic, 0xF00002AC) X_T_B(xvrdpic, 0xF00003AC) X_T_B(xsrdpic, 0xF00001AC)
X_T_B_N(xxspltw, 0xF0000290)
// F, A, B; F, B
X_F_A_B(xstdivdp, 0xF00001E8) X_F_A_B(xvtdivdp, 0xF00003E8) X_F_A_B(xvtdivsp, 0xF00002E8) X_F_A_B(xscmpudp, 0xF0000118)
X_F_B(xstsqrtdp, 0xF00001A8) X_F_B(xvtsqrtdp, 0xF00003A8) X_F_B(xvtsqrtsp, 0xF00002A8)
// between a general register and the left half
X_T_B_A(mtvsrd, 0x7C000166) X_A_T(mfvsrd, 0x7C000066)
}  // namespace vsx
T_B(vrefp, 0x1000010A) T_B(vrsqrtefp, 0x1000014A)
// field 6 of the condition register, at its place among the lower 32 bits; the others are undefined
ONE_T(mfocrf_6, 0x7C102026)
