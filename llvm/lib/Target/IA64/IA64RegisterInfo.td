//===-- IA64RegisterInfo.td - IA-64 Register File ----------*- tablegen -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Declarations describing the Intel Itanium (IA-64) architectural register
// files (General, Floating-Point, Predicate, and Branch registers) per the
// Intel Itanium Architecture Software Developer's Manual, Vol. 1.
//
//===----------------------------------------------------------------------===//

let Namespace = "IA64" in {

class IA64Reg<bits<7> Enc, string Name> : Register<Name> {
  let HWEncoding{6-0} = Enc;
}

class IA64PredReg<bits<6> Enc, string Name> : Register<Name> {
  let HWEncoding{5-0} = Enc;
}

class IA64BranchReg<bits<3> Enc, string Name> : Register<Name> {
  let HWEncoding{2-0} = Enc;
}

} // Namespace = "IA64"

//===----------------------------------------------------------------------===//
// General Registers (GR0..GR127, 64-bit + NaT bit)
//===----------------------------------------------------------------------===//

let isConstant = true in
def R0 : IA64Reg<0, "r0">, DwarfRegNum<[0]>;

foreach I = 1-127 in
  def R#I : IA64Reg<I, "r"#I>, DwarfRegNum<[I]>;

//===----------------------------------------------------------------------===//
// Floating-Point Registers (FR0..FR127, 82-bit; 16-byte spill format)
//===----------------------------------------------------------------------===//

let isConstant = true in {
  def F0 : IA64Reg<0, "f0">, DwarfRegNum<[128]>;
  def F1 : IA64Reg<1, "f1">, DwarfRegNum<[129]>;
}

foreach I = 2-127 in
  def F#I : IA64Reg<I, "f"#I>, DwarfRegNum<[!add(128, I)]>;

//===----------------------------------------------------------------------===//
// Predicate Registers (PR0..PR63, 1-bit)
//===----------------------------------------------------------------------===//

let isConstant = true in
def P0 : IA64PredReg<0, "p0">, DwarfRegNum<[256]>;

foreach I = 1-63 in
  def P#I : IA64PredReg<I, "p"#I>, DwarfRegNum<[!add(256, I)]>;

//===----------------------------------------------------------------------===//
// Branch Registers (BR0..BR7, 64-bit)
//===----------------------------------------------------------------------===//

foreach I = 0-7 in
  def B#I : IA64BranchReg<I, "b"#I>, DwarfRegNum<[!add(320, I)]>;

//===----------------------------------------------------------------------===//
// Register Classes
//===----------------------------------------------------------------------===//

def GR : RegisterClass<"IA64", [i64], 64, (sequence "R%u", 0, 127)>;

def FR : RegisterClass<"IA64", [f80, f64, f32], 128, (sequence "F%u", 0, 127)> {
  let Size = 128;
}

def PR : RegisterClass<"IA64", [i1], 8, (sequence "P%u", 0, 63)>;

def BR : RegisterClass<"IA64", [i64], 64, (sequence "B%u", 0, 7)>;
