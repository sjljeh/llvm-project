//===- Alpha.td - Describe the Alpha Target Machine --------*- tablegen -*-===//
// 
//                     The LLVM Compiler Infrastructure
//
// This file is distributed under the University of Illinois Open Source
// License. See LICENSE.TXT for details.
// 
//===----------------------------------------------------------------------===//
//
//
//===----------------------------------------------------------------------===//

// Get the target-independent interfaces which we are implementing...
//
include "llvm/Target/Target.td"

//Alpha is little endian

//===----------------------------------------------------------------------===//
// Subtarget Features
//===----------------------------------------------------------------------===//

def FeatureBWX : SubtargetFeature<"bwx", "HasBWX", "true",
                                  "Enable byte/word extension (BWX)">;
def FeatureMAX : SubtargetFeature<"max", "HasMAX", "true",
                                  "Enable motion video instructions (MAX)">;
def FeatureMVI : SubtargetFeature<"mvi", "HasMVI", "true",
                                  "Enable motion video instructions (MVI alias for MAX)",
                                  [FeatureMAX]>;
def FeatureFIX : SubtargetFeature<"fix", "HasFIX", "true",
                                  "Enable floating-point/square-root extension (FIX)">;
def FeatureCIX : SubtargetFeature<"cix", "HasCT", "true",
                                  "Enable count extension (CIX)">;
def FeatureTASO : SubtargetFeature<"taso", "IsTASO", "true",
                                   "Constrain Alpha pointers to 32-bit address space">;
def FeaturePreciseTrap : SubtargetFeature<"precise", "HasPreciseTrap", "true",
                                          "Hardware supports precise FP traps (AMASK bit 9)">;
def FeatureEV6ReplayTrap : SubtargetFeature<"ev6-replay-trap", "HasEV6ReplayTrap", "true",
                                            "Avoid EV6/EV7 store-load Mbox replay traps">;
def FeatureEV5LASTrap : SubtargetFeature<"ev5-las-trap", "HasEV5LASTrap", "true",
                                         "Avoid EV5 load-after-store hazards">;
def FeatureEV7PrefetchEN : SubtargetFeature<"ev7-prefetch-en", "HasEV7PrefetchEN", "true",
                                            "Enable EV7/EV8 evict-next prefetch hints (ldt $f31 / wh64en)">;
def FeatureLargeCacheLine : SubtargetFeature<"cache64", "HasCacheLine64", "true",
                                             "64-byte L1 cache line size (EV6+)">;

//===----------------------------------------------------------------------===//
// Register File Description
//===----------------------------------------------------------------------===//

include "AlphaRegisterInfo.td"

defm : RemapAllTargetPseudoPointerOperands<GPRC>;

//===----------------------------------------------------------------------===//
// Calling Convention Description
//===----------------------------------------------------------------------===//

include "AlphaCallingConv.td"

//===----------------------------------------------------------------------===//
// Schedule Description
//===----------------------------------------------------------------------===//

include "AlphaSchedule.td"

//===----------------------------------------------------------------------===//
// Instruction Descriptions
//===----------------------------------------------------------------------===//

include "AlphaInstrInfo.td"

def AlphaInstrInfo : InstrInfo;

//===----------------------------------------------------------------------===//
// Alpha Processor Definitions
//===----------------------------------------------------------------------===//

// Baseline portable Alpha ISA scheduled for EV6 pipelines; explicit CPUs
// enable architecture extensions (BWX/MAX/FIX/CIX) matching hardware AMASK.
def : ProcessorModel<"generic", Alpha21264Model, [FeatureEV6ReplayTrap]>;

// EV4 (21064 / 21066 / 21068) — base Alpha ISA
def : ProcessorModel<"ev4",    Alpha21064Model, []>;
def : ProcessorModel<"21064",  Alpha21064Model, []>;
def : ProcessorModel<"21066",  Alpha21064Model, []>;
def : ProcessorModel<"21068",  Alpha21064Model, []>;

// EV45 (21064A / 21066A / 21068A) — base Alpha ISA, faster FP divider
def : ProcessorModel<"ev45",   Alpha21064AModel, []>;
def : ProcessorModel<"21064a", Alpha21064AModel, []>;
def : ProcessorModel<"21066a", Alpha21064AModel, []>;
def : ProcessorModel<"21068a", Alpha21064AModel, []>;

// EV5 (21164) — 4-wide in-order, base Alpha ISA
def : ProcessorModel<"ev5",    Alpha21164Model, [FeatureEV5LASTrap]>;
def : ProcessorModel<"21164",  Alpha21164Model, [FeatureEV5LASTrap]>;

// EV56 (21164A) — EV5 + BWX
def : ProcessorModel<"ev56",   Alpha21164Model, [FeatureBWX, FeatureEV5LASTrap]>;
def : ProcessorModel<"21164a", Alpha21164Model, [FeatureBWX, FeatureEV5LASTrap]>;

// PCA56 / PCA57 (21164PC) — EV5 + BWX + MVI/MAX
def : ProcessorModel<"pca56",   Alpha21164Model, [FeatureBWX, FeatureMAX, FeatureEV5LASTrap]>;
def : ProcessorModel<"21164pc", Alpha21164Model, [FeatureBWX, FeatureMAX, FeatureEV5LASTrap]>;
def : ProcessorModel<"pca57",   Alpha21164Model, [FeatureBWX, FeatureMAX, FeatureEV5LASTrap]>;

// EV6 (21264) — 4-wide OoO, BWX + MAX + FIX + precise traps
def : ProcessorModel<"ev6", Alpha21264Model,
                     [FeatureBWX, FeatureMAX, FeatureFIX, FeaturePreciseTrap,
                      FeatureEV6ReplayTrap, FeatureLargeCacheLine]>;
def : ProcessorModel<"21264", Alpha21264Model,
                     [FeatureBWX, FeatureMAX, FeatureFIX, FeaturePreciseTrap,
                      FeatureEV6ReplayTrap, FeatureLargeCacheLine]>;

// EV67 (21264A) — EV6 + CIX
def : ProcessorModel<"ev67", Alpha21264Model,
                     [FeatureBWX, FeatureMAX, FeatureFIX, FeatureCIX,
                      FeaturePreciseTrap, FeatureEV6ReplayTrap, FeatureLargeCacheLine]>;
def : ProcessorModel<"21264a", Alpha21264Model,
                     [FeatureBWX, FeatureMAX, FeatureFIX, FeatureCIX,
                      FeaturePreciseTrap, FeatureEV6ReplayTrap, FeatureLargeCacheLine]>;

// EV68 / EV68A / EV68CB / EV68DC (21264B/C/D) — EV67 + prefetch_m lock opt
foreach CPUName = ["ev68", "21264b", "ev68a", "ev68cb", "ev68dc", "21264c", "21264d"] in
def : ProcessorModel<CPUName, Alpha21264Model,
                     [FeatureBWX, FeatureMAX, FeatureFIX, FeatureCIX,
                      FeaturePreciseTrap, FeatureEV6ReplayTrap, FeatureLargeCacheLine]>;

// EV7 / EV79 (21364) — EV68 core + on-chip L2 + EV7 evict-next prefetches
foreach CPUName = ["ev7", "21364", "ev79"] in
def : ProcessorModel<CPUName, Alpha21364Model,
                     [FeatureBWX, FeatureMAX, FeatureFIX, FeatureCIX,
                      FeaturePreciseTrap, FeatureEV6ReplayTrap,
                      FeatureEV7PrefetchEN, FeatureLargeCacheLine]>;

// EV8 (21464) — 8-wide OoO superscalar
foreach CPUName = ["ev8", "21464"] in
def : ProcessorModel<CPUName, Alpha21464Model,
                     [FeatureBWX, FeatureMAX, FeatureFIX, FeatureCIX,
                      FeaturePreciseTrap, FeatureEV7PrefetchEN, FeatureLargeCacheLine]>;

//===----------------------------------------------------------------------===//
// The Alpha Target
//===----------------------------------------------------------------------===//


def AlphaAsmParser : AsmParser {
  let ShouldEmitMatchRegisterAltName = 1;
}

def AlphaAsmParserVariant : AsmParserVariant {
  int Variant = 0;
  string TokenizingCharacters = "[]*!()";
}

def Alpha : Target {
  // Pull in Instruction Info:
  let InstructionSet = AlphaInstrInfo;
  let AssemblyParsers = [AlphaAsmParser];
  let AssemblyParserVariants = [AlphaAsmParserVariant];
}
