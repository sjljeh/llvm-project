//===-- IA64RegisterInfo.td - IA-64 Register File ----------*- tablegen -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Declarations describing the Intel Itanium (IA-64) architectural register
// files (General, Floating-Point, Predicate, Branch, Application, Control, and
// special system registers) per the Intel Itanium Architecture Software
// Developer's Manual, Vol. 1 & Vol. 3.
//
//===----------------------------------------------------------------------===//

let Namespace = "IA64" in {

let FallbackRegAltNameIndex = NoRegAltName in
def ABIRegAltName : RegAltNameIndex;

class IA64Reg<bits<7> Enc, string Name, list<string> Alt = []>
    : Register<Name, Alt> {
  let HWEncoding{6-0} = Enc;
  let RegAltNameIndices = !if(!empty(Alt), []<RegAltNameIndex>, [ABIRegAltName]);
}

class IA64PredReg<bits<6> Enc, string Name, list<string> Alt = []>
    : Register<Name, Alt> {
  let HWEncoding{5-0} = Enc;
  let RegAltNameIndices = !if(!empty(Alt), []<RegAltNameIndex>, [ABIRegAltName]);
}

class IA64BranchReg<bits<3> Enc, string Name, list<string> Alt = []>
    : Register<Name, Alt> {
  let HWEncoding{2-0} = Enc;
  let RegAltNameIndices = !if(!empty(Alt), []<RegAltNameIndex>, [ABIRegAltName]);
}

class IA64SpecReg<string Name, list<string> Alt = []>
    : Register<Name, Alt> {
  let HWEncoding{6-0} = 0;
  let RegAltNameIndices = !if(!empty(Alt), []<RegAltNameIndex>, [ABIRegAltName]);
}

//===----------------------------------------------------------------------===//
// General Registers (GR0..GR127, 64-bit + NaT bit)
//===----------------------------------------------------------------------===//

let isConstant = true in
def R0 : IA64Reg<0, "r0">, DwarfRegNum<[0]>;

def R1 : IA64Reg<1, "r1", ["gp"]>, DwarfRegNum<[1]>;

foreach I = 2-3 in
  def R#I : IA64Reg<I, "r"#I>, DwarfRegNum<[I]>;

// Static callee-saved GRs incur explicit st8.spill/ld8.fill + ar.unat
// save/restore overhead; mark CostPerUse = 1 so RAGreedy strongly prefers
// volatile scratch GRs and hardware-managed RSE stacked locals (R32..R111).
let CostPerUse = [1] in {
  foreach I = 4-7 in
    def R#I : IA64Reg<I, "r"#I>, DwarfRegNum<[I]>;
}

foreach I = 8-11 in
  def R#I : IA64Reg<I, "r"#I>, DwarfRegNum<[I]>;

def R12 : IA64Reg<12, "r12", ["sp"]>, DwarfRegNum<[12]>;
def R13 : IA64Reg<13, "r13", ["tp"]>, DwarfRegNum<[13]>;

foreach I = 14-127 in
  def R#I : IA64Reg<I, "r"#I>, DwarfRegNum<[I]>;

// Virtual stacked output registers OUT0..OUT7 for CodeGen (rewritten to
// physical r(32 + sol + k) during post-RA RSE frame finalization).
foreach I = 0-7 in
  def OUT#I : IA64Reg<0, "out"#I>;

//===----------------------------------------------------------------------===//
// Floating-Point Registers (FR0..FR127, 82-bit; 16-byte spill format)
//===----------------------------------------------------------------------===//

let isConstant = true in {
  def F0 : IA64Reg<0, "f0">, DwarfRegNum<[128]>;
  def F1 : IA64Reg<1, "f1">, DwarfRegNum<[129]>;
}

// Callee-saved FRs incur explicit 16-byte stf.spill/ldf.fill prologue/epilogue
// saves; mark CostPerUse = 1 so RAGreedy strongly prefers volatile FRs
// (F6..F15, F32..F127) unless live across a call in a profitable loop.
let CostPerUse = [1] in {
  foreach I = 2-5 in
    def F#I : IA64Reg<I, "f"#I>, DwarfRegNum<[!add(128, I)]>;
}

foreach I = 6-15 in
  def F#I : IA64Reg<I, "f"#I>, DwarfRegNum<[!add(128, I)]>;

let CostPerUse = [1] in {
  foreach I = 16-31 in
    def F#I : IA64Reg<I, "f"#I>, DwarfRegNum<[!add(128, I)]>;
}

foreach I = 32-127 in
  def F#I : IA64Reg<I, "f"#I>, DwarfRegNum<[!add(128, I)]>;

//===----------------------------------------------------------------------===//
// Predicate Registers (PR0..PR63, 1-bit) and Whole Predicate Register
//===----------------------------------------------------------------------===//

let isConstant = true in
def P0 : IA64PredReg<0, "p0">, DwarfRegNum<[256]>;

foreach I = 1-63 in
  def P#I : IA64PredReg<I, "p"#I>, DwarfRegNum<[!add(256, I)]>;

def PR_REG : IA64SpecReg<"pr">, DwarfRegNum<[330]>;
def PR_ROT : IA64SpecReg<"pr.rot">;

//===----------------------------------------------------------------------===//
// Branch Registers (BR0..BR7, 64-bit)
//===----------------------------------------------------------------------===//

def B0 : IA64BranchReg<0, "b0", ["rp"]>, DwarfRegNum<[320]>;

foreach I = 1-7 in
  def B#I : IA64BranchReg<I, "b"#I>, DwarfRegNum<[!add(320, I)]>;

//===----------------------------------------------------------------------===//
// Application Registers (AR0..AR127, strictly partitioned M-unit vs I-unit)
//===----------------------------------------------------------------------===//

// M-unit ARs (AR0..AR63): architectural names + numeric alt names.
foreach I = 0-7 in
  def AR#I : IA64Reg<I, "ar.k"#I, ["ar"#I]>, DwarfRegNum<[!add(334, I)]>;

foreach I = 8-15 in
  def AR#I : IA64Reg<I, "ar"#I>, DwarfRegNum<[!add(334, I)]>;

def AR16 : IA64Reg<16, "ar.rsc", ["ar16"]>, DwarfRegNum<[350]>;
def AR17 : IA64Reg<17, "ar.bsp", ["ar17"]>, DwarfRegNum<[351]>;
def AR18 : IA64Reg<18, "ar.bspstore", ["ar18"]>, DwarfRegNum<[352]>;
def AR19 : IA64Reg<19, "ar.rnat", ["ar19"]>, DwarfRegNum<[353]>;
def AR20 : IA64Reg<20, "ar20">, DwarfRegNum<[354]>;
def AR21 : IA64Reg<21, "ar.fcr", ["ar21"]>, DwarfRegNum<[355]>;
def AR22 : IA64Reg<22, "ar22">, DwarfRegNum<[356]>;
def AR23 : IA64Reg<23, "ar23">, DwarfRegNum<[357]>;
def AR24 : IA64Reg<24, "ar.eflag", ["ar24"]>, DwarfRegNum<[358]>;
def AR25 : IA64Reg<25, "ar.csd", ["ar25"]>, DwarfRegNum<[359]>;
def AR26 : IA64Reg<26, "ar.ssd", ["ar26"]>, DwarfRegNum<[360]>;
def AR27 : IA64Reg<27, "ar.cflg", ["ar27"]>, DwarfRegNum<[361]>;
def AR28 : IA64Reg<28, "ar.fsr", ["ar28"]>, DwarfRegNum<[362]>;
def AR29 : IA64Reg<29, "ar.fir", ["ar29"]>, DwarfRegNum<[363]>;
def AR30 : IA64Reg<30, "ar.fdr", ["ar30"]>, DwarfRegNum<[364]>;
def AR31 : IA64Reg<31, "ar31">, DwarfRegNum<[365]>;
def AR32 : IA64Reg<32, "ar.ccv", ["ar32"]>, DwarfRegNum<[366]>;

foreach I = 33-35 in
  def AR#I : IA64Reg<I, "ar"#I>, DwarfRegNum<[!add(334, I)]>;

def AR36 : IA64Reg<36, "ar.unat", ["ar36"]>, DwarfRegNum<[370]>;

foreach I = 37-39 in
  def AR#I : IA64Reg<I, "ar"#I>, DwarfRegNum<[!add(334, I)]>;

def AR40 : IA64Reg<40, "ar.fpsr", ["ar40"]>, DwarfRegNum<[374]>;

foreach I = 41-43 in
  def AR#I : IA64Reg<I, "ar"#I>, DwarfRegNum<[!add(334, I)]>;

def AR44 : IA64Reg<44, "ar.itc", ["ar44"]>, DwarfRegNum<[378]>;
def AR45 : IA64Reg<45, "ar.ruc", ["ar45"]>, DwarfRegNum<[379]>;

foreach I = 46-63 in
  def AR#I : IA64Reg<I, "ar"#I>, DwarfRegNum<[!add(334, I)]>;

// I-unit ARs (AR64..AR127).
def AR64 : IA64Reg<64, "ar.pfs", ["ar64"]>, DwarfRegNum<[398]>;
def AR65 : IA64Reg<65, "ar.lc", ["ar65"]>, DwarfRegNum<[399]>;
def AR66 : IA64Reg<66, "ar.ec", ["ar66"]>, DwarfRegNum<[400]>;

foreach I = 67-127 in
  def AR#I : IA64Reg<I, "ar"#I>, DwarfRegNum<[!add(334, I)]>;

//===----------------------------------------------------------------------===//
// Control Registers (CR0..CR127, M-unit, privileged)
//===----------------------------------------------------------------------===//

def CR0 : IA64Reg<0, "cr.dcr", ["cr0"]>;
def CR1 : IA64Reg<1, "cr.itm", ["cr1"]>;
def CR2 : IA64Reg<2, "cr.iva", ["cr2"]>;

foreach I = 3-7 in
  def CR#I : IA64Reg<I, "cr"#I>;

def CR8 : IA64Reg<8, "cr.pta", ["cr8"]>;
def CR9 : IA64Reg<9, "cr.gpta", ["cr9"]>;

foreach I = 10-15 in
  def CR#I : IA64Reg<I, "cr"#I>;

def CR16 : IA64Reg<16, "cr.ipsr", ["cr16"]>;
def CR17 : IA64Reg<17, "cr.isr", ["cr17"]>;
def CR18 : IA64Reg<18, "cr18">;
def CR19 : IA64Reg<19, "cr.iip", ["cr19"]>;
def CR20 : IA64Reg<20, "cr.ifa", ["cr20"]>;
def CR21 : IA64Reg<21, "cr.itir", ["cr21"]>;
def CR22 : IA64Reg<22, "cr.iipa", ["cr22"]>;
def CR23 : IA64Reg<23, "cr.ifs", ["cr23"]>;
def CR24 : IA64Reg<24, "cr.iim", ["cr24"]>;
def CR25 : IA64Reg<25, "cr.iha", ["cr25"]>;

def CR26 : IA64Reg<26, "cr.iib0", ["cr26"]>;
def CR27 : IA64Reg<27, "cr.iib1", ["cr27"]>;

foreach I = 28-63 in
  def CR#I : IA64Reg<I, "cr"#I>;

def CR64 : IA64Reg<64, "cr.lid", ["cr64"]>;
def CR65 : IA64Reg<65, "cr.ivr", ["cr65"]>;
def CR66 : IA64Reg<66, "cr.tpr", ["cr66"]>;
def CR67 : IA64Reg<67, "cr.eoi", ["cr67"]>;
def CR68 : IA64Reg<68, "cr.irr0", ["cr68"]>;
def CR69 : IA64Reg<69, "cr.irr1", ["cr69"]>;
def CR70 : IA64Reg<70, "cr.irr2", ["cr70"]>;
def CR71 : IA64Reg<71, "cr.irr3", ["cr71"]>;
def CR72 : IA64Reg<72, "cr.itv", ["cr72"]>;
def CR73 : IA64Reg<73, "cr.pmv", ["cr73"]>;
def CR74 : IA64Reg<74, "cr.cmcv", ["cr74"]>;

foreach I = 75-79 in
  def CR#I : IA64Reg<I, "cr"#I>;

def CR80 : IA64Reg<80, "cr.lrr0", ["cr80"]>;
def CR81 : IA64Reg<81, "cr.lrr1", ["cr81"]>;

foreach I = 82-127 in
  def CR#I : IA64Reg<I, "cr"#I>;

//===----------------------------------------------------------------------===//
// Special System Registers (IP, UM, PSR)
//===----------------------------------------------------------------------===//

def IP : IA64SpecReg<"ip">, DwarfRegNum<[331]>;
def UM : IA64SpecReg<"um">;
def PSR : IA64SpecReg<"psr">, DwarfRegNum<[332]>;
def PSR_L : IA64SpecReg<"psr.l">;
def PSR_UM : IA64SpecReg<"psr.um">;

//===----------------------------------------------------------------------===//
// Register Classes
//===----------------------------------------------------------------------===//

// General Registers:
// 5-tier RSE-first allocation order:
//   Tier 1: Pure volatile static scratch GRs: R14..R31 (18 regs, zero RSE cost)
//   Tier 2: ABI-shared volatile scratch GRs: R2..R3 (GR0_3), R8..R11 (returns)
//   Tier 3: Incoming stacked parameters: R32..R(32+NumIns-1) (already in `ins`)
//   Tier 4: Stacked locals (RSE-preserved across calls): R(32+NumIns)..R111
//   Tier 5: Static callee-saved GRs (CostPerUse = 1, last resort): R4..R7
// Reserved / non-allocatable registers stay at the end: R0 (zero), R1 (gp),
// R12 (sp), R13 (tp/TEB), R112 (dedicated SCRA-safe emergency scavenging /
// BR-copy scratch local, compacted into RSE only if referenced), R113..R127
// (15 stacked regs reserved for up to 7 special RSE save slots [ar.pfs, b0,
// gp, sp, ar.unat, priunat, pr] + 8 call outputs so sof <= 80 + 1 + 7 + 8 = 96
// is architecturally guaranteed), and virtual OUT0..OUT7 (rewritten to
// physical r(32 + sol + k) by IA64RSEFrameFinalizer).
def GR : RegisterClass<"IA64", [i64, v8i8, v4i16, v2i32], 64,
                       (add (sequence "R%u", 14, 31),
                            R2, R3,
                            R8, R9, R10, R11,
                            (sequence "R%u", 32, 111),
                            R4, R5, R6, R7,
                            R0, R1, R12, R13,
                            (sequence "R%u", 112, 127),
                            (sequence "OUT%u", 0, 7))>;

// 2-bit register class for addl's r3 field (r0..r3 only).
def GR0_3 : RegisterClass<"IA64", [i64], 64, (add R2, R3, R0, R1)>;

// Volatile static scratch GRs safe across epilogue CSR/SP restoration for
// indirect tail-call function descriptor pointers (excludes R4..R7 CSRs,
// R8..R11 returns/sret, R1/R12/R13, R26 epilogue emitSPAdjust scratch, and
// stacked R32..R127).
def GRTailCall : RegisterClass<"IA64", [i64], 64,
                               (add (sequence "R%u", 14, 25),
                                    (sequence "R%u", 27, 31),
                                    R2, R3)>;

// Virtual output register class for Phase 3 RSE call lowering.
def OUTGR : RegisterClass<"IA64", [i64], 64, (sequence "OUT%u", 0, 7)> {
  let isAllocatable = 0;
}

// Floating-Point Registers:
// Prioritize scratch FRs (F6..F15, F32..F127) ahead of callee-saved FRs
// (F2..F5, F16..F31); F0 (+0.0) and F1 (+1.0) are constant/reserved.
def FR : RegisterClass<"IA64", [f80, f64, f32], 128,
                       (add (sequence "F%u", 6, 15),
                            (sequence "F%u", 32, 127),
                            F2, F3, F4, F5,
                            (sequence "F%u", 16, 31),
                            F0, F1)> {
  let Size = 128;
}

// Even- and odd-numbered allocatable FR subsets for floating-point load pairs
// (ldfps/ldfpd/ldfp8, Intel SDM Vol. 3 Formats M11/M12), which architecturally
// require opposite-parity target registers and forbid hardwired f0/f1.
def FR_EVEN : RegisterClass<"IA64", [f80, f64, f32], 128,
                            (add F6, F8, F10, F12, F14,
                                 (sequence "F%u", 32, 126, 2),
                                 F2, F4,
                                 (sequence "F%u", 16, 30, 2))> {
  let Size = 128;
}

def FR_ODD : RegisterClass<"IA64", [f80, f64, f32], 128,
                           (add F7, F9, F11, F13, F15,
                                (sequence "F%u", 33, 127, 2),
                                F3, F5,
                                (sequence "F%u", 17, 31, 2))> {
  let Size = 128;
}

// Predicate Registers:
// Prioritize volatile scratch predicates (P6..P15) ahead of callee-saved
// predicates (P1..P5, P16..P63); P0 is hardwired 1 and always reserved.
def PR : RegisterClass<"IA64", [i1], 8,
                       (add (sequence "P%u", 6, 15),
                            (sequence "P%u", 1, 5),
                            (sequence "P%u", 16, 63),
                            P0)> {
  // An i1 class would get a 1-bit spill size, i.e. a zero-byte stack slot;
  // PSEUDO_STPR_FI / PSEUDO_LDPR_FI spill a predicate as one byte.
  let RegInfos = RegInfoByHwMode<[DefaultMode], [RegInfo<1, 8, 8>]>;
}

def PR_NO0 : RegisterClass<"IA64", [i1], 8,
                           (add (sequence "P%u", 6, 15),
                                (sequence "P%u", 1, 5),
                                (sequence "P%u", 16, 63))> {
  // An i1 class would get a 1-bit spill size, i.e. a zero-byte stack slot;
  // PSEUDO_STPR_FI / PSEUDO_LDPR_FI spill a predicate as one byte.
  let RegInfos = RegInfoByHwMode<[DefaultMode], [RegInfo<1, 8, 8>]>;
}

def PR_WHOLE : RegisterClass<"IA64", [i64], 64, (add PR_REG, PR_ROT)> {
  let isAllocatable = 0;
}

// Branch Registers:
// Prioritize volatile scratch BRs (B6..B7, B0) before callee-saved B1..B5.
def BR : RegisterClass<"IA64", [i64], 64,
                       (add B6, B7, B0, B1, B2, B3, B4, B5)>;

// M-unit Application Registers (AR0..AR47 plus ignored AR48..AR63, AR112..AR127).
def AR_M : RegisterClass<"IA64", [i64], 64,
                         (add (sequence "AR%u", 0, 63),
                              (sequence "AR%u", 112, 127))> {
  let isAllocatable = 0;
}

// I-unit Application Registers (AR64..AR111 plus ignored AR48..AR63, AR112..AR127).
def AR_I : RegisterClass<"IA64", [i64], 64, (sequence "AR%u", 48, 127)> {
  let isAllocatable = 0;
}

// Disjoint Application Register partitions for unqualified `mov` assembly
// routing: AR0..AR47 (M-only), AR64..AR111 (I-only), and ignored AR48..AR63 /
// AR112..AR127 (executable on either M or I unit per Intel SDM Vol. 3).
def AR_M_ONLY : RegisterClass<"IA64", [i64], 64, (sequence "AR%u", 0, 47)> {
  let isAllocatable = 0;
}

def AR_I_ONLY : RegisterClass<"IA64", [i64], 64, (sequence "AR%u", 64, 111)> {
  let isAllocatable = 0;
}

def AR_BOTH : RegisterClass<"IA64", [i64], 64,
                            (add (sequence "AR%u", 48, 63),
                                 (sequence "AR%u", 112, 127))> {
  let isAllocatable = 0;
}

// Generic Application Register class (all AR0..AR127 for disassembly fallback).
def AR_ANY : RegisterClass<"IA64", [i64], 64, (sequence "AR%u", 0, 127)> {
  let isAllocatable = 0;
}

def CR : RegisterClass<"IA64", [i64], 64, (sequence "CR%u", 0, 127)> {
  let isAllocatable = 0;
}

def IP_REG : RegisterClass<"IA64", [i64], 64, (add IP)> {
  let isAllocatable = 0;
}

def UM_REG : RegisterClass<"IA64", [i64], 64, (add UM)> {
  let isAllocatable = 0;
}

def PSR_REG : RegisterClass<"IA64", [i64], 64, (add PSR, PSR_L, PSR_UM)> {
  let isAllocatable = 0;
}

} // Namespace = "IA64"
