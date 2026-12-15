//===-- CodeGen/AsmPrinter/WinException.cpp - Dwarf Exception Impl ------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file contains support for writing Win64 exception info into asm files.
//
//===----------------------------------------------------------------------===//

#include "WinException.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/Twine.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/BinaryFormat/Dwarf.h"
#include "llvm/CodeGen/AsmPrinter.h"
#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineModuleInfo.h"
#include "llvm/CodeGen/TargetFrameLowering.h"
#include "llvm/CodeGen/TargetLowering.h"
#include "llvm/CodeGen/TargetSubtargetInfo.h"
#include "llvm/CodeGen/WinEHFuncInfo.h"
#include "llvm/IR/DataLayout.h"
#include "llvm/IR/EHPersonalities.h"
#include "llvm/IR/Module.h"
#include "llvm/MC/MCAsmInfo.h"
#include "llvm/MC/MCContext.h"
#include "llvm/MC/MCExpr.h"
#include "llvm/MC/MCStreamer.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Target/TargetLoweringObjectFile.h"
#include "llvm/Target/TargetMachine.h"
using namespace llvm;

static bool isLegacyMSVCCXXPersonality(const Function &F) {
  if (!F.hasPersonalityFn())
    return false;
  const auto *PerFn =
      dyn_cast<Function>(F.getPersonalityFn()->stripPointerCasts());
  return PerFn && isLegacyMSVCCXXPersonalityName(PerFn->getName());
}

static bool usesMIPSWindowsEH(const AsmPrinter &Asm) {
  return Asm.MAI.getWinEHEncodingType() == WinEH::EncodingType::MIPS;
}

static bool usesPPCWindowsEH(const AsmPrinter &Asm) {
  return Asm.MAI.getWinEHEncodingType() == WinEH::EncodingType::PPC;
}

static bool usesAlphaWindowsEH(const AsmPrinter &Asm) {
  WinEH::EncodingType Encoding = Asm.MAI.getWinEHEncodingType();
  return Encoding == WinEH::EncodingType::Alpha ||
         Encoding == WinEH::EncodingType::Alpha64;
}

static bool usesLegacyRISCWindowsEH(const AsmPrinter &Asm) {
  return usesMIPSWindowsEH(Asm) || usesPPCWindowsEH(Asm) ||
         usesAlphaWindowsEH(Asm);
}

/// Alpha, MIPS and PowerPC code that uses NTUW (MSVC 13.0 and later). Its
/// frames have the NT 4.0 layout, with the establisher frame stated in the
/// unwind record, so EH tables address them the same way.
static bool usesNTUW(const AsmPrinter &Asm) {
  return Asm.MAI.getWinEHEncodingType() == WinEH::EncodingType::NTUW;
}

static bool usesIA64WindowsEH(const AsmPrinter &Asm) {
  return Asm.MAI.getWinEHEncodingType() == WinEH::EncodingType::IA64;
}

WinException::WinException(AsmPrinter *A) : EHStreamer(A) {
  // MSVC's EH tables are always composed of 32-bit words. All known
  // modern architectures use an imagerel32 relocation to refer to symbols.
  // 32-bit x86 and historical Windows Alpha, MIPS, and PowerPC use absolute
  // pointers.
  useImageRel32 = A->TM.getTargetTriple().getArch() != Triple::x86 &&
                  !usesLegacyRISCWindowsEH(*A);
  isAArch64 = Asm->TM.getTargetTriple().isAArch64();
}

WinException::~WinException() = default;

/// endModule - Emit all exception information that should come after the
/// content.
void WinException::endModule() {
  auto &OS = *Asm->OutStreamer;
  const Module *M = MMI->getModule();
  for (const Function &F : *M)
    if (F.hasFnAttribute("safeseh"))
      OS.emitCOFFSafeSEH(Asm->getSymbol(&F));

  if (M->getModuleFlag("ehcontguard") && !EHContTargets.empty()) {
    // Emit the symbol index of each ehcont target.
    OS.switchSection(Asm->OutContext.getObjectFileInfo()->getGEHContSection());
    for (const MCSymbol *S : EHContTargets) {
      OS.emitCOFFSymbolIndex(S);
    }
  }

  if (LegacyCatchAllFilterSym) {
    // Legacy NT 4.0 Alpha and PowerPC __C_specific_handler unconditionally
    // invokes ScopeRecord.HandlerAddress without checking for literal 1
    // (EXCEPTION_EXECUTE_HANDLER). Emit a tiny leaf filter returning 1.
    OS.switchSection(Asm->OutContext.getObjectFileInfo()->getTextSection());
    OS.emitValueToAlignment(Align(4));
    OS.emitLabel(LegacyCatchAllFilterSym);
    if (usesAlphaWindowsEH(*Asm)) {
      if (OS.isVerboseAsm())
        OS.AddComment("lda $0, 1($31)");
      OS.emitInt32(0x201f0001);
      if (OS.isVerboseAsm())
        OS.AddComment("ret $31, ($26), 1");
      OS.emitInt32(0x6bfa8001);
    } else if (usesPPCWindowsEH(*Asm)) {
      if (OS.isVerboseAsm())
        OS.AddComment("li 3, 1");
      OS.emitInt32(0x38600001);
      if (OS.isVerboseAsm())
        OS.AddComment("blr");
      OS.emitInt32(0x4e800020);
    }
    LegacyCatchAllFilterSym = nullptr;
  }

  if (LocalUnwindFilterSym) {
    // Emit a tiny leaf filter returning 0 (EXCEPTION_CONTINUE_SEARCH) for
    // nested table-SEH __IsLocalUnwind scope-table barriers.
    const Triple &TT = Asm->TM.getTargetTriple();
    OS.switchSection(Asm->OutContext.getObjectFileInfo()->getTextSection());
    OS.emitValueToAlignment(TT.isIA64() ? Align(16) : Align(4));
    OS.emitLabel(LocalUnwindFilterSym);
    switch (TT.getArch()) {
    case Triple::x86_64:
      OS.emitInt8(0x31); // xorl %eax, %eax
      OS.emitInt8(0xc0);
      OS.emitInt8(0xc3); // retq
      break;
    case Triple::aarch64:
      OS.emitInt32(0x52800000); // mov w0, #0
      OS.emitInt32(0xd65f03c0); // ret
      break;
    case Triple::thumb:
    case Triple::arm:
      OS.emitInt16(0x2000); // movs r0, #0
      OS.emitInt16(0x4770); // bx lr
      break;
    case Triple::riscv64:
    case Triple::riscv32:
      OS.emitInt32(0x00000513); // addi a0, zero, 0
      OS.emitInt32(0x00008067); // jalr zero, 0(ra)
      break;
    case Triple::alpha:
      OS.emitInt32(0x201f0000); // lda $0, 0($31)
      OS.emitInt32(0x6bfa8001); // ret $31, ($26), 1
      break;
    case Triple::ppcle:
      OS.emitInt32(0x38600000); // li 3, 0
      OS.emitInt32(0x4e800020); // blr
      break;
    case Triple::mipsel:
    case Triple::mips:
      OS.emitInt32(0x03e00008); // jr $ra
      OS.emitInt32(0x00001021); // addu $v0, $zero, $zero
      break;
    case Triple::ia64:
      // { .mib ; nop.m 0 ; adds r8 = 0, r0 ; br.ret.sptk.many b0;; }
      OS.emitInt64(0x0080000100000011ULL);
      OS.emitInt64(0x0084000880420000ULL);
      break;
    default:
      llvm_unreachable("unsupported architecture for table-SEH local unwind");
    }
    LocalUnwindFilterSym = nullptr;
  }
}

/// Compute the effective stack realignment used by X86FrameLowering for a
/// Win64 x86-64 function (matching X86FrameLowering::calculateMaxStackAlign).
static Align getWin64X86StackAlignment(const MachineFunction &MF) {
  const MachineFrameInfo &MFI = MF.getFrameInfo();
  const TargetFrameLowering &TFI = *MF.getSubtarget().getFrameLowering();
  Align MaxAlign = MFI.getMaxAlign();
  if (MF.getFunction().hasFnAttribute("stackrealign")) {
    if (MFI.hasCalls())
      MaxAlign = std::max(MaxAlign, TFI.getStackAlign());
    else if (MaxAlign < Align(8))
      MaxAlign = Align(8);
  }
  return MaxAlign;
}

/// The /GS cookie slot of a Win64 / NTUW function, as an offset from its
/// establisher frame (or from the realigned stack base on Win64 x86-64 / NTUW
/// when GS_HAS_ALIGN is set), when its language handler can check the cookie.
/// Realigned and SVE frames on ARM64 keep only the epilogue check.
std::optional<int>
WinException::getNTUWGSCookieOffset(const MachineFunction &MF) {
  const MachineFrameInfo &MFI = MF.getFrameInfo();
  const Triple &TT = Asm->TM.getTargetTriple();
  const bool IsNTUW = usesNTUW(*Asm);
  const bool IsWin64X86 =
      !IsNTUW && TT.isX86_64() && TT.isOSMSVCRT() && MF.usesWindowsUnwindInfo();
  const bool IsWin64AArch64 =
      !IsNTUW && TT.isAArch64() && TT.isOSMSVCRT() && MF.usesWindowsUnwindInfo();
  const bool IsWin64IA64 = !IsNTUW && usesIA64WindowsEH(*Asm) &&
                           TT.isOSMSVCRT() && MF.usesWindowsUnwindInfo();
  if ((!IsNTUW && !IsWin64X86 && !IsWin64AArch64 && !IsWin64IA64) ||
      (!IsWin64IA64 && !MF.needsWinCFI()) || !MFI.hasStackProtectorIndex())
    return std::nullopt;
  if ((IsWin64X86 || IsWin64AArch64) && !MF.hasWinCFI())
    return std::nullopt;
  const Function &F = MF.getFunction();
  if (F.hasPersonalityFn()) {
    EHPersonality Per =
        classifyEHPersonality(F.getPersonalityFn()->stripPointerCasts());
    if (IsNTUW) {
      if (Per != EHPersonality::MSVC_TableSEH && Per != EHPersonality::MSVC_CXX)
        return std::nullopt;
    } else if (IsWin64AArch64) {
      // Native ARM64 MSVC CRT provides __GSHandlerCheck_EH (FH3) and
      // __GSHandlerCheck_SEH, not __GSHandlerCheck_EH4. ARM64EC additionally
      // provides #__GSHandlerCheck_EH4.
      if (Per != EHPersonality::MSVC_TableSEH &&
          !(Per == EHPersonality::MSVC_CXX &&
            (!isMSVCXXFrameHandler4(F.getPersonalityFn()) ||
             TT.isWindowsArm64EC())))
        return std::nullopt;
    } else if (Per != EHPersonality::MSVC_TableSEH &&
               Per != EHPersonality::MSVC_CXX) {
      return std::nullopt;
    }
  }
  const bool HasRealign =
      MF.getSubtarget().getRegisterInfo()->hasStackRealignment(MF);
  if (HasRealign && !IsWin64X86 && !IsNTUW)
    return std::nullopt;
  const TargetFrameLowering &TFI = *MF.getSubtarget().getFrameLowering();
  int FI = MFI.getStackProtectorIndex();
  if (IsWin64X86) {
    if (HasRealign) {
      uint64_t Alignment = getWin64X86StackAlignment(MF).value();
      // __GSHandlerCheckCommon negates Alignment as a 32-bit int and
      // sign-extends it to a 64-bit mask, requiring a power of 2 <= 2^30.
      if (Alignment == 0 || Alignment > 0x40000000ULL)
        return std::nullopt;
    }
    Register UnusedReg;
    StackOffset Off = TFI.getFrameIndexReferencePreferSP(
        MF, FI, UnusedReg, /*IgnoreSPUpdates=*/true);
    if (Off.getScalable() || Off.getFixed() < 0 || !isInt<32>(Off.getFixed()) ||
        (Off.getFixed() & 7) != 0)
      return std::nullopt;
    return static_cast<int>(Off.getFixed());
  }
  if (IsWin64AArch64) {
    // Reject SVE frames whose scalable allocations shift fixed offsets from
    // CFA.
    StackOffset Off = TFI.getFrameIndexReferenceFromSP(MF, FI);
    if (Off.getScalable() || !isInt<32>(Off.getFixed()) ||
        (Off.getFixed() & 7) != 0)
      return std::nullopt;
    return static_cast<int>(Off.getFixed());
  }
  if (IsWin64IA64) {
    // Windows IA-64 establishes frames at psp (incoming SP), so the /GS cookie
    // offset is the signed psp-relative object offset (8-byte aligned).
    int64_t Off = MFI.getObjectOffset(FI);
    if (!isInt<32>(Off) || (Off & 7) != 0)
      return std::nullopt;
    return static_cast<int>(Off);
  }
  if (HasRealign) {
    uint64_t Alignment = MFI.getMaxAlign().value();
    if (Alignment == 0 || !isPowerOf2_64(Alignment) ||
        Alignment > 0x40000000ULL)
      return std::nullopt;
  }
  // See getFrameIndexOffset: MIPS's establisher frame lies below the CFA by
  // the first allocation step; Alpha's and PowerPC's is the CFA. For realigned
  // frames, AlignedBaseOffset restores CFA before masking with -Alignment, so
  // the cookie offset is measured directly from the aligned CFA.
  if (TT.isMIPS()) {
    int64_t Off = TFI.getFrameIndexReferenceFromSP(MF, FI).getFixed();
    if (!HasRealign)
      Off += TFI.getWinEHParentFrameOffset(MF);
    if (!isInt<32>(Off))
      return std::nullopt;
    return static_cast<int>(Off);
  }
  int64_t Off = MFI.getObjectOffset(FI);
  if (!isInt<32>(Off))
    return std::nullopt;
  return static_cast<int>(Off);
}

/// The /GS-checking variant of the function's language handler:
/// __GSHandlerCheck, __GSHandlerCheck_SEH (__C_specific_handler),
/// __GSHandlerCheck_EH (__CxxFrameHandler3), or
/// __GSHandlerCheck_EH4 (__CxxFrameHandler4).
const MCSymbol *WinException::getNTUWGSHandler(const Function &F) {
  StringRef Name = "__GSHandlerCheck";
  if (F.hasPersonalityFn()) {
    EHPersonality Per =
        classifyEHPersonality(F.getPersonalityFn()->stripPointerCasts());
    if (Per == EHPersonality::MSVC_TableSEH)
      Name = "__GSHandlerCheck_SEH";
    else if (Per == EHPersonality::MSVC_CXX &&
             isMSVCXXFrameHandler4(F.getPersonalityFn()))
      Name = "__GSHandlerCheck_EH4";
    else
      Name = "__GSHandlerCheck_EH";
  }
  if (Asm->TM.getTargetTriple().isWindowsArm64EC()) {
    SmallString<32> ECName("#");
    ECName += Name;
    return Asm->OutContext.getOrCreateSymbol(ECName);
  }
  return Asm->OutContext.getOrCreateSymbol(Name);
}

/// GS handler data, after the handler's own data.
/// - For NTUW (Alpha/MIPS/PowerPC): 4-byte signed cookie offset from
///   establisher frame (or from the aligned CFA when GS_HAS_ALIGN is set),
///   followed by 4-byte flags (0, or GS_HAS_ALIGN = 0x4 on realigned frames,
///   in which case int32_t AlignedBaseOffset and uint32_t Alignment follow).
/// - For Win64 x86-64 / ARM64: 4-byte GSUnwindInfo = CookieOffset | Flags,
///   where bits 0..1 carry UNW_FLAG_EHANDLER (0x1) / UNW_FLAG_UHANDLER (0x2)
///   for the wrapped handler (__C_specific_handler / __CxxFrameHandler3 / 4).
///   On Win64 x86-64 realigned frames, bit 2 (GS_HAS_ALIGN = 0x4) is set and
///   followed by int32_t AlignedBaseOffset (0, since LLVM aligns RSP directly
///   from EstablisherFrame) and uint32_t Alignment.
void WinException::emitNTUWGSHandlerData() {
  auto &OS = *Asm->OutStreamer;
  if (usesNTUW(*Asm)) {
    const MachineFunction &MF = *Asm->MF;
    const bool HasRealign =
        MF.getSubtarget().getRegisterInfo()->hasStackRealignment(MF);
    if (OS.isVerboseAsm())
      OS.AddComment("GS cookie offset");
    OS.emitValue(MCConstantExpr::create(*GSCookieOffset, Asm->OutContext), 4);
    if (OS.isVerboseAsm())
      OS.AddComment("GS flags");
    OS.emitInt32(HasRealign ? 0x4u : 0u);
    if (HasRealign) {
      int32_t AlignedBaseOffset = 0;
      if (Asm->TM.getTargetTriple().isMIPS())
        AlignedBaseOffset = static_cast<int32_t>(
            MF.getSubtarget().getFrameLowering()->getWinEHParentFrameOffset(
                MF));
      if (OS.isVerboseAsm())
        OS.AddComment("GS aligned base offset");
      OS.emitInt32(AlignedBaseOffset);
      if (OS.isVerboseAsm())
        OS.AddComment("GS stack alignment");
      OS.emitInt32(
          static_cast<uint32_t>(MF.getFrameInfo().getMaxAlign().value()));
    }
    return;
  }

  const MachineFunction &MF = *Asm->MF;
  uint32_t GSFlags = 0;
  bool HasActivePersonality =
      CurrentFuncletUsesPersonality ||
      (CurrentFuncletEntry == nullptr && shouldEmitPersonality);
  if (HasActivePersonality) {
    const Function &F = MF.getFunction();
    EHPersonality Per =
        classifyEHPersonality(F.getPersonalityFn()->stripPointerCasts());
    if (Per == EHPersonality::MSVC_CXX) {
      const WinEHFuncInfo &FuncInfo = *MF.getWinEHFuncInfo();
      bool IsExceptionHandler =
          F.hasFnAttribute(MSVCXXEH4NoexceptAttr) ||
          llvm::any_of(FuncInfo.TryBlockMap,
                       [](const WinEHTryBlockMapEntry &Entry) {
                         return Entry.Owner == nullptr;
                       });
      GSFlags = (IsExceptionHandler ? 0x1u : 0u) | 0x2u;
    } else if (Per == EHPersonality::MSVC_TableSEH) {
      if (const WinEHFuncInfo *FuncInfo = MF.getWinEHFuncInfo()) {
        for (const SEHUnwindMapEntry &UME : FuncInfo->SEHUnwindMap)
          GSFlags |= UME.IsFinally ? 0x2u : 0x1u;
      }
    } else {
      GSFlags = 0x3u;
    }
  }

  const bool HasWin64X86Align =
      Asm->TM.getTargetTriple().isX86_64() &&
      MF.getSubtarget().getRegisterInfo()->hasStackRealignment(MF);
  if (HasWin64X86Align)
    GSFlags |= 0x4u; // GS_HAS_ALIGN

  if (OS.isVerboseAsm())
    OS.AddComment("GS handler data (cookie offset | flags)");
  OS.emitInt32(static_cast<uint32_t>(*GSCookieOffset) | GSFlags);
  if (HasWin64X86Align) {
    if (OS.isVerboseAsm())
      OS.AddComment("GS aligned base offset");
    OS.emitInt32(0);
    if (OS.isVerboseAsm())
      OS.AddComment("GS stack alignment");
    OS.emitInt32(static_cast<uint32_t>(getWin64X86StackAlignment(MF).value()));
  }
}

void WinException::beginFunction(const MachineFunction *MF) {
  shouldEmitMoves = shouldEmitPersonality = shouldEmitLSDA = false;
  HasExplicitWinCFIRanges = false;
  CurrentFuncletUsesPersonality = false;
  GSCookieOffset.reset();

  // If any landing pads survive, we need an EH table.
  bool hasLandingPads = !MF->getLandingPads().empty();
  bool hasEHFunclets = MF->hasEHFunclets();

  const Function &F = MF->getFunction();

  if (usesIA64WindowsEH(*Asm))
    shouldEmitMoves = MF->usesWindowsUnwindInfo();
  else
    shouldEmitMoves = MF->hasWinCFI() && MF->needsWinCFI();

  const TargetLoweringObjectFile &TLOF = Asm->getObjFileLowering();
  unsigned PerEncoding = TLOF.getPersonalityEncoding();

  EHPersonality Per = EHPersonality::Unknown;
  const Function *PerFn = nullptr;
  if (F.hasPersonalityFn()) {
    PerFn = dyn_cast<Function>(F.getPersonalityFn()->stripPointerCasts());
    Per = classifyEHPersonality(PerFn);
  }

  // An FH3/FH4 noexcept function needs its personality whenever a potentially
  // throwing call survives, even without uwtable (-fno-unwind-tables).
  // Call sites inside a noexcept (nounwind) function may carry a call-site
  // nounwind attribute even when the callee can throw, so inspect the callee.
  bool IsCXXNoexcept =
      F.hasPersonalityFn() && F.hasFnAttribute(MSVCXXEH4NoexceptAttr) &&
      Per == EHPersonality::MSVC_CXX && !isLegacyMSVCCXXPersonality(F) &&
      llvm::any_of(F, [](const BasicBlock &BB) {
        return llvm::any_of(BB, [](const Instruction &I) {
          const auto *CB = dyn_cast<CallBase>(&I);
          if (!CB)
            return false;
          if (!CB->doesNotThrow())
            return true;
          if (CB->isInlineAsm())
            return false;
          const Function *Callee = CB->getCalledFunction();
          return !Callee || (!Callee->isIntrinsic() && !Callee->doesNotThrow());
        });
      });
  bool forceEmitPersonality =
      F.hasPersonalityFn() &&
      (IsCXXNoexcept ||
       (F.needsUnwindTableEntry() && !isNoOpWithoutInvoke(Per)));

  // A personality that is not a function, such as a null pointer, leaves PerFn
  // empty. Nothing downstream can emit a symbol for it, so gate both cases on
  // it, the same way DwarfCFIException does.
  shouldEmitPersonality =
      (forceEmitPersonality || ((hasLandingPads || hasEHFunclets) &&
                                PerEncoding != dwarf::DW_EH_PE_omit)) &&
      PerFn;

  unsigned LSDAEncoding = TLOF.getLSDAEncoding();
  shouldEmitLSDA = shouldEmitPersonality &&
    LSDAEncoding != dwarf::DW_EH_PE_omit;

  // If we're not using CFI, we don't want the CFI or the personality, but we
  // might want EH tables if we had EH pads.
  if (!MF->usesWindowsUnwindInfo()) {
    if (Per == EHPersonality::MSVC_X86SEH && !hasEHFunclets) {
      // If this is 32-bit SEH and we don't have any funclets (really invokes),
      // make sure we emit the parent offset label. Some unreferenced filter
      // functions may still refer to it.
      const WinEHFuncInfo &FuncInfo = *MF->getWinEHFuncInfo();
      StringRef FLinkageName =
          GlobalValue::dropLLVMManglingEscape(MF->getFunction().getName());
      emitEHRegistrationOffsetLabel(FuncInfo, FLinkageName);
    }
    shouldEmitLSDA = hasEHFunclets ||
                     (Per == EHPersonality::MSVC_CXX &&
                      F.hasFnAttribute(MSVCXXEH4NoexceptAttr));
    shouldEmitPersonality = false;
    return;
  }

  GSCookieOffset = getNTUWGSCookieOffset(*MF);
  MCSymbol *EntrySym =
      usesIA64WindowsEH(*Asm) ? Asm->getFunctionSymbolForDebug(&F)
                              : Asm->CurrentFnSym;
  beginFunclet(MF->front(), EntrySym);
}

void WinException::markFunctionEnd() {
  if (isAArch64 && CurrentFuncletEntry &&
      (shouldEmitMoves || shouldEmitPersonality) &&
      (!HasExplicitWinCFIRanges || Asm->OutStreamer->hasActiveWinCFI()))
    Asm->OutStreamer->emitWinCFIFuncletOrFuncEnd();
}

/// endFunction - Gather and emit post-function exception information.
///
void WinException::endFunction(const MachineFunction *MF) {
  if (!shouldEmitPersonality && !shouldEmitMoves && !shouldEmitLSDA)
    return;

  const Function &F = MF->getFunction();
  EHPersonality Per = EHPersonality::Unknown;
  if (F.hasPersonalityFn())
    Per = classifyEHPersonality(F.getPersonalityFn()->stripPointerCasts());

  endFuncletImpl();

  if (!MF->getEHContTargets().empty()) {
    // Copy the function's EH continuation targets to a module-level list.
    llvm::append_range(EHContTargets, MF->getEHContTargets());
  }

  // endFunclet will emit the necessary .xdata tables for table-based SEH.
  // On Windows IA-64, endFunclet emits only the 4-byte DIR32NB pointer to the
  // ScopeTable, so endFunction still emits the out-of-line ScopeTable.
  if (Per == EHPersonality::MSVC_TableSEH && MF->hasEHFunclets() &&
      !usesIA64WindowsEH(*Asm))
    return;
  if (Per == EHPersonality::MSVC_CXX && isLegacyMSVCCXXPersonality(F) &&
      usesLegacyRISCWindowsEH(*Asm))
    return;

  if (shouldEmitPersonality || shouldEmitLSDA) {
    Asm->OutStreamer->pushSection();

    // Just switch sections to the right xdata section.
    MCSection *XData = Asm->OutStreamer->getAssociatedXDataSection(
        Asm->OutStreamer->getCurrentSectionOnly());
    Asm->OutStreamer->switchSection(XData);

    // Emit the tables appropriate to the personality function in use. If we
    // don't recognize the personality, assume it uses an Itanium-style LSDA.
    if (Per == EHPersonality::MSVC_TableSEH) {
      if (usesIA64WindowsEH(*Asm)) {
        StringRef FuncLinkageName =
            GlobalValue::dropLLVMManglingEscape(F.getName());
        MCSymbol *ScopeTableSym = Asm->OutContext.getOrCreateSymbol(
            Twine("$seh_scope_table$", FuncLinkageName));
        Asm->OutStreamer->emitValueToAlignment(Align(4));
        Asm->OutStreamer->emitLabel(ScopeTableSym);
      }
      emitCSpecificHandlerTable(MF);
      if (GSCookieOffset && !usesIA64WindowsEH(*Asm))
        emitNTUWGSHandlerData();
    } else if (Per == EHPersonality::MSVC_X86SEH)
      emitExceptHandlerTable(MF);
    else if (Per == EHPersonality::MSVC_CXX) {
      if (isMSVCXXFrameHandler4(F.getPersonalityFn()))
        emitCXXFrameHandler4Table(MF);
      else
        emitCXXFrameHandler3Table(MF);
    } else if (Per == EHPersonality::CoreCLR)
      emitCLRExceptionTable(MF);
    else
      emitExceptionTable();

    Asm->OutStreamer->popSection();
  }
}

/// Retrieve the MCSymbol for a GlobalValue or MachineBasicBlock.
static MCSymbol *getMCSymbolForMBB(AsmPrinter *Asm,
                                   const MachineBasicBlock *MBB) {
  if (!MBB)
    return nullptr;

  assert(MBB->isEHFuncletEntry());

  // Give catches and cleanups a name based off of their parent function and
  // their funclet entry block's number.
  const MachineFunction *MF = MBB->getParent();
  const Function &F = MF->getFunction();
  StringRef FuncLinkageName = GlobalValue::dropLLVMManglingEscape(F.getName());
  MCContext &Ctx = MF->getContext();
  StringRef HandlerPrefix = MBB->isCleanupFuncletEntry() ? "dtor" : "catch";
  return Ctx.getOrCreateSymbol("?" + HandlerPrefix + "$" +
                               Twine(MBB->getNumber()) + "@?0?" +
                               FuncLinkageName + "@4HA");
}

static const FuncletPadInst *getFuncletPad(const MachineBasicBlock &MBB) {
  if (!MBB.isEHFuncletEntry() || !MBB.getBasicBlock())
    return nullptr;
  return dyn_cast<FuncletPadInst>(MBB.getBasicBlock()->getFirstNonPHIIt());
}

static unsigned getMIPSFrameNestLevel(const FuncletPadInst *Owner) {
  unsigned Level = 1;
  while (Owner) {
    ++Level;
    const Value *ParentPad = nullptr;
    if (const auto *CatchPad = dyn_cast<CatchPadInst>(Owner))
      ParentPad = CatchPad->getCatchSwitch()->getParentPad();
    else
      ParentPad = cast<CleanupPadInst>(Owner)->getParentPad();
    Owner = dyn_cast<FuncletPadInst>(ParentPad);
  }
  return Level;
}

bool WinException::funcletNeedsCXXFrameHandler4Personality(
    const MachineBasicBlock &MBB) const {
  const FuncletPadInst *Owner = getFuncletPad(MBB);
  if (!Owner)
    return !MBB.isEHFuncletEntry();
  if (!isa<CatchPadInst>(Owner))
    return false;

  const WinEHFuncInfo &FuncInfo = *Asm->MF->getWinEHFuncInfo();
  return llvm::any_of(FuncInfo.CxxUnwindMap,
                      [Owner](const CxxUnwindMapEntry &Entry) {
                        return Entry.Owner == Owner;
                      }) ||
         llvm::any_of(FuncInfo.TryBlockMap,
                      [Owner](const WinEHTryBlockMapEntry &Entry) {
                        return Entry.Owner == Owner;
                      });
}

MCSymbol *WinException::getCXXFuncInfoSymbol(
    const MachineBasicBlock &MBB) const {
  const Function &F = Asm->MF->getFunction();
  if (!MBB.isEHFuncletEntry()) {
    StringRef FuncLinkageName =
        GlobalValue::dropLLVMManglingEscape(F.getName());
    return Asm->OutContext.getOrCreateSymbol(
        Twine("$cppxdata$", FuncLinkageName));
  }

  MCSymbol *FuncletSym = getMCSymbolForMBB(Asm, &MBB);
  return Asm->OutContext.getOrCreateSymbol(
      Twine("$cppxdata$", FuncletSym->getName()));
}

void WinException::beginFunclet(const MachineBasicBlock &MBB, MCSymbol *Sym) {
  CurrentFuncletEntry = &MBB;

  const Function &F = Asm->MF->getFunction();
  // If a symbol was not provided for the funclet, invent one.
  if (!Sym) {
    Sym = getMCSymbolForMBB(Asm, &MBB);

    // Describe our funclet symbol as a function with internal linkage.
    Asm->OutStreamer->beginCOFFSymbolDef(Sym);
    Asm->OutStreamer->emitCOFFSymbolStorageClass(COFF::IMAGE_SYM_CLASS_STATIC);
    Asm->OutStreamer->emitCOFFSymbolType(COFF::IMAGE_SYM_DTYPE_FUNCTION
                                         << COFF::SCT_COMPLEX_TYPE_SHIFT);
    Asm->OutStreamer->endCOFFSymbolDef();

    // We want our funclet's entry point to be aligned such that no nops will be
    // present after the label.
    Asm->emitAlignment(
        std::max(Asm->MF->getPreferredAlignment(), MBB.getAlignment()), &F);

    // Now that we've emitted the alignment directive, point at our funclet.
    Asm->OutStreamer->emitLabel(Sym);
  }

  // Mark 'Sym' as starting our funclet.
  if (shouldEmitMoves || shouldEmitPersonality) {
    CurrentFuncletTextSection = Asm->OutStreamer->getCurrentSectionOnly();
    HasExplicitWinCFIRanges = Asm->hasExplicitWinCFIRanges();
    if (!HasExplicitWinCFIRanges)
      Asm->OutStreamer->emitWinCFIStartProc(Sym);
  }

  CurrentFuncletUsesPersonality = shouldEmitPersonality;
  // The NT PowerPC and Alpha C++ runtimes call funclets through a runtime
  // wrapper. Exceptions leaving a funclet must unwind through that wrapper,
  // so only the parent function carries __CxxFrameHandler in .pdata. (Alpha
  // funclets share the parent's EH context record through $15.)
  if ((usesPPCWindowsEH(*Asm) ||
       (usesAlphaWindowsEH(*Asm) && isLegacyMSVCCXXPersonality(F))) &&
      MBB.isEHFuncletEntry())
    CurrentFuncletUsesPersonality = false;
  bool IsExceptionHandler = true;
  if (CurrentFuncletUsesPersonality &&
      isMSVCXXFrameHandler4(F.getPersonalityFn())) {
    CurrentFuncletUsesPersonality =
        funcletNeedsCXXFrameHandler4Personality(MBB);
    if (CurrentFuncletUsesPersonality) {
      const WinEHFuncInfo &FuncInfo = *Asm->MF->getWinEHFuncInfo();
      const FuncletPadInst *Owner = getFuncletPad(MBB);
      IsExceptionHandler =
          (!Owner && F.hasFnAttribute(MSVCXXEH4NoexceptAttr)) ||
          llvm::any_of(FuncInfo.TryBlockMap,
                       [Owner](const WinEHTryBlockMapEntry &Entry) {
                         return Entry.Owner == Owner;
                       });
    }
  }

  if (CurrentFuncletUsesPersonality) {
    const TargetLoweringObjectFile &TLOF = Asm->getObjFileLowering();
    const Function *PerFn = nullptr;

    // Determine which personality routine we are using for this funclet.
    if (F.hasPersonalityFn())
      PerFn = dyn_cast<Function>(F.getPersonalityFn()->stripPointerCasts());
    const MCSymbol *PersHandlerSym =
        TLOF.getCFIPersonalitySymbol(PerFn, Asm->TM, MMI);
    if (GSCookieOffset && !MBB.isEHFuncletEntry())
      PersHandlerSym = getNTUWGSHandler(F);

    // Do not emit a .seh_handler directives for cleanup funclets.
    // FIXME: This means cleanup funclets cannot handle exceptions. Given that
    // Clang doesn't produce EH constructs inside cleanup funclets and LLVM's
    // inliner doesn't allow inlining them, this isn't a major problem in
    // practice.
    bool HandlerUnwind = true;
    bool HandlerExcept =
        IsExceptionHandler ||
        (GSCookieOffset && !MBB.isEHFuncletEntry() && !usesNTUW(*Asm));
    if (usesIA64WindowsEH(*Asm) && PerFn &&
        classifyEHPersonality(PerFn) == EHPersonality::MSVC_TableSEH &&
        !(GSCookieOffset && !MBB.isEHFuncletEntry())) {
      HandlerUnwind = false;
      HandlerExcept = false;
      if (const WinEHFuncInfo *FuncInfo = Asm->MF->getWinEHFuncInfo()) {
        for (const SEHUnwindMapEntry &UME : FuncInfo->SEHUnwindMap) {
          if (UME.IsFinally)
            HandlerUnwind = true;
          else
            HandlerExcept = true;
        }
      }
      if (!HandlerUnwind && !HandlerExcept)
        HandlerUnwind = HandlerExcept = true;
    }
    if (!CurrentFuncletEntry->isCleanupFuncletEntry())
      Asm->OutStreamer->emitWinEHHandler(PersHandlerSym, HandlerUnwind,
                                         HandlerExcept);
  } else if (GSCookieOffset && !MBB.isEHFuncletEntry() &&
             (!HasExplicitWinCFIRanges ||
              Asm->OutStreamer->hasActiveWinCFI())) {
    // A function with no active EH handler (including one whose EH pads were
    // optimized away) checks its cookie with __GSHandlerCheck while unwound.
    StringRef Name = Asm->TM.getTargetTriple().isWindowsArm64EC()
                         ? "#__GSHandlerCheck"
                         : "__GSHandlerCheck";
    Asm->OutStreamer->emitWinEHHandler(
        Asm->OutContext.getOrCreateSymbol(Name), true, true);
  }
}

void WinException::endFunclet() {
  if (isAArch64 && CurrentFuncletEntry &&
      (shouldEmitMoves || shouldEmitPersonality)) {
    Asm->OutStreamer->switchSection(CurrentFuncletTextSection);
    Asm->OutStreamer->emitWinCFIFuncletOrFuncEnd();
  }
  endFuncletImpl();
}

void WinException::endFuncletImpl() {
  // No funclet to process?  Great, we have nothing to do.
  if (!CurrentFuncletEntry)
    return;

  const MachineFunction *MF = Asm->MF;
  if (shouldEmitMoves || shouldEmitPersonality) {
    const Function &F = MF->getFunction();
    EHPersonality Per = EHPersonality::Unknown;
    if (F.hasPersonalityFn())
      Per = classifyEHPersonality(F.getPersonalityFn()->stripPointerCasts());

    // Ensure the active streamer section is the funclet's .text section before
    // emitWinEHHandlerData() closes the code range (e.g. if emitJumpTableInfo
    // switched to .rdata between emitFunctionBodyEnd and endFunction).
    if (usesIA64WindowsEH(*Asm))
      Asm->OutStreamer->switchSection(CurrentFuncletTextSection);

    if (Per == EHPersonality::MSVC_CXX && isLegacyMSVCCXXPersonality(F) &&
        usesLegacyRISCWindowsEH(*Asm)) {
      bool EmitLegacyCXXData =
          usesMIPSWindowsEH(*Asm)
              ? !CurrentFuncletEntry->isCleanupFuncletEntry()
              : (CurrentFuncletUsesPersonality &&
                 !CurrentFuncletEntry->isEHFuncletEntry());
      if (EmitLegacyCXXData) {
        // Historical RISC pdata points directly at FuncInfo rather than an
        // x64-style handler-data slot containing a pointer to FuncInfo.
        Asm->OutStreamer->setCurrentWinEHHandlerDataSymbol(
            getCXXFuncInfoSymbol(*CurrentFuncletEntry));
        Asm->OutStreamer->emitWinEHHandlerData();
        emitCXXFrameHandler3Table(
            MF, CurrentFuncletEntry->isEHFuncletEntry() ? CurrentFuncletEntry
                                                        : nullptr);
      }
    } else if (Per == EHPersonality::MSVC_CXX &&
               CurrentFuncletUsesPersonality &&
               !CurrentFuncletEntry->isCleanupFuncletEntry()) {
      // Emit an UNWIND_INFO struct describing the prologue.
      Asm->OutStreamer->emitWinEHHandlerData();

      // If this is a C++ catch funclet (or the parent function),
      // emit a reference to the LSDA for the parent function.
      MCSymbol *FuncInfoXData;
      if (isMSVCXXFrameHandler4(F.getPersonalityFn())) {
        FuncInfoXData = getCXXFuncInfoSymbol(*CurrentFuncletEntry);
      } else {
        StringRef FuncLinkageName =
            GlobalValue::dropLLVMManglingEscape(F.getName());
        FuncInfoXData = Asm->OutContext.getOrCreateSymbol(
            Twine("$cppxdata$", FuncLinkageName));
      }
      Asm->OutStreamer->emitValue(create32bitRef(FuncInfoXData), 4);
      if (GSCookieOffset && !CurrentFuncletEntry->isEHFuncletEntry())
        emitNTUWGSHandlerData();
    } else if (Per == EHPersonality::MSVC_TableSEH &&
               CurrentFuncletUsesPersonality &&
               (MF->hasEHFunclets() || usesIA64WindowsEH(*Asm)) &&
               !CurrentFuncletEntry->isEHFuncletEntry()) {
      // Emit an UNWIND_INFO struct describing the prologue.
      Asm->OutStreamer->emitWinEHHandlerData();

      if (usesIA64WindowsEH(*Asm)) {
        // Windows IA-64 .xdata stores a 4-byte DIR32NB RVA pointer to the
        // out-of-line ScopeTable immediately after the personality RVA.
        StringRef FuncLinkageName =
            GlobalValue::dropLLVMManglingEscape(F.getName());
        MCSymbol *ScopeTableSym = Asm->OutContext.getOrCreateSymbol(
            Twine("$seh_scope_table$", FuncLinkageName));
        Asm->OutStreamer->emitValue(create32bitRef(ScopeTableSym), 4);
      } else {
        // If this is the parent function in Win64 SEH, emit the LSDA
        // immediately following .seh_handlerdata.
        emitCSpecificHandlerTable(MF);
      }
      if (GSCookieOffset)
        emitNTUWGSHandlerData();
    } else if (GSCookieOffset && !CurrentFuncletUsesPersonality &&
               !CurrentFuncletEntry->isEHFuncletEntry() &&
               (!HasExplicitWinCFIRanges ||
                Asm->OutStreamer->hasActiveWinCFI())) {
      Asm->OutStreamer->emitWinEHHandlerData();
      emitNTUWGSHandlerData();
    } else if (shouldEmitPersonality || shouldEmitLSDA) {
      // Emit an UNWIND_INFO struct describing the prologue.
      Asm->OutStreamer->emitWinEHHandlerData();
      // In these cases, no further info is written to the .xdata section
      // right here, but is written by e.g. emitExceptionTable in endFunction()
      // above.
    } else {
      // No need to emit the EH handler data right here if nothing needs
      // writing to the .xdata section; it will be emitted for all
      // functions that need it in the end anyway.
    }

    // Switch back to the funclet start .text section now that we are done
    // writing to .xdata, and emit an .seh_endproc directive to mark the end of
    // the function.
    Asm->OutStreamer->switchSection(CurrentFuncletTextSection);
    if (!HasExplicitWinCFIRanges || Asm->OutStreamer->hasActiveWinCFI())
      Asm->OutStreamer->emitWinCFIEndProc();
  }

  // Let's make sure we don't try to end the same funclet twice.
  CurrentFuncletEntry = nullptr;
  CurrentFuncletUsesPersonality = false;
}

const MCExpr *WinException::create32bitRef(const MCSymbol *Value) {
  if (!Value)
    return MCConstantExpr::create(0, Asm->OutContext);
  auto Spec = useImageRel32 ? uint16_t(MCSymbolRefExpr::VK_COFF_IMGREL32) : 0;
  return MCSymbolRefExpr::create(Value, Spec, Asm->OutContext);
}

const MCExpr *WinException::create32bitRef(const GlobalValue *GV) {
  if (!GV)
    return MCConstantExpr::create(0, Asm->OutContext);
  return create32bitRef(Asm->getSymbol(GV));
}

const MCExpr *WinException::getLabel(const MCSymbol *Label) {
  return create32bitRef(Label);
}

const MCExpr *WinException::getOffset(const MCSymbol *OffsetOf,
                                      const MCSymbol *OffsetFrom) {
  return MCBinaryExpr::createSub(
      MCSymbolRefExpr::create(OffsetOf, Asm->OutContext),
      MCSymbolRefExpr::create(OffsetFrom, Asm->OutContext), Asm->OutContext);
}

const MCExpr *WinException::getOffsetPlusOne(const MCSymbol *OffsetOf,
                                             const MCSymbol *OffsetFrom) {
  return MCBinaryExpr::createAdd(getOffset(OffsetOf, OffsetFrom),
                                 MCConstantExpr::create(1, Asm->OutContext),
                                 Asm->OutContext);
}

int WinException::getFrameIndexOffset(int FrameIndex,
                                      const WinEHFuncInfo &FuncInfo) {
  const TargetFrameLowering &TFI = *Asm->MF->getSubtarget().getFrameLowering();
  const Function &F = Asm->MF->getFunction();
  const Triple &TT = Asm->TM.getTargetTriple();
  if ((isLegacyMSVCCXXPersonality(F) && usesMIPSWindowsEH(*Asm)) ||
      (usesNTUW(*Asm) && TT.isMIPS()))
    // NT MIPS records frame displacements from the outermost parent's
    // establisher frame, which lies below the incoming SP by the first step
    // of a two-step allocation.
    return TFI.getFrameIndexReferenceFromSP(*Asm->MF, FrameIndex).getFixed() +
           TFI.getWinEHParentFrameOffset(*Asm->MF);
  if ((isLegacyMSVCCXXPersonality(F) &&
       (usesPPCWindowsEH(*Asm) || usesAlphaWindowsEH(*Asm))) ||
      (usesNTUW(*Asm) && !TT.isMIPS()))
    // NT PowerPC and Alpha record catch-object displacements from the
    // incoming SP, which is the establisher frame returned by
    // RtlVirtualUnwind (on Alpha, the virtual frame pointer).
    return Asm->MF->getFrameInfo().getObjectOffset(FrameIndex);

  if (usesIA64WindowsEH(*Asm) || TT.isARM() || TT.isThumb())
    // Windows IA-64 and ARM32 establish frames at incoming SP, so
    // CatchObjOffset and UnwindHelp displacements are signed offsets from SP.
    return Asm->MF->getFrameInfo().getObjectOffset(FrameIndex);

  Register UnusedReg;
  if (Asm->MAI.getWinEHEncodingType() == WinEH::EncodingType::RISCV64) {
    // RVUW establishes the parent frame in FP (s0) or BP (s1 when realigned).
    StackOffset Offset =
        Asm->MF->getFrameInfo().isFixedObjectIndex(FrameIndex)
            ? TFI.getFrameIndexReference(*Asm->MF, FrameIndex, UnusedReg)
            : TFI.getNonLocalFrameIndexReference(*Asm->MF, FrameIndex);
    assert(!Offset.getScalable() &&
           "Frame offsets with a scalable component are not supported");
    return Offset.getFixed();
  }

  if (Asm->MF->usesWindowsUnwindInfo()) {
    StackOffset Offset =
        TFI.getFrameIndexReferencePreferSP(*Asm->MF, FrameIndex, UnusedReg,
                                           /*IgnoreSPUpdates*/ true);
    assert(UnusedReg ==
           Asm->MF->getSubtarget()
               .getTargetLowering()
               ->getStackPointerRegisterToSaveRestore());
    return Offset.getFixed();
  }

  // For 32-bit, offsets should be relative to the end of the EH registration
  // node. For 64-bit, it's relative to SP at the end of the prologue.
  assert(FuncInfo.EHRegNodeEndOffset != INT_MAX);
  StackOffset Offset = TFI.getFrameIndexReference(*Asm->MF, FrameIndex, UnusedReg);
  Offset += StackOffset::getFixed(FuncInfo.EHRegNodeEndOffset);
  assert(!Offset.getScalable() &&
         "Frame offsets with a scalable component are not supported");
  return Offset.getFixed();
}

namespace {

/// Top-level state used to represent unwind to caller
const int NullState = -1;

struct InvokeStateChange {
  /// EH Label immediately after the last invoke in the previous state, or
  /// nullptr if the previous state was the null state.
  const MCSymbol *PreviousEndLabel;

  /// EH label immediately before the first invoke in the new state, or nullptr
  /// if the new state is the null state.
  const MCSymbol *NewStartLabel;

  /// State of the invoke following NewStartLabel, or NullState to indicate
  /// the presence of calls which may unwind to caller.
  int NewState;
};

/// Iterator that reports all the invoke state changes in a range of machine
/// basic blocks.  Changes to the null state are reported whenever a call that
/// may unwind to caller is encountered.  The MBB range is expected to be an
/// entire function or funclet, and the start and end of the range are treated
/// as being in the NullState even if there's not an unwind-to-caller call
/// before the first invoke or after the last one (i.e., the first state change
/// reported is the first change to something other than NullState, and a
/// change back to NullState is always reported at the end of iteration).
class InvokeStateChangeIterator {
  InvokeStateChangeIterator(const WinEHFuncInfo &EHInfo,
                            MachineFunction::const_iterator MFI,
                            MachineFunction::const_iterator MFE,
                            MachineBasicBlock::const_iterator MBBI,
                            int BaseState)
      : EHInfo(EHInfo), MFI(MFI), MFE(MFE), MBBI(MBBI), BaseState(BaseState) {
    LastStateChange.PreviousEndLabel = nullptr;
    LastStateChange.NewStartLabel = nullptr;
    LastStateChange.NewState = BaseState;
    scan();
  }

public:
  static iterator_range<InvokeStateChangeIterator>
  range(const WinEHFuncInfo &EHInfo, MachineFunction::const_iterator Begin,
        MachineFunction::const_iterator End, int BaseState = NullState) {
    // Reject empty ranges to simplify bookkeeping by ensuring that we can get
    // the end of the last block.
    assert(Begin != End);
    auto BlockBegin = Begin->begin();
    auto BlockEnd = std::prev(End)->end();
    return make_range(
        InvokeStateChangeIterator(EHInfo, Begin, End, BlockBegin, BaseState),
        InvokeStateChangeIterator(EHInfo, End, End, BlockEnd, BaseState));
  }

  // Iterator methods.
  bool operator==(const InvokeStateChangeIterator &O) const {
    assert(BaseState == O.BaseState);
    // Must be visiting same block.
    if (MFI != O.MFI)
      return false;
    // Must be visiting same isntr.
    if (MBBI != O.MBBI)
      return false;
    // At end of block/instr iteration, we can still have two distinct states:
    // one to report the final EndLabel, and another indicating the end of the
    // state change iteration.  Check for CurrentEndLabel equality to
    // distinguish these.
    return CurrentEndLabel == O.CurrentEndLabel;
  }

  bool operator!=(const InvokeStateChangeIterator &O) const {
    return !operator==(O);
  }
  InvokeStateChange &operator*() { return LastStateChange; }
  InvokeStateChange *operator->() { return &LastStateChange; }
  InvokeStateChangeIterator &operator++() { return scan(); }

private:
  InvokeStateChangeIterator &scan();

  const WinEHFuncInfo &EHInfo;
  const MCSymbol *CurrentEndLabel = nullptr;
  MachineFunction::const_iterator MFI;
  MachineFunction::const_iterator MFE;
  MachineBasicBlock::const_iterator MBBI;
  InvokeStateChange LastStateChange;
  bool VisitingInvoke = false;
  int BaseState;
};

} // end anonymous namespace

InvokeStateChangeIterator &InvokeStateChangeIterator::scan() {
  bool IsNewBlock = false;
  for (; MFI != MFE; ++MFI, IsNewBlock = true) {
    if (IsNewBlock)
      MBBI = MFI->begin();
    for (auto MBBE = MFI->end(); MBBI != MBBE; ++MBBI) {
      const MachineInstr &MI = *MBBI;
      if (!VisitingInvoke && LastStateChange.NewState != BaseState &&
          MI.isCall() && !EHStreamer::callToNoUnwindFunction(&MI)) {
        // Indicate a change of state to the null state.  We don't have
        // start/end EH labels handy but the caller won't expect them for
        // null state regions.
        LastStateChange.PreviousEndLabel = CurrentEndLabel;
        LastStateChange.NewStartLabel = nullptr;
        LastStateChange.NewState = BaseState;
        CurrentEndLabel = nullptr;
        // Don't re-visit this instr on the next scan
        ++MBBI;
        return *this;
      }

      // All other state changes are at EH labels before/after invokes.
      if (!MI.isEHLabel())
        continue;
      MCSymbol *Label = MI.getOperand(0).getMCSymbol();
      if (Label == CurrentEndLabel) {
        VisitingInvoke = false;
        continue;
      }
      auto InvokeMapIter = EHInfo.LabelToStateMap.find(Label);
      // Ignore EH labels that aren't the ones inserted before an invoke
      if (InvokeMapIter == EHInfo.LabelToStateMap.end())
        continue;
      auto &StateAndEnd = InvokeMapIter->second;
      int NewState = StateAndEnd.first;
      // Keep track of the fact that we're between EH start/end labels so
      // we know not to treat the inoke we'll see as unwinding to caller.
      VisitingInvoke = true;
      if (NewState == LastStateChange.NewState) {
        // The state isn't actually changing here.  Record the new end and
        // keep going.
        CurrentEndLabel = StateAndEnd.second;
        continue;
      }
      // Found a state change to report
      LastStateChange.PreviousEndLabel = CurrentEndLabel;
      LastStateChange.NewStartLabel = Label;
      LastStateChange.NewState = NewState;
      // Start keeping track of the new current end
      CurrentEndLabel = StateAndEnd.second;
      // Don't re-visit this instr on the next scan
      ++MBBI;
      return *this;
    }
  }
  // Iteration hit the end of the block range.
  if (LastStateChange.NewState != BaseState) {
    // Report the end of the last new state
    LastStateChange.PreviousEndLabel = CurrentEndLabel;
    LastStateChange.NewStartLabel = nullptr;
    LastStateChange.NewState = BaseState;
    // Leave CurrentEndLabel non-null to distinguish this state from end.
    assert(CurrentEndLabel != nullptr);
    return *this;
  }
  // We've reported all state changes and hit the end state.
  CurrentEndLabel = nullptr;
  return *this;
}

/// Emit the language-specific data that __C_specific_handler expects.  This
/// handler lives in the x64 Microsoft C runtime and allows catching or cleaning
/// up after faults with __try, __except, and __finally.  The typeinfo values
/// are not really RTTI data, but pointers to filter functions that return an
/// integer (1, 0, or -1) indicating how to handle the exception. For __finally
/// blocks and other cleanups, the landing pad label is zero, and the filter
/// function is actually a cleanup handler with the same prototype.  A catch-all
/// entry is modeled with a null filter function field and a non-zero landing
/// pad label.
///
/// Possible filter function return values:
///   EXCEPTION_EXECUTE_HANDLER (1):
///     Jump to the landing pad label after cleanups.
///   EXCEPTION_CONTINUE_SEARCH (0):
///     Continue searching this table or continue unwinding.
///   EXCEPTION_CONTINUE_EXECUTION (-1):
///     Resume execution at the trapping PC.
///
/// Inferred table structure:
///   struct Table {
///     int NumEntries;
///     struct Entry {
///       imagerel32 LabelStart;       // Inclusive
///       imagerel32 LabelEnd;         // Exclusive
///       imagerel32 FilterOrFinally;  // One means catch-all.
///       imagerel32 LabelLPad;        // Zero means __finally.
///     } Entries[NumEntries];
///   };
void WinException::emitCSpecificHandlerTable(const MachineFunction *MF) {
  auto &OS = *Asm->OutStreamer;
  MCContext &Ctx = Asm->OutContext;
  const WinEHFuncInfo &FuncInfo = *MF->getWinEHFuncInfo();

  bool VerboseAsm = OS.isVerboseAsm();
  auto AddComment = [&](const Twine &Comment) {
    if (VerboseAsm)
      OS.AddComment(Comment);
  };

  if (!isAArch64) {
    // Emit a label assignment with the SEH frame offset so we can use it for
    // llvm.eh.recoverfp.
    StringRef FLinkageName =
        GlobalValue::dropLLVMManglingEscape(MF->getFunction().getName());
    MCSymbol *ParentFrameOffset =
        Ctx.getOrCreateParentFrameOffsetSymbol(FLinkageName);
    const MCExpr *MCOffset =
        MCConstantExpr::create(FuncInfo.SEHSetFrameOffset, Ctx);
    Asm->OutStreamer->emitAssignment(ParentFrameOffset, MCOffset);
  }

  // Use the assembler to compute the number of table entries through label
  // difference and division.
  MCSymbol *TableBegin =
      Ctx.createTempSymbol("lsda_begin", /*AlwaysAddSuffix=*/true);
  MCSymbol *TableEnd =
      Ctx.createTempSymbol("lsda_end", /*AlwaysAddSuffix=*/true);
  const MCExpr *LabelDiff = getOffset(TableEnd, TableBegin);
  const MCExpr *EntrySize = MCConstantExpr::create(16, Ctx);
  const MCExpr *EntryCount = MCBinaryExpr::createDiv(LabelDiff, EntrySize, Ctx);
  AddComment("Number of call sites");
  OS.emitValue(EntryCount, 4);

  OS.emitLabel(TableBegin);

  // Iterate over all the try ranges. LLVM allows arbitrary reordering of the
  // code, so our tables end up looking a bit different from MSVC's. Rather
  // than trying to match MSVC's tables exactly, we emit a denormalized table.
  // For each range in the same state, emit entries for all the actions that
  // would be taken in that state. This means our tables are slightly bigger,
  // which is OK.
  const MCSymbol *LastStartLabel = nullptr;
  int LastEHState = -1;
  // Break out before we enter into a finally funclet.
  // FIXME: We need to emit separate EH tables for cleanups.
  MachineFunction::const_iterator End = MF->end();
  MachineFunction::const_iterator Stop = std::next(MF->begin());
  while (Stop != End && !Stop->isEHFuncletEntry())
    ++Stop;
  for (const auto &StateChange :
       InvokeStateChangeIterator::range(FuncInfo, MF->begin(), Stop)) {
    // Emit all the actions for the state we just transitioned out of
    // if it was not the null state
    if (LastEHState != -1)
      emitSEHActionsForRange(FuncInfo, LastStartLabel,
                             StateChange.PreviousEndLabel, LastEHState);
    LastStartLabel = StateChange.NewStartLabel;
    LastEHState = StateChange.NewState;
  }

  OS.emitLabel(TableEnd);

  if (Asm->TM.getTargetTriple().isX86_64()) {
    StringRef FLinkageName =
        GlobalValue::dropLLVMManglingEscape(MF->getFunction().getName());
    MCSymbol *ParentFrameAlignMask = Ctx.getOrCreateSymbol(
        Asm->MAI.getInternalSymbolPrefix() + FLinkageName +
        "$parent_frame_align_mask");
    Asm->OutStreamer->emitAssignment(
        ParentFrameAlignMask,
        MCConstantExpr::create(FuncInfo.SEHFrameAlignMask, Ctx));
  }
}

void WinException::emitSEHActionsForRange(const WinEHFuncInfo &FuncInfo,
                                          const MCSymbol *BeginLabel,
                                          const MCSymbol *EndLabel, int State) {
  auto &OS = *Asm->OutStreamer;
  MCContext &Ctx = Asm->OutContext;
  bool VerboseAsm = OS.isVerboseAsm();
  auto AddComment = [&](const Twine &Comment) {
    if (VerboseAsm)
      OS.AddComment(Comment);
  };

  assert(BeginLabel && EndLabel);
  while (State != -1) {
    const SEHUnwindMapEntry &UME = FuncInfo.SEHUnwindMap[State];
    const MCExpr *FilterOrFinally;
    const MCExpr *ExceptOrNull;
    auto *Handler = cast<MachineBasicBlock *>(UME.Handler);
    if (UME.IsFinally) {
      FilterOrFinally = create32bitRef(getMCSymbolForMBB(Asm, Handler));
      ExceptOrNull = MCConstantExpr::create(0, Ctx);
    } else {
      // For an except, the filter can be 1 (catch-all) or a function label.
      // Legacy NT 4.0 Alpha and PowerPC __C_specific_handler do not check for
      // literal 1 and unconditionally call HandlerAddress, so synthesize a
      // tiny leaf filter returning 1 instead. Nested __IsLocalUnwind barriers
      // use a synthesized leaf filter returning 0 (EXCEPTION_CONTINUE_SEARCH).
      MCSymbol *Filter = nullptr;
      if (UME.Filter && UME.Filter->getName() == "__IsLocalUnwind") {
        if (!LocalUnwindFilterSym)
          LocalUnwindFilterSym =
              Ctx.createTempSymbol("seh_continue_search_filter");
        Filter = LocalUnwindFilterSym;
      } else if (UME.Filter) {
        if (usesIA64WindowsEH(*Asm)) {
          // Windows IA-64 __C_specific_handler invokes SEH filter functions
          // directly via their .text code entry RVA (`.filter`), not their
          // .rdata Plabel.
          Filter = Asm->getFunctionSymbolForDebug(UME.Filter);
        } else {
          Filter = Asm->getSymbol(UME.Filter);
          if (Asm->TM.getTargetTriple().isPPC32() &&
              Asm->TM.getTargetTriple().isOSWindows()) {
            // The Windows PowerPC C runtimes jump directly to filter code,
            // unlike ordinary calls through the two-word function descriptor.
            SmallString<128> EntryName("..");
            EntryName += Filter->getName();
            Filter = Ctx.getOrCreateSymbol(EntryName);
          }
        }
      } else if (usesAlphaWindowsEH(*Asm) || usesPPCWindowsEH(*Asm)) {
        if (!LegacyCatchAllFilterSym)
          LegacyCatchAllFilterSym =
              Ctx.createTempSymbol("seh_catch_all_filter");
        Filter = LegacyCatchAllFilterSym;
      }
      FilterOrFinally =
          Filter ? create32bitRef(Filter) : MCConstantExpr::create(1, Ctx);
      ExceptOrNull = create32bitRef(Handler->getSymbol());
    }

    AddComment("LabelStart");
    OS.emitValue(getLabel(BeginLabel), 4);
    AddComment("LabelEnd");
    OS.emitValue(getLabel(EndLabel), 4);
    AddComment(UME.IsFinally
                   ? "FinallyFunclet"
                   : (UME.Filter || usesAlphaWindowsEH(*Asm) ||
                      usesPPCWindowsEH(*Asm))
                         ? "FilterFunction"
                         : "CatchAll");
    OS.emitValue(FilterOrFinally, 4);
    AddComment(UME.IsFinally ? "Null" : "ExceptionHandler");
    OS.emitValue(ExceptOrNull, 4);

    assert(UME.ToState < State && "states should decrease");
    State = UME.ToState;
  }
}

void WinException::emitCXXFrameHandler4Table(const MachineFunction *MF) {
  if (Asm->TM.getTargetTriple().getArch() != Triple::x86_64 && !usesNTUW(*Asm))
    report_fatal_error(
        "__CxxFrameHandler4 is only supported on x86_64 and NTUW targets");

  const Function &F = MF->getFunction();
  MCStreamer &OS = *Asm->OutStreamer;
  const WinEHFuncInfo &FuncInfo = *MF->getWinEHFuncInfo();

  struct FuncletInfo {
    const FuncletPadInst *Owner = nullptr;
    const MachineBasicBlock *Entry = nullptr;
    SmallVector<int, 4> States;
    DenseMap<int, unsigned> LocalState;
    SmallVector<const WinEHTryBlockMapEntry *, 2> TryBlocks;
  };

  SmallVector<FuncletInfo, 2> Funclets;
  Funclets.emplace_back();
  Funclets.back().Entry = &MF->front();
  for (const MachineBasicBlock &MBB : *MF) {
    const FuncletPadInst *Owner = getFuncletPad(MBB);
    if (!Owner || !isa<CatchPadInst>(Owner) ||
        !funcletNeedsCXXFrameHandler4Personality(MBB))
      continue;
    Funclets.emplace_back();
    Funclets.back().Owner = Owner;
    Funclets.back().Entry = &MBB;
  }

  for (FuncletInfo &FI : Funclets) {
    if (FI.Owner) {
      auto It = FuncInfo.FuncletBaseStateMap.find(FI.Owner);
      assert(It != FuncInfo.FuncletBaseStateMap.end() &&
             "missing catch funclet base state");
      FI.States.push_back(It->second);
    }
    for (unsigned State = 0; State != FuncInfo.CxxUnwindMap.size(); ++State)
      if (FuncInfo.CxxUnwindMap[State].Owner == FI.Owner)
        FI.States.push_back(State);
    for (const WinEHTryBlockMapEntry &TryBlock : FuncInfo.TryBlockMap)
      if (TryBlock.Owner == FI.Owner)
        FI.TryBlocks.push_back(&TryBlock);
    for (unsigned State = 0; State != FI.States.size(); ++State)
      FI.LocalState[FI.States[State]] = State;
  }

  const bool IsEHa = MMI->getModule()->getModuleFlag("eh-asynch");
  const bool IsNoExcept = F.hasFnAttribute(MSVCXXEH4NoexceptAttr);
  const TargetFrameLowering *TFI = MF->getSubtarget().getFrameLowering();

  DenseMap<const MachineBasicBlock *, unsigned> MBBLayoutIndex;
  unsigned LayoutIdx = 0;
  for (const MachineBasicBlock &MBB : *MF)
    MBBLayoutIndex[&MBB] = LayoutIdx++;

  for (const FuncletInfo &FI : Funclets) {
    MCSymbol *FuncInfoXData = getCXXFuncInfoSymbol(*FI.Entry);
    MCSymbol *FuncletSym =
        FI.Owner ? getMCSymbolForMBB(Asm, FI.Entry) : nullptr;
    StringRef FuncLinkageName =
        GlobalValue::dropLLVMManglingEscape(F.getName());
    StringRef Suffix = FI.Owner ? FuncletSym->getName() : FuncLinkageName;

    MCSymbol *UnwindMapXData = nullptr;
    MCSymbol *TryBlockMapXData = nullptr;
    if (!FI.States.empty())
      UnwindMapXData =
          Asm->OutContext.getOrCreateSymbol(Twine("$stateUnwindMap$", Suffix));
    if (!FI.TryBlocks.empty())
      TryBlockMapXData =
          Asm->OutContext.getOrCreateSymbol(Twine("$tryMap$", Suffix));
    MCSymbol *IPToStateXData =
        Asm->OutContext.getOrCreateSymbol(Twine("$ip2state$", Suffix));

    SmallVector<std::pair<const MCExpr *, int>, 4> IPToStateTable;
    for (MachineFunction::const_iterator FuncletStart = MF->begin(),
                                         FuncletEnd = MF->begin(),
                                         End = MF->end();
         FuncletStart != End; FuncletStart = FuncletEnd) {
      while (++FuncletEnd != End && !FuncletEnd->isEHFuncletEntry())
        ;

      const FuncletPadInst *ThisOwner = getFuncletPad(*FuncletStart);
      if (ThisOwner != FI.Owner)
        continue;

      int BaseState = NullState;
      const MCSymbol *PreviousLabel = Asm->getFunctionBegin();
      if (FI.Owner) {
        BaseState = FuncInfo.FuncletBaseStateMap.find(FI.Owner)->second;
        PreviousLabel = getMCSymbolForMBB(Asm, &*FuncletStart);
      }

      for (const InvokeStateChange &StateChange :
           InvokeStateChangeIterator::range(FuncInfo, FuncletStart, FuncletEnd,
                                            BaseState)) {
        const MCSymbol *ChangeLabel = StateChange.NewStartLabel;
        if (!ChangeLabel)
          ChangeLabel = StateChange.PreviousEndLabel;
        assert(ChangeLabel && "FH4 state change has no location");

        int LocalState = NullState;
        if (auto It = FI.LocalState.find(StateChange.NewState);
            It != FI.LocalState.end())
          LocalState = It->second;
        IPToStateTable.emplace_back(getOffset(ChangeLabel, PreviousLabel),
                                    LocalState);
        PreviousLabel = ChangeLabel;
      }
      break;
    }

    uint8_t Header = 0;
    if (FI.Owner)
      Header |= 1 << 0;
    if (UnwindMapXData)
      Header |= 1 << 3;
    if (TryBlockMapXData)
      Header |= 1 << 4;
    if (!IsEHa)
      Header |= 1 << 5;
    if (!FI.Owner && IsNoExcept)
      Header |= 1 << 6;

    OS.emitValueToAlignment(Align(4));
    OS.emitLabel(FuncInfoXData);
    OS.emitInt8(Header);
    if (UnwindMapXData)
      OS.emitValue(create32bitRef(UnwindMapXData), 4);
    if (TryBlockMapXData)
      OS.emitValue(create32bitRef(TryBlockMapXData), 4);
    OS.emitValue(create32bitRef(IPToStateXData), 4);
    if (FI.Owner) {
      uint32_t ParentFrameOffset = 0;
      if (usesNTUW(*Asm)) {
        if (Asm->TM.getTargetTriple().isMIPS())
          ParentFrameOffset = static_cast<uint32_t>(-4);
        else if (FuncInfo.FuncletParentFrameIdx !=
                 std::numeric_limits<int>::max())
          ParentFrameOffset = static_cast<uint32_t>(
              MF->getFrameInfo().getObjectOffset(
                  FuncInfo.FuncletParentFrameIdx));
      } else {
        ParentFrameOffset = TFI->getWinEHParentFrameOffset(*MF);
      }
      OS.emitWinEH4IntValue(ParentFrameOffset);
    }

    if (UnwindMapXData) {
      OS.emitLabel(UnwindMapXData);
      OS.emitWinEH4IntValue(FI.States.size());

      SmallVector<unsigned, 4> EntryOffsets;
      unsigned EntryOffset = 0;
      for (int GlobalState : FI.States) {
        EntryOffsets.push_back(EntryOffset);
        const CxxUnwindMapEntry &UME = FuncInfo.CxxUnwindMap[GlobalState];

        int ToState = NullState;
        if (auto It = FI.LocalState.find(UME.ToState);
            It != FI.LocalState.end())
          ToState = It->second;
        assert(ToState < int(EntryOffsets.size()) - 1 &&
               "FH4 unwind states must point backwards");

        int TargetOffset = ToState == NullState ? -1 : EntryOffsets[ToState];
        unsigned NextOffset = EntryOffset - TargetOffset;
        uint32_t Type = unsigned(UME.Type);
        uint32_t Encoded = (NextOffset << 2) | Type;
        EntryOffset += OS.emitWinEH4IntValue(Encoded);
        if (UME.Type == CxxUnwindMapEntry::ActionType::Cleanup) {
          MCSymbol *CleanupSym = getMCSymbolForMBB(
              Asm, dyn_cast_if_present<MachineBasicBlock *>(UME.Cleanup));
          assert(CleanupSym && "FH4 cleanup action has no funclet");
          OS.emitValue(create32bitRef(CleanupSym), 4);
          EntryOffset += 4;
        } else if (UME.Type != CxxUnwindMapEntry::ActionType::NoUW) {
          assert(UME.Action && "FH4 direct action has no destructor");
          assert(!MF->getSubtarget().getRegisterInfo()->hasStackRealignment(
                     *MF) &&
                 "FH4 direct destructor action is invalid with stack "
                 "realignment");
          OS.emitValue(create32bitRef(UME.Action), 4);
          EntryOffset += 4;
          int ObjectOffset =
              getFrameIndexOffset(UME.Object.FrameIndex, FuncInfo);
          assert((usesNTUW(*Asm) || ObjectOffset >= 0) &&
                 "negative FH4 destructor object offset");
          EntryOffset +=
              OS.emitWinEH4IntValue(static_cast<uint32_t>(ObjectOffset));
        }
      }
    }

    SmallVector<MCSymbol *, 2> HandlerMaps;
    if (TryBlockMapXData) {
      OS.emitLabel(TryBlockMapXData);
      OS.emitWinEH4IntValue(FI.TryBlocks.size());
      for (unsigned I = 0; I != FI.TryBlocks.size(); ++I) {
        const WinEHTryBlockMapEntry &TBME = *FI.TryBlocks[I];
        MCSymbol *HandlerMapXData = Asm->OutContext.getOrCreateSymbol(
            Twine("$handlerMap$") + Twine(I) + "$" + Suffix);
        HandlerMaps.push_back(HandlerMapXData);

        auto Localize = [&](int State) {
          auto It = FI.LocalState.find(State);
          assert(It != FI.LocalState.end() && "FH4 state has wrong owner");
          return It->second;
        };
        auto LocalizeHigh = [&](int State) -> unsigned {
          // TBME.TryHigh may belong to a nested catch funclet allocated inside
          // this try block. Map it to the highest local state owned by FI.Owner
          // that does not exceed TBME.TryHigh.
          auto It = llvm::upper_bound(FI.States, State);
          assert(It != FI.States.begin() &&
                 "FH4 try high precedes owner's states");
          return unsigned(std::prev(It) - FI.States.begin());
        };
        assert(!TBME.HandlerArray.empty() && "try block has no handlers");
        const WinEHHandlerType &FirstHandler = TBME.HandlerArray.front();
        const BasicBlock *HandlerBB;
        if (auto *HandlerMBB =
                dyn_cast<MachineBasicBlock *>(FirstHandler.Handler))
          HandlerBB = HandlerMBB->getBasicBlock();
        else
          HandlerBB = cast<const BasicBlock *>(FirstHandler.Handler);
        auto *CatchPad = cast<CatchPadInst>(HandlerBB->getFirstNonPHIIt());
        auto CatchStateIt = FuncInfo.FuncletBaseStateMap.find(CatchPad);
        assert(CatchStateIt != FuncInfo.FuncletBaseStateMap.end() &&
               "missing FH4 catch state");
        int CatchState = CatchStateIt->second;

        unsigned LocalTryLow = Localize(TBME.TryLow);
        unsigned LocalTryHigh = LocalizeHigh(TBME.TryHigh);
        assert(LocalTryLow <= LocalTryHigh && "FH4 try range inverted");
        OS.emitWinEH4IntValue(LocalTryLow);
        OS.emitWinEH4IntValue(LocalTryHigh);
        OS.emitWinEH4IntValue(Localize(CatchState));
        OS.emitValue(create32bitRef(HandlerMapXData), 4);
      }

      for (unsigned I = 0; I != FI.TryBlocks.size(); ++I) {
        const WinEHTryBlockMapEntry &TBME = *FI.TryBlocks[I];
        OS.emitLabel(HandlerMaps[I]);
        OS.emitWinEH4IntValue(TBME.HandlerArray.size());
        for (const WinEHHandlerType &HT : TBME.HandlerArray) {
          bool EncodeContinuations = HT.Continuations.size() <= 2;
          bool ContinuationsAreRVA =
              EncodeContinuations &&
              llvm::any_of(
                  HT.Continuations, [&](const MBBOrBasicBlock &Continuation) {
                    const MachineBasicBlock *ContMBB =
                        cast<MachineBasicBlock *>(Continuation);
                    if (ContMBB->getSectionID() != FI.Entry->getSectionID())
                      return true;
                    return MBBLayoutIndex.lookup(ContMBB) <
                           MBBLayoutIndex.lookup(FI.Entry);
                  });
          unsigned ContinuationCount =
              EncodeContinuations ? HT.Continuations.size() : 0;
          int CatchObjOffset = 0;
          if (HT.CatchObj.FrameIndex != INT_MAX) {
            CatchObjOffset =
                getFrameIndexOffset(HT.CatchObj.FrameIndex, FuncInfo);
            assert(CatchObjOffset != 0 && "illegal FH4 catch object offset");
          }
          assert((usesNTUW(*Asm) || CatchObjOffset >= 0) &&
                 "negative FH4 catch object offset");

          uint8_t HandlerHeader = 0;
          if (HT.Adjectives)
            HandlerHeader |= 1 << 0;
          if (HT.TypeDescriptor)
            HandlerHeader |= 1 << 1;
          if (CatchObjOffset)
            HandlerHeader |= 1 << 2;
          if (ContinuationsAreRVA)
            HandlerHeader |= 1 << 3;
          HandlerHeader |= ContinuationCount << 4;
          OS.emitInt8(HandlerHeader);
          if (HT.Adjectives)
            OS.emitWinEH4IntValue(HT.Adjectives);
          if (HT.TypeDescriptor)
            OS.emitValue(create32bitRef(HT.TypeDescriptor), 4);
          if (CatchObjOffset)
            OS.emitWinEH4IntValue(static_cast<uint32_t>(CatchObjOffset));

          MCSymbol *HandlerSym = getMCSymbolForMBB(
              Asm, dyn_cast_if_present<MachineBasicBlock *>(HT.Handler));
          OS.emitValue(create32bitRef(HandlerSym), 4);
          const MCSymbol *RecordStart =
              FI.Owner ? FuncletSym : Asm->getFunctionBegin();
          for (const MBBOrBasicBlock &Continuation :
               ArrayRef(HT.Continuations).take_front(ContinuationCount)) {
            const MachineBasicBlock *ContinuationMBB =
                cast<MachineBasicBlock *>(Continuation);
            if (ContinuationsAreRVA)
              OS.emitValue(create32bitRef(ContinuationMBB->getSymbol()), 4);
            else
              OS.emitWinEH4Value(
                  getOffset(ContinuationMBB->getSymbol(), RecordStart));
          }
        }
      }
    }

    OS.emitLabel(IPToStateXData);
    OS.emitWinEH4IntValue(IPToStateTable.size());
    for (const auto &[IP, State] : IPToStateTable) {
      OS.emitWinEH4Value(IP);
      OS.emitWinEH4IntValue(State + 1);
    }
  }
}

void WinException::emitCXXFrameHandler3Table(
    const MachineFunction *MF, const MachineBasicBlock *LegacyCatchEntry) {
  const Function &F = MF->getFunction();
  auto &OS = *Asm->OutStreamer;
  const WinEHFuncInfo &FuncInfo = *MF->getWinEHFuncInfo();
  const bool IsMIPSEH =
      isLegacyMSVCCXXPersonality(F) && usesMIPSWindowsEH(*Asm);
  const bool IsPPCEH = isLegacyMSVCCXXPersonality(F) && usesPPCWindowsEH(*Asm);
  const bool IsAlphaEH =
      isLegacyMSVCCXXPersonality(F) && usesAlphaWindowsEH(*Asm);
  const bool IsLegacyRISCEH = IsMIPSEH || IsPPCEH || IsAlphaEH;

  // The NT4 MIPS runtime matches a try block only in the FuncInfo of the
  // frame whose body contains it: the parent's, or a catch funclet's for a
  // try inside that catch. Each FuncInfo therefore
  // lists the try blocks owned by its own body, in the parent's order.
  auto TriesOwnedBy = [&](const FuncletPadInst *Owner) {
    SmallVector<unsigned, 4> Tries;
    for (unsigned I = 0; I != FuncInfo.TryBlockMap.size(); ++I)
      if (!IsMIPSEH || FuncInfo.TryBlockMap[I].Owner == Owner)
        Tries.push_back(I);
    return Tries;
  };

  struct LegacyCatchFuncInfo {
    const MachineBasicBlock *Entry;
    const FuncletPadInst *Pad;
    unsigned TryBlockIndex;
    unsigned FrameNestLevel;
    MCSymbol *FuncInfoXData;
    MCSymbol *IPToStateXData;
    MCSymbol *UnwindMapXData;
    MCSymbol *TryBlockMapXData;
    int BaseState;
    SmallVector<std::pair<const MCExpr *, int>, 4> IPToStateTable;
  };
  SmallVector<LegacyCatchFuncInfo, 2> LegacyCatchInfos;

  if (IsMIPSEH) {
    for (unsigned I = 0; I != FuncInfo.TryBlockMap.size(); ++I) {
      const WinEHTryBlockMapEntry &TryBlock = FuncInfo.TryBlockMap[I];
      // A catch funclet's TryBlockIndex is its try block's index in the
      // enclosing FuncInfo; the runtime skips that try and those before it
      // when the funclet's exception reaches the enclosing frame.
      const SmallVector<unsigned, 4> Siblings = TriesOwnedBy(TryBlock.Owner);
      unsigned LocalIndex = llvm::find(Siblings, I) - Siblings.begin();
      for (const WinEHHandlerType &Handler : TryBlock.HandlerArray) {
        const auto *Entry =
            dyn_cast_if_present<MachineBasicBlock *>(Handler.Handler);
        if (!Entry || llvm::any_of(LegacyCatchInfos, [&](const auto &Info) {
              return Info.Entry == Entry;
            }))
          continue;

        MCSymbol *FuncletSym = getMCSymbolForMBB(Asm, Entry);
        LegacyCatchInfos.push_back(
            {Entry,
             getFuncletPad(*Entry),
             LocalIndex,
             getMIPSFrameNestLevel(TryBlock.Owner) + 1,
             getCXXFuncInfoSymbol(*Entry),
             Asm->OutContext.getOrCreateSymbol(
                 Twine("$ip2state$", FuncletSym->getName())),
             Asm->OutContext.getOrCreateSymbol(
                 Twine("$stateUnwindMap$", FuncletSym->getName())),
             Asm->OutContext.getOrCreateSymbol(
                 Twine("$tryMap$", FuncletSym->getName())),
             -1,
             {}});
      }
    }

    for (LegacyCatchFuncInfo &CatchInfo : LegacyCatchInfos) {
      for (auto FuncletStart = MF->begin(), End = MF->end();
           FuncletStart != End; ++FuncletStart) {
        if (&*FuncletStart != CatchInfo.Entry)
          continue;

        auto FuncletEnd = std::next(FuncletStart);
        while (FuncletEnd != End && !FuncletEnd->isEHFuncletEntry())
          ++FuncletEnd;

        const FuncletPadInst *Pad = getFuncletPad(*FuncletStart);
        auto BaseState = FuncInfo.FuncletBaseStateMap.find(Pad);
        assert(BaseState != FuncInfo.FuncletBaseStateMap.end() &&
               "missing MIPS catch funclet base state");
        CatchInfo.BaseState = BaseState->second;
        CatchInfo.IPToStateTable.emplace_back(
            create32bitRef(getMCSymbolForMBB(Asm, &*FuncletStart)),
            BaseState->second);
        for (const InvokeStateChange &StateChange :
             InvokeStateChangeIterator::range(FuncInfo, FuncletStart,
                                               FuncletEnd, BaseState->second)) {
          const MCSymbol *ChangeLabel = StateChange.NewStartLabel;
          if (!ChangeLabel)
            ChangeLabel = StateChange.PreviousEndLabel;
          CatchInfo.IPToStateTable.emplace_back(create32bitRef(ChangeLabel),
                                                StateChange.NewState);
        }
        break;
      }
    }
  }

  StringRef FuncLinkageName = GlobalValue::dropLLVMManglingEscape(F.getName());

  SmallVector<std::pair<const MCExpr *, int>, 4> IPToStateTable;
  MCSymbol *FuncInfoXData = nullptr;
  if (shouldEmitPersonality) {
    // If we're 64-bit, emit a pointer to the C++ EH data, and build a map from
    // IPs to state numbers. The Alpha runtime instead reads the state that
    // the function stores in its EH context record.
    FuncInfoXData =
        Asm->OutContext.getOrCreateSymbol(Twine("$cppxdata$", FuncLinkageName));
    if (!IsAlphaEH)
      computeIP2StateTable(MF, FuncInfo, IPToStateTable);
  } else {
    FuncInfoXData = Asm->OutContext.getOrCreateLSDASymbol(FuncLinkageName);
  }

  int UnwindHelpOffset = 0;
  // TODO: The check for UnwindHelpFrameIdx against max() below (and the
  // second check further below) can be removed if MS C++ unwinding is
  // implemented for ARM, when test/CodeGen/ARM/Windows/wineh-basic.ll
  // passes without the check.
  if (FuncInfo.UnwindHelpFrameIdx != std::numeric_limits<int>::max() &&
      MF->usesWindowsUnwindInfo())
    UnwindHelpOffset =
        getFrameIndexOffset(FuncInfo.UnwindHelpFrameIdx, FuncInfo);

  MCSymbol *UnwindMapXData = nullptr;
  MCSymbol *TryBlockMapXData = nullptr;
  MCSymbol *IPToStateXData = nullptr;
  if (!FuncInfo.CxxUnwindMap.empty())
    UnwindMapXData = Asm->OutContext.getOrCreateSymbol(
        Twine("$stateUnwindMap$", FuncLinkageName));
  const SmallVector<unsigned, 4> ParentTries = TriesOwnedBy(nullptr);
  if (!ParentTries.empty())
    TryBlockMapXData =
        Asm->OutContext.getOrCreateSymbol(Twine("$tryMap$", FuncLinkageName));
  if (!IPToStateTable.empty())
    IPToStateXData =
        Asm->OutContext.getOrCreateSymbol(Twine("$ip2state$", FuncLinkageName));

  bool VerboseAsm = OS.isVerboseAsm();
  auto AddComment = [&](const Twine &Comment) {
    if (VerboseAsm)
      OS.AddComment(Comment);
  };

  // TryBlockMap {
  //   int32_t      TryLow;
  //   int32_t      TryHigh;
  //   int32_t      CatchHigh; // not on Alpha
  //   int32_t      NumCatches;
  //   HandlerType *HandlerArray;
  // };
  auto EmitTryBlockMap = [&](ArrayRef<unsigned> Tries, MCSymbol *Label,
                             StringRef Suffix) {
    OS.emitLabel(Label);
    SmallVector<MCSymbol *, 1> HandlerMaps;
    for (size_t I = 0, E = Tries.size(); I != E; ++I) {
      const WinEHTryBlockMapEntry &TBME = FuncInfo.TryBlockMap[Tries[I]];

      MCSymbol *HandlerMapXData = nullptr;
      if (!TBME.HandlerArray.empty())
        HandlerMapXData = Asm->OutContext.getOrCreateSymbol(
            Twine("$handlerMap$").concat(Twine(I)).concat("$").concat(Suffix));
      HandlerMaps.push_back(HandlerMapXData);

      // TBMEs should form intervals.
      assert(0 <= TBME.TryLow && "bad trymap interval");
      assert(TBME.TryLow <= TBME.TryHigh && "bad trymap interval");
      assert(TBME.TryHigh < TBME.CatchHigh && "bad trymap interval");
      assert(TBME.CatchHigh < int(FuncInfo.CxxUnwindMap.size()) &&
             "bad trymap interval");

      AddComment("TryLow");
      OS.emitInt32(TBME.TryLow);

      AddComment("TryHigh");
      OS.emitInt32(TBME.TryHigh);

      if (IsMIPSEH) {
        // NT4 MIPS checks the try blocks from the first one whose states
        // hold the current state through index CatchHigh, so CatchHigh is the
        // index of the outermost try block of this FuncInfo that encloses
        // this one.
        size_t Outermost = I;
        for (size_t J = I + 1; J != E; ++J) {
          const WinEHTryBlockMapEntry &Outer = FuncInfo.TryBlockMap[Tries[J]];
          if (Outer.TryLow <= TBME.TryLow && TBME.CatchHigh <= Outer.TryHigh)
            Outermost = J;
        }
        AddComment("CatchHigh");
        OS.emitInt32(Outermost);
      } else if (!IsAlphaEH) {
        AddComment("CatchHigh");
        OS.emitInt32(TBME.CatchHigh);
      }

      AddComment("NumCatches");
      OS.emitInt32(TBME.HandlerArray.size());

      AddComment("HandlerArray");
      OS.emitValue(create32bitRef(HandlerMapXData), 4);
    }

    const bool IsARM32EH = Asm->TM.getTargetTriple().isARM() ||
                           Asm->TM.getTargetTriple().isThumb();
    // All funclets use the same parent frame offset currently.
    unsigned ParentFrameOffset = 0;
    if (shouldEmitPersonality && usesNTUW(*Asm)) {
      // Where a catch funclet saves the establisher frame it was called with,
      // from its own establisher frame: just below it on MIPS (whose
      // establisher can lie below the CFA), or in a fixed slot.
      if (Asm->TM.getTargetTriple().isMIPS())
        ParentFrameOffset = static_cast<unsigned>(-4);
      else if (FuncInfo.FuncletParentFrameIdx !=
               std::numeric_limits<int>::max())
        ParentFrameOffset = static_cast<unsigned>(
            MF->getFrameInfo().getObjectOffset(FuncInfo.FuncletParentFrameIdx));
    } else if (shouldEmitPersonality && !IsLegacyRISCEH && !IsARM32EH &&
               !usesIA64WindowsEH(*Asm)) {
      const TargetFrameLowering *TFI = MF->getSubtarget().getFrameLowering();
      ParentFrameOffset = TFI->getWinEHParentFrameOffset(*MF);
    }

    for (size_t I = 0, E = Tries.size(); I != E; ++I) {
      const WinEHTryBlockMapEntry &TBME = FuncInfo.TryBlockMap[Tries[I]];
      MCSymbol *HandlerMapXData = HandlerMaps[I];
      if (!HandlerMapXData)
        continue;
      // HandlerType {
      //   int32_t         Adjectives;
      //   TypeDescriptor *Type;
      //   int32_t         CatchObjOffset;
      //   void          (*Handler)();
      //   int32_t         ParentFrameOffset; // x64 and AArch64 only
      // };
      OS.emitLabel(HandlerMapXData);
      for (const WinEHHandlerType &HT : TBME.HandlerArray) {
        // Get the frame escape label with the offset of the catch object. If
        // the index is INT_MAX, then there is no catch object, and we should
        // emit an offset of zero, indicating that no copy will occur.
        const MCExpr *FrameAllocOffsetRef = nullptr;
        if (HT.CatchObj.FrameIndex != INT_MAX) {
          int Offset = getFrameIndexOffset(HT.CatchObj.FrameIndex, FuncInfo);
          assert(Offset != 0 && "Illegal offset for catch object!");
          FrameAllocOffsetRef = MCConstantExpr::create(Offset, Asm->OutContext);
        } else {
          FrameAllocOffsetRef = MCConstantExpr::create(0, Asm->OutContext);
        }

        MCSymbol *HandlerSym = getMCSymbolForMBB(
            Asm, dyn_cast_if_present<MachineBasicBlock *>(HT.Handler));

        AddComment("Adjectives");
        OS.emitInt32(HT.Adjectives);

        AddComment("Type");
        OS.emitValue(create32bitRef(HT.TypeDescriptor), 4);

        AddComment("CatchObjOffset");
        OS.emitValue(FrameAllocOffsetRef, 4);

        if (IsMIPSEH) {
          AddComment("FrameNestLevel");
          OS.emitInt32(getMIPSFrameNestLevel(TBME.Owner));
        }

        AddComment("Handler");
        OS.emitValue(create32bitRef(HandlerSym), 4);

        if (!IsLegacyRISCEH && !IsARM32EH && !usesIA64WindowsEH(*Asm) &&
            shouldEmitPersonality) {
          AddComment("ParentFrameOffset");
          OS.emitInt32(ParentFrameOffset);
        }
      }
    }
  };

  auto EmitLegacyCatchInfo = [&](const LegacyCatchFuncInfo &CatchInfo) {
    OS.emitValueToAlignment(Align(4));
    OS.emitLabel(CatchInfo.FuncInfoXData);
    AddComment("MagicNumber");
    OS.emitInt32(0x19930520);
    AddComment("MaxState");
    OS.emitInt32(FuncInfo.CxxUnwindMap.size());
    AddComment("UnwindMap");
    OS.emitValue(
        create32bitRef(UnwindMapXData ? CatchInfo.UnwindMapXData : nullptr), 4);
    const SmallVector<unsigned, 4> Tries = TriesOwnedBy(CatchInfo.Pad);
    AddComment("NumTryBlocks");
    OS.emitInt32(Tries.size());
    AddComment("TryBlockMap");
    OS.emitValue(
        create32bitRef(Tries.empty() ? nullptr : CatchInfo.TryBlockMapXData),
        4);
    AddComment("IPMapEntries");
    OS.emitInt32(CatchInfo.IPToStateTable.size());
    AddComment("IPToStateXData");
    OS.emitValue(create32bitRef(CatchInfo.IPToStateXData), 4);
    // The unwind-help bytes and the state numbers are the parent's; the
    // runtime finds the parent's establisher frame through FrameNestLevel.
    AddComment("UnwindHelp");
    OS.emitInt32(UnwindHelpOffset);
    AddComment("TryBlockIndex");
    OS.emitInt32(CatchInfo.TryBlockIndex);
    AddComment("FrameNestLevel");
    OS.emitInt32(CatchInfo.FrameNestLevel);

    OS.emitLabel(CatchInfo.IPToStateXData);
    for (const auto &IPStatePair : CatchInfo.IPToStateTable) {
      AddComment("IP");
      OS.emitValue(IPStatePair.first, 4);
      AddComment("ToState");
      OS.emitInt32(IPStatePair.second);
    }

    // The runtime unwinds a catch funclet's frame along this map to
    // EH_EMPTY_STATE, calling each action with the funclet's establisher
    // frame. States outside the funclet belong to the parent's frame and are
    // unwound with it, so the funclet's base state leads to EH_EMPTY_STATE.
    if (UnwindMapXData) {
      OS.emitLabel(CatchInfo.UnwindMapXData);
      for (const auto &[State, UME] : enumerate(FuncInfo.CxxUnwindMap)) {
        MCSymbol *CleanupSym = getMCSymbolForMBB(
            Asm, dyn_cast_if_present<MachineBasicBlock *>(UME.Cleanup));
        AddComment("ToState");
        OS.emitInt32(int(State) == CatchInfo.BaseState ? -1 : UME.ToState);
        AddComment("Action");
        OS.emitValue(create32bitRef(CleanupSym), 4);
      }
    }

    if (!Tries.empty())
      EmitTryBlockMap(Tries, CatchInfo.TryBlockMapXData,
                      CatchInfo.FuncInfoXData->getName().drop_front(
                          StringRef("$cppxdata$").size()));
  };

  if (LegacyCatchEntry) {
    assert(IsMIPSEH && "catch-specific FuncInfo requires MIPS Windows EH");
    auto CatchInfo = llvm::find_if(LegacyCatchInfos, [&](const auto &Info) {
      return Info.Entry == LegacyCatchEntry;
    });
    assert(CatchInfo != LegacyCatchInfos.end() &&
           "missing legacy RISC catch FuncInfo");
    EmitLegacyCatchInfo(*CatchInfo);
    return;
  }

  // FuncInfo {
  //   uint32_t           MagicNumber
  //   int32_t            MaxState;
  //   UnwindMapEntry    *UnwindMap;
  //   uint32_t           NumTryBlocks;
  //   TryBlockMapEntry  *TryBlockMap;
  //   int32_t            EHContextDelta; // Alpha only
  //   uint32_t           IPMapEntries; // always 0 for x86 and Alpha
  //   IPToStateMapEntry *IPToStateMap; // always 0 for x86
  //   uint32_t           UnwindHelp;   // non-x86 only
  //   ESTypeList        *ESTypeList;
  //   int32_t            EHFlags;
  // }
  // EHFlags & 1 -> Synchronous exceptions only, no async exceptions.
  // EHFlags & 2 -> ???
  // EHFlags & 4 -> The function is noexcept(true), unwinding can't continue.
  OS.emitValueToAlignment(Align(4));
  OS.emitLabel(FuncInfoXData);

  AddComment("MagicNumber");
  OS.emitInt32(IsLegacyRISCEH ? 0x19930520 : 0x19930522);

  AddComment("MaxState");
  OS.emitInt32(FuncInfo.CxxUnwindMap.size());

  AddComment("UnwindMap");
  OS.emitValue(create32bitRef(UnwindMapXData), 4);

  AddComment("NumTryBlocks");
  OS.emitInt32(ParentTries.size());

  AddComment("TryBlockMap");
  OS.emitValue(create32bitRef(TryBlockMapXData), 4);

  if (IsAlphaEH) {
    // Offset of the { ULONG State; PVOID Rfp; } record from the establisher
    // frame. See AlphaWinEHState.
    int EHContextDelta = 0;
    if (FuncInfo.EHRegNodeFrameIndex != std::numeric_limits<int>::max())
      EHContextDelta =
          MF->getFrameInfo().getObjectOffset(FuncInfo.EHRegNodeFrameIndex);
    assert((EHContextDelta != 0 || FuncInfo.CxxUnwindMap.empty()) &&
           "Alpha C++ EH states without an EH context record");
    AddComment("EHContextDelta");
    OS.emitInt32(EHContextDelta);
  }

  AddComment("IPMapEntries");
  OS.emitInt32(IPToStateTable.size());

  AddComment("IPToStateXData");
  OS.emitValue(create32bitRef(IPToStateXData), 4);

  if (!IsLegacyRISCEH &&
      FuncInfo.UnwindHelpFrameIdx != std::numeric_limits<int>::max() &&
      MF->usesWindowsUnwindInfo()) {
    AddComment("UnwindHelp");
    OS.emitInt32(UnwindHelpOffset);
  }

  if (IsMIPSEH) {
    AddComment("UnwindHelp");
    OS.emitInt32(UnwindHelpOffset);
    AddComment("TryBlockIndex");
    OS.emitInt32(-1);
    AddComment("FrameNestLevel");
    OS.emitInt32(1);
  } else if (!IsPPCEH && !IsAlphaEH) {
    AddComment("ESTypeList");
    OS.emitInt32(0);

    AddComment("EHFlags");
    int EHFlags = MMI->getModule()->getModuleFlag("eh-asynch") ? 0 : 1;
    if (F.hasFnAttribute(MSVCXXEH4NoexceptAttr))
      EHFlags |= 4;
    OS.emitInt32(EHFlags);
  }

  // UnwindMapEntry {
  //   int32_t ToState;
  //   void  (*Action)();
  // };
  if (UnwindMapXData) {
    OS.emitLabel(UnwindMapXData);
    for (const CxxUnwindMapEntry &UME : FuncInfo.CxxUnwindMap) {
      MCSymbol *CleanupSym = getMCSymbolForMBB(
          Asm, dyn_cast_if_present<MachineBasicBlock *>(UME.Cleanup));
      AddComment("ToState");
      OS.emitInt32(UME.ToState);

      AddComment("Action");
      OS.emitValue(create32bitRef(CleanupSym), 4);
    }
  }

  if (TryBlockMapXData)
    EmitTryBlockMap(ParentTries, TryBlockMapXData, FuncLinkageName);

  // IPToStateMapEntry {
  //   void   *IP;
  //   int32_t State;
  // };
  if (IPToStateXData) {
    OS.emitLabel(IPToStateXData);
    for (auto &IPStatePair : IPToStateTable) {
      AddComment("IP");
      OS.emitValue(IPStatePair.first, 4);
      AddComment("ToState");
      OS.emitInt32(IPStatePair.second);
    }
  }
}

void WinException::computeIP2StateTable(
    const MachineFunction *MF, const WinEHFuncInfo &FuncInfo,
    SmallVectorImpl<std::pair<const MCExpr *, int>> &IPToStateTable) {

  for (MachineFunction::const_iterator FuncletStart = MF->begin(),
                                       FuncletEnd = MF->begin(),
                                       End = MF->end();
       FuncletStart != End; FuncletStart = FuncletEnd) {
    // Find the end of the funclet
    while (++FuncletEnd != End) {
      if (FuncletEnd->isEHFuncletEntry()) {
        break;
      }
    }

    // Don't emit ip2state entries for cleanup funclets. Any interesting
    // exceptional actions in cleanups must be handled in a separate IR
    // function.
    if (FuncletStart->isCleanupFuncletEntry())
      continue;

    MCSymbol *StartLabel;
    int BaseState;
    if (FuncletStart == MF->begin()) {
      BaseState = NullState;
      StartLabel = Asm->getFunctionBegin();
    } else {
      auto *FuncletPad = cast<FuncletPadInst>(
          FuncletStart->getBasicBlock()->getFirstNonPHIIt());
      assert(FuncInfo.FuncletBaseStateMap.count(FuncletPad) != 0);
      BaseState = FuncInfo.FuncletBaseStateMap.find(FuncletPad)->second;
      StartLabel = getMCSymbolForMBB(Asm, &*FuncletStart);
    }
    assert(StartLabel && "need local function start label");
    IPToStateTable.push_back(
        std::make_pair(create32bitRef(StartLabel), BaseState));

    for (const auto &StateChange : InvokeStateChangeIterator::range(
             FuncInfo, FuncletStart, FuncletEnd, BaseState)) {
      // Compute the label to report as the start of this entry; use the EH
      // start label for the invoke if we have one, otherwise (this is a call
      // which may unwind to our caller and does not have an EH start label, so)
      // use the previous end label.
      const MCSymbol *ChangeLabel = StateChange.NewStartLabel;
      if (!ChangeLabel)
        ChangeLabel = StateChange.PreviousEndLabel;
      // Emit an entry indicating that PCs after 'Label' have this EH state.
      const MCExpr *LabelExpression = getLabel(ChangeLabel);
      IPToStateTable.push_back(
          std::make_pair(LabelExpression, StateChange.NewState));
      // FIXME: assert that NewState is between CatchLow and CatchHigh.
    }
  }
}

void WinException::emitEHRegistrationOffsetLabel(const WinEHFuncInfo &FuncInfo,
                                                 StringRef FLinkageName) {
  // Outlined helpers called by the EH runtime need to know the offset of the EH
  // registration in order to recover the parent frame pointer. Now that we know
  // we've code generated the parent, we can emit the label assignment that
  // those helpers use to get the offset of the registration node.

  // Compute the parent frame offset. The EHRegNodeFrameIndex will be invalid if
  // after optimization all the invokes were eliminated. We still need to emit
  // the parent frame offset label, but it should be garbage and should never be
  // used.
  int64_t Offset = 0;
  int FI = FuncInfo.EHRegNodeFrameIndex;
  if (FI != INT_MAX) {
    const TargetFrameLowering *TFI = Asm->MF->getSubtarget().getFrameLowering();
    Offset = TFI->getNonLocalFrameIndexReference(*Asm->MF, FI).getFixed();
  }

  MCContext &Ctx = Asm->OutContext;
  MCSymbol *ParentFrameOffset =
      Ctx.getOrCreateParentFrameOffsetSymbol(FLinkageName);
  Asm->OutStreamer->emitAssignment(ParentFrameOffset,
                                   MCConstantExpr::create(Offset, Ctx));
}

/// Emit the language-specific data that _except_handler3 and 4 expect. This is
/// functionally equivalent to the __C_specific_handler table, except it is
/// indexed by state number instead of IP.
void WinException::emitExceptHandlerTable(const MachineFunction *MF) {
  MCStreamer &OS = *Asm->OutStreamer;
  const Function &F = MF->getFunction();
  StringRef FLinkageName = GlobalValue::dropLLVMManglingEscape(F.getName());

  bool VerboseAsm = OS.isVerboseAsm();
  auto AddComment = [&](const Twine &Comment) {
    if (VerboseAsm)
      OS.AddComment(Comment);
  };

  const WinEHFuncInfo &FuncInfo = *MF->getWinEHFuncInfo();
  emitEHRegistrationOffsetLabel(FuncInfo, FLinkageName);

  // Emit the __ehtable label that we use for llvm.x86.seh.lsda.
  MCSymbol *LSDALabel = Asm->OutContext.getOrCreateLSDASymbol(FLinkageName);
  OS.emitValueToAlignment(Align(4));
  OS.emitLabel(LSDALabel);

  const auto *Per = cast<Function>(F.getPersonalityFn()->stripPointerCasts());
  StringRef PerName = Per->getName();
  int BaseState = -1;
  if (PerName == "_except_handler4") {
    // The LSDA for _except_handler4 starts with this struct, followed by the
    // scope table:
    //
    // struct EH4ScopeTable {
    //   int32_t GSCookieOffset;
    //   int32_t GSCookieXOROffset;
    //   int32_t EHCookieOffset;
    //   int32_t EHCookieXOROffset;
    //   ScopeTableEntry ScopeRecord[];
    // };
    //
    // Offsets are %ebp relative.
    //
    // The GS cookie is present only if the function needs stack protection.
    // GSCookieOffset = -2 means that GS cookie is not used.
    //
    // The EH cookie is always present.
    //
    // Check is done the following way:
    //    (ebp+CookieXOROffset) ^ [ebp+CookieOffset] == _security_cookie

    // Retrieve the Guard Stack slot.
    int GSCookieOffset = -2;
    const MachineFrameInfo &MFI = MF->getFrameInfo();
    if (MFI.hasStackProtectorIndex()) {
      Register UnusedReg;
      const TargetFrameLowering *TFI = MF->getSubtarget().getFrameLowering();
      int SSPIdx = MFI.getStackProtectorIndex();
      GSCookieOffset =
          TFI->getFrameIndexReference(*MF, SSPIdx, UnusedReg).getFixed();
    }

    // Retrieve the EH Guard slot.
    // TODO(etienneb): Get rid of this value and change it for and assertion.
    int EHCookieOffset = 9999;
    if (FuncInfo.EHGuardFrameIndex != INT_MAX) {
      Register UnusedReg;
      const TargetFrameLowering *TFI = MF->getSubtarget().getFrameLowering();
      int EHGuardIdx = FuncInfo.EHGuardFrameIndex;
      EHCookieOffset =
          TFI->getFrameIndexReference(*MF, EHGuardIdx, UnusedReg).getFixed();
    }

    AddComment("GSCookieOffset");
    OS.emitInt32(GSCookieOffset);
    AddComment("GSCookieXOROffset");
    OS.emitInt32(0);
    AddComment("EHCookieOffset");
    OS.emitInt32(EHCookieOffset);
    AddComment("EHCookieXOROffset");
    OS.emitInt32(0);
    BaseState = -2;
  }

  assert(!FuncInfo.SEHUnwindMap.empty());
  for (const SEHUnwindMapEntry &UME : FuncInfo.SEHUnwindMap) {
    auto *Handler = cast<MachineBasicBlock *>(UME.Handler);
    const MCSymbol *ExceptOrFinally =
        UME.IsFinally ? getMCSymbolForMBB(Asm, Handler) : Handler->getSymbol();
    // -1 is usually the base state for "unwind to caller", but for
    // _except_handler4 it's -2. Do that replacement here if necessary.
    int ToState = UME.ToState == -1 ? BaseState : UME.ToState;
    AddComment("ToState");
    OS.emitInt32(ToState);
    AddComment(UME.IsFinally ? "Null" : "FilterFunction");
    OS.emitValue(create32bitRef(UME.Filter), 4);
    AddComment(UME.IsFinally ? "FinallyFunclet" : "ExceptionHandler");
    OS.emitValue(create32bitRef(ExceptOrFinally), 4);
  }
}

static int getTryRank(const WinEHFuncInfo &FuncInfo, int State) {
  int Rank = 0;
  while (State != -1) {
    ++Rank;
    State = FuncInfo.ClrEHUnwindMap[State].TryParentState;
  }
  return Rank;
}

static int getTryAncestor(const WinEHFuncInfo &FuncInfo, int Left, int Right) {
  int LeftRank = getTryRank(FuncInfo, Left);
  int RightRank = getTryRank(FuncInfo, Right);

  while (LeftRank < RightRank) {
    Right = FuncInfo.ClrEHUnwindMap[Right].TryParentState;
    --RightRank;
  }

  while (RightRank < LeftRank) {
    Left = FuncInfo.ClrEHUnwindMap[Left].TryParentState;
    --LeftRank;
  }

  while (Left != Right) {
    Left = FuncInfo.ClrEHUnwindMap[Left].TryParentState;
    Right = FuncInfo.ClrEHUnwindMap[Right].TryParentState;
  }

  return Left;
}

void WinException::emitCLRExceptionTable(const MachineFunction *MF) {
  // CLR EH "states" are really just IDs that identify handlers/funclets;
  // states, handlers, and funclets all have 1:1 mappings between them, and a
  // handler/funclet's "state" is its index in the ClrEHUnwindMap.
  MCStreamer &OS = *Asm->OutStreamer;
  const WinEHFuncInfo &FuncInfo = *MF->getWinEHFuncInfo();
  MCSymbol *FuncBeginSym = Asm->getFunctionBegin();
  MCSymbol *FuncEndSym = Asm->getFunctionEnd();

  // A ClrClause describes a protected region.
  struct ClrClause {
    const MCSymbol *StartLabel; // Start of protected region
    const MCSymbol *EndLabel;   // End of protected region
    int State;          // Index of handler protecting the protected region
    int EnclosingState; // Index of funclet enclosing the protected region
  };
  SmallVector<ClrClause, 8> Clauses;

  // Build a map from handler MBBs to their corresponding states (i.e. their
  // indices in the ClrEHUnwindMap).
  int NumStates = FuncInfo.ClrEHUnwindMap.size();
  assert(NumStates > 0 && "Don't need exception table!");
  DenseMap<const MachineBasicBlock *, int> HandlerStates;
  for (int State = 0; State < NumStates; ++State) {
    MachineBasicBlock *HandlerBlock =
        cast<MachineBasicBlock *>(FuncInfo.ClrEHUnwindMap[State].Handler);
    HandlerStates[HandlerBlock] = State;
    // Use this loop through all handlers to verify our assumption (used in
    // the MinEnclosingState computation) that enclosing funclets have lower
    // state numbers than their enclosed funclets.
    assert(FuncInfo.ClrEHUnwindMap[State].HandlerParentState < State &&
           "ill-formed state numbering");
  }
  // Map the main function to the NullState.
  HandlerStates[&MF->front()] = NullState;

  // Write out a sentinel indicating the end of the standard (Windows) xdata
  // and the start of the additional (CLR) info.
  OS.emitInt32(0xffffffff);
  // Write out the number of funclets
  OS.emitInt32(NumStates);

  // Walk the machine blocks/instrs, computing and emitting a few things:
  // 1. Emit a list of the offsets to each handler entry, in lexical order.
  // 2. Compute a map (EndSymbolMap) from each funclet to the symbol at its end.
  // 3. Compute the list of ClrClauses, in the required order (inner before
  //    outer, earlier before later; the order by which a forward scan with
  //    early termination will find the innermost enclosing clause covering
  //    a given address).
  // 4. A map (MinClauseMap) from each handler index to the index of the
  //    outermost funclet/function which contains a try clause targeting the
  //    key handler.  This will be used to determine IsDuplicate-ness when
  //    emitting ClrClauses.  The NullState value is used to indicate that the
  //    top-level function contains a try clause targeting the key handler.
  // HandlerStack is a stack of (PendingStartLabel, PendingState) pairs for
  // try regions we entered before entering the PendingState try but which
  // we haven't yet exited.
  SmallVector<std::pair<const MCSymbol *, int>, 4> HandlerStack;
  // EndSymbolMap and MinClauseMap are maps described above.
  std::unique_ptr<MCSymbol *[]> EndSymbolMap(new MCSymbol *[NumStates]);
  SmallVector<int, 4> MinClauseMap((size_t)NumStates, NumStates);

  // Visit the root function and each funclet.
  for (MachineFunction::const_iterator FuncletStart = MF->begin(),
                                       FuncletEnd = MF->begin(),
                                       End = MF->end();
       FuncletStart != End; FuncletStart = FuncletEnd) {
    int FuncletState = HandlerStates[&*FuncletStart];
    // Find the end of the funclet
    MCSymbol *EndSymbol = FuncEndSym;
    while (++FuncletEnd != End) {
      if (FuncletEnd->isEHFuncletEntry()) {
        EndSymbol = getMCSymbolForMBB(Asm, &*FuncletEnd);
        break;
      }
    }
    // Emit the function/funclet end and, if this is a funclet (and not the
    // root function), record it in the EndSymbolMap.
    OS.emitValue(getOffset(EndSymbol, FuncBeginSym), 4);
    if (FuncletState != NullState) {
      // Record the end of the handler.
      EndSymbolMap[FuncletState] = EndSymbol;
    }

    // Walk the state changes in this function/funclet and compute its clauses.
    // Funclets always start in the null state.
    const MCSymbol *CurrentStartLabel = nullptr;
    int CurrentState = NullState;
    assert(HandlerStack.empty());
    for (const auto &StateChange :
         InvokeStateChangeIterator::range(FuncInfo, FuncletStart, FuncletEnd)) {
      // Close any try regions we're not still under
      int StillPendingState =
          getTryAncestor(FuncInfo, CurrentState, StateChange.NewState);
      while (CurrentState != StillPendingState) {
        assert(CurrentState != NullState &&
               "Failed to find still-pending state!");
        // Close the pending clause
        Clauses.push_back({CurrentStartLabel, StateChange.PreviousEndLabel,
                           CurrentState, FuncletState});
        // Now the next-outer try region is current
        CurrentState = FuncInfo.ClrEHUnwindMap[CurrentState].TryParentState;
        // Pop the new start label from the handler stack if we've exited all
        // inner try regions of the corresponding try region.
        if (HandlerStack.back().second == CurrentState)
          CurrentStartLabel = HandlerStack.pop_back_val().first;
      }

      if (StateChange.NewState != CurrentState) {
        // For each clause we're starting, update the MinClauseMap so we can
        // know which is the topmost funclet containing a clause targeting
        // it.
        for (int EnteredState = StateChange.NewState;
             EnteredState != CurrentState;
             EnteredState =
                 FuncInfo.ClrEHUnwindMap[EnteredState].TryParentState) {
          int &MinEnclosingState = MinClauseMap[EnteredState];
          if (FuncletState < MinEnclosingState)
            MinEnclosingState = FuncletState;
        }
        // Save the previous current start/label on the stack and update to
        // the newly-current start/state.
        HandlerStack.emplace_back(CurrentStartLabel, CurrentState);
        CurrentStartLabel = StateChange.NewStartLabel;
        CurrentState = StateChange.NewState;
      }
    }
    assert(HandlerStack.empty());
  }

  // Now emit the clause info, starting with the number of clauses.
  OS.emitInt32(Clauses.size());
  for (ClrClause &Clause : Clauses) {
    // Emit a CORINFO_EH_CLAUSE :
    /*
      struct CORINFO_EH_CLAUSE
      {
          CORINFO_EH_CLAUSE_FLAGS Flags;         // actually a CorExceptionFlag
          DWORD                   TryOffset;
          DWORD                   TryLength;     // actually TryEndOffset
          DWORD                   HandlerOffset;
          DWORD                   HandlerLength; // actually HandlerEndOffset
          union
          {
              DWORD               ClassToken;   // use for catch clauses
              DWORD               FilterOffset; // use for filter clauses
          };
      };

      enum CORINFO_EH_CLAUSE_FLAGS
      {
          CORINFO_EH_CLAUSE_NONE    = 0,
          CORINFO_EH_CLAUSE_FILTER  = 0x0001, // This clause is for a filter
          CORINFO_EH_CLAUSE_FINALLY = 0x0002, // This clause is a finally clause
          CORINFO_EH_CLAUSE_FAULT   = 0x0004, // This clause is a fault clause
      };
      typedef enum CorExceptionFlag
      {
          COR_ILEXCEPTION_CLAUSE_NONE,
          COR_ILEXCEPTION_CLAUSE_FILTER  = 0x0001, // This is a filter clause
          COR_ILEXCEPTION_CLAUSE_FINALLY = 0x0002, // This is a finally clause
          COR_ILEXCEPTION_CLAUSE_FAULT = 0x0004,   // This is a fault clause
          COR_ILEXCEPTION_CLAUSE_DUPLICATED = 0x0008, // duplicated clause. This
                                                      // clause was duplicated
                                                      // to a funclet which was
                                                      // pulled out of line
      } CorExceptionFlag;
    */
    // Add 1 to the start/end of the EH clause; the IP associated with a
    // call when the runtime does its scan is the IP of the next instruction
    // (the one to which control will return after the call), so we need
    // to add 1 to the end of the clause to cover that offset.  We also add
    // 1 to the start of the clause to make sure that the ranges reported
    // for all clauses are disjoint.  Note that we'll need some additional
    // logic when machine traps are supported, since in that case the IP
    // that the runtime uses is the offset of the faulting instruction
    // itself; if such an instruction immediately follows a call but the
    // two belong to different clauses, we'll need to insert a nop between
    // them so the runtime can distinguish the point to which the call will
    // return from the point at which the fault occurs.

    const MCExpr *ClauseBegin =
        getOffsetPlusOne(Clause.StartLabel, FuncBeginSym);
    const MCExpr *ClauseEnd = getOffsetPlusOne(Clause.EndLabel, FuncBeginSym);

    const ClrEHUnwindMapEntry &Entry = FuncInfo.ClrEHUnwindMap[Clause.State];
    MachineBasicBlock *HandlerBlock = cast<MachineBasicBlock *>(Entry.Handler);
    MCSymbol *BeginSym = getMCSymbolForMBB(Asm, HandlerBlock);
    const MCExpr *HandlerBegin = getOffset(BeginSym, FuncBeginSym);
    MCSymbol *EndSym = EndSymbolMap[Clause.State];
    const MCExpr *HandlerEnd = getOffset(EndSym, FuncBeginSym);

    uint32_t Flags = 0;
    switch (Entry.HandlerType) {
    case ClrHandlerType::Catch:
      // Leaving bits 0-2 clear indicates catch.
      break;
    case ClrHandlerType::Filter:
      Flags |= 1;
      break;
    case ClrHandlerType::Finally:
      Flags |= 2;
      break;
    case ClrHandlerType::Fault:
      Flags |= 4;
      break;
    }
    if (Clause.EnclosingState != MinClauseMap[Clause.State]) {
      // This is a "duplicate" clause; the handler needs to be entered from a
      // frame above the one holding the invoke.
      assert(Clause.EnclosingState > MinClauseMap[Clause.State]);
      Flags |= 8;
    }
    OS.emitInt32(Flags);

    // Write the clause start/end
    OS.emitValue(ClauseBegin, 4);
    OS.emitValue(ClauseEnd, 4);

    // Write out the handler start/end
    OS.emitValue(HandlerBegin, 4);
    OS.emitValue(HandlerEnd, 4);

    // Write out the type token or filter offset
    assert(Entry.HandlerType != ClrHandlerType::Filter && "NYI: filters");
    OS.emitInt32(Entry.TypeToken);
  }
}
