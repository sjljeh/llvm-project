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

def FeatureConstantGP
    : SubtargetFeature<"constant-gp", "HasConstantGP", "true",
                       "Assume GP (r1) is constant throughout the module "
                       "(-mconstant-gp)">;

def FeatureAutoPIC
    : SubtargetFeature<"auto-pic", "HasAutoPIC", "true",
                       "Generate self-relocatable code (-mauto-pic)">;

def FeatureVolatileAsmStop
    : SubtargetFeature<"volatile-asm-stop", "HasVolatileAsmStop", "true",
                       "Emit stop bits before and after volatile inline asm "
                       "(-mvolatile-asm-stop)">;

def FeatureReserveF32F127
    : SubtargetFeature<"reserve-f32-f127", "ReserveF32F127", "true",
                       "Reserve high floating-point registers f32-f127 "
                       "(-mfixed-range=f32-f127)">;

def FeatureInvariantFunctionDescriptors
    : SubtargetFeature<"invariant-function-descriptors",
                       "HasInvariantFunctionDescriptors", "true",
                       "Assume official function descriptors are invariant">;

//===----------------------------------------------------------------------===//
// Register File & Instruction Descriptions
//===----------------------------------------------------------------------===//

include "IA64RegisterInfo.td"

defm : RemapAllTargetPseudoPointerOperands<GR>;

include "IA64CallingConv.td"
include "IA64Schedule.td"
include "IA64InstrInfo.td"
include "IA64InstrTables.td"

def IA64InstrInfo : InstrInfo;

//===----------------------------------------------------------------------===//
// IA-64 Processor Definitions
//===----------------------------------------------------------------------===//

class IA64Proc<string Name, SchedMachineModel Model,
               list<SubtargetFeature> Features>
    : ProcessorModel<Name, Model, Features>;

def : IA64Proc<"generic",   Itanium2Model,  [FeatureBrLong, FeatureVolatileAsmStop]>;
def : IA64Proc<"itanium",   Itanium1Model,  [FeatureVolatileAsmStop]>;
def : IA64Proc<"itanium1",  Itanium1Model,  [FeatureVolatileAsmStop]>;
def : IA64Proc<"merced",    Itanium1Model,  [FeatureVolatileAsmStop]>;
def : IA64Proc<"itanium2",  Itanium2Model,  [FeatureBrLong, FeatureVolatileAsmStop]>;
def : IA64Proc<"mckinley",  Itanium2Model,  [FeatureBrLong, FeatureVolatileAsmStop]>;
def : IA64Proc<"madison",   Itanium2Model,  [FeatureBrLong, FeatureVolatileAsmStop]>;
def : IA64Proc<"montecito", MontecitoModel, [FeatureBrLong, FeatureCmp8Xchg16,
                                             FeatureHintPause, FeatureVolatileAsmStop]>;
def : IA64Proc<"montvale",  MontecitoModel, [FeatureBrLong, FeatureCmp8Xchg16,
                                             FeatureHintPause, FeatureVolatileAsmStop]>;
def : IA64Proc<"itanium2-p9000", MontecitoModel, [FeatureBrLong, FeatureCmp8Xchg16,
                                                  FeatureHintPause, FeatureVolatileAsmStop]>;
def : IA64Proc<"tukwila",   TukwilaModel,   [FeatureBrLong, FeatureCmp8Xchg16,
                                             FeatureHintPause, FeatureVolatileAsmStop]>;
def : IA64Proc<"poulson",   PoulsonModel,   [FeatureBrLong, FeatureCmp8Xchg16,
                                             FeatureHintPause, FeaturePoulson,
                                             FeatureVolatileAsmStop]>;
def : IA64Proc<"kittson",   PoulsonModel,   [FeatureBrLong, FeatureCmp8Xchg16,
                                             FeatureHintPause, FeaturePoulson,
                                             FeatureVolatileAsmStop]>;

//===----------------------------------------------------------------------===//
// Target Declaration
//===----------------------------------------------------------------------===//

def IA64 : Target {
  let InstructionSet = IA64InstrInfo;
}
