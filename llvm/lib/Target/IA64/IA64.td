//===-- IA64.td - Describe the IA-64 (Itanium) Target ------*- tablegen -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This is the top-level TableGen description of the Intel Itanium (IA-64)
// target architecture.
//
//===----------------------------------------------------------------------===//

include "llvm/Target/Target.td"

//===----------------------------------------------------------------------===//
// Subtarget Features
//===----------------------------------------------------------------------===//

def FeatureBrLong
    : SubtargetFeature<"brlong", "HasBrLong", "true",
                       "Hardware support for 60-bit long branch (brl) "
                       "instructions (Itanium 2+)">;

def FeatureCmp8Xchg16
    : SubtargetFeature<"cmp8xchg16", "HasCmp8Xchg16", "true",
                       "Enable 16-byte atomic ld16/st16/cmp8xchg16 "
                       "instructions (Montecito+)">;

def FeatureHintPause
    : SubtargetFeature<"hint-pause", "HasHintPause", "true",
                       "Enable hint @pause instruction (Montecito+)">;

def FeaturePoulson
    : SubtargetFeature<"poulson", "HasPoulson", "true",
                       "Enable Itanium 9500 (Poulson) extensions">;

//===----------------------------------------------------------------------===//
// Register File & Instruction Descriptions
//===----------------------------------------------------------------------===//

include "IA64RegisterInfo.td"

defm : RemapAllTargetPseudoPointerOperands<GR>;

include "IA64CallingConv.td"
include "IA64InstrInfo.td"

def IA64InstrInfo : InstrInfo;

//===----------------------------------------------------------------------===//
// IA-64 Processor Definitions
//===----------------------------------------------------------------------===//

class Proc<string Name, list<SubtargetFeature> Features>
    : Processor<Name, NoItineraries, Features>;

def : Proc<"generic",   [FeatureBrLong]>;
def : Proc<"itanium1",  []>;
def : Proc<"itanium2",  [FeatureBrLong]>;
def : Proc<"montecito", [FeatureBrLong, FeatureCmp8Xchg16, FeatureHintPause]>;
def : Proc<"poulson",   [FeatureBrLong, FeatureCmp8Xchg16, FeatureHintPause,
                         FeaturePoulson]>;

//===----------------------------------------------------------------------===//
// Target Declaration
//===----------------------------------------------------------------------===//

def IA64 : Target {
  let InstructionSet = IA64InstrInfo;
}
