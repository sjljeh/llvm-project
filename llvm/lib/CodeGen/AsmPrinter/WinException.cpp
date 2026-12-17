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
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallString.h"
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

static bool usesAlpha32WindowsEH(const AsmPrinter &Asm) {
  return Asm.MAI.getWinEHEncodingType() == WinEH::EncodingType::Alpha;
}

static bool usesAlpha64WindowsEH(const AsmPrinter &Asm) {
  return Asm.MAI.getWinEHEncodingType() == WinEH::EncodingType::Alpha64;
}

static bool usesAlphaWindowsEH(const AsmPrinter &Asm) {
  return usesAlpha32WindowsEH(Asm) || usesAlpha64WindowsEH(Asm);
}

static bool usesIA64WindowsEH(const AsmPrinter &Asm) {
  return Asm.MAI.getWinEHEncodingType() == WinEH::EncodingType::IA64;
}

static bool usesAbsolutePointerWinEH(const AsmPrinter &Asm) {
  return Asm.TM.getTargetTriple().getArch() == Triple::x86 ||
         usesMIPSWindowsEH(Asm) || usesPPCWindowsEH(Asm) ||
         usesAlphaWindowsEH(Asm);
}

WinException::WinException(AsmPrinter *A) : EHStreamer(A) {
  // Modern Windows architectures use 32-bit image-relative relocations in EH
  // tables; 32-bit x86 and legacy Windows NT MIPS, PowerPC, and Alpha64 use
  // absolute virtual addresses.
  useImageRel32 = !usesAbsolutePointerWinEH(*A);
  isAArch64 = Asm->TM.getTargetTriple().isAArch64();
  isRISCV64 = Asm->TM.getTargetTriple().isRISCV64();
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

  if (CatchAllFilterSym) {
    // Windows NT MIPS and PowerPC __C_specific_handler unconditionally call
    // ScopeRecord.HandlerAddress without checking for literal 1
    // (EXCEPTION_EXECUTE_HANDLER). Emit a leaf filter returning 1.
    OS.switchSection(Asm->OutContext.getObjectFileInfo()->getTextSection());
    OS.emitValueToAlignment(Align(4));
    OS.emitLabel(CatchAllFilterSym);
    if (usesMIPSWindowsEH(*Asm)) {
      if (OS.isVerboseAsm())
        OS.AddComment("jr $ra");
      OS.emitInt32(0x03e00008);
      if (OS.isVerboseAsm())
        OS.AddComment("addiu $v0, $zero, 1");
      OS.emitInt32(0x24020001);
    } else if (usesPPCWindowsEH(*Asm)) {
      if (OS.isVerboseAsm())
        OS.AddComment("li 3, 1");
      OS.emitInt32(0x38600001);
      if (OS.isVerboseAsm())
        OS.AddComment("blr");
      OS.emitInt32(0x4e800020);
    } else if (usesAlphaWindowsEH(*Asm)) {
      if (OS.isVerboseAsm())
        OS.AddComment("lda $0, 1($31)");
      OS.emitInt32(0x201f0001);
      if (OS.isVerboseAsm())
        OS.AddComment("ret $31, ($26), 1");
      OS.emitInt32(0x6bfa8001);
    }
    CatchAllFilterSym = nullptr;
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

/// Return the /GS cookie slot offset for a Win64 x86-64 function (relative to
/// the establisher frame, or to the realigned stack base when GS_HAS_ALIGN is
/// set) when its unwind handler can validate the cookie.
std::optional<int>
WinException::getWin64X86GSCookieOffset(const MachineFunction &MF) {
  if (MF.getSubtarget().getRegisterInfo()->hasStackRealignment(MF)) {
    uint64_t Alignment = getWin64X86StackAlignment(MF).value();
    // __GSHandlerCheckCommon negates Alignment as a 32-bit int and
    // sign-extends it to a 64-bit mask, requiring a power of 2 <= 2^30.
    if (Alignment == 0 || Alignment > 0x40000000ULL)
      return std::nullopt;
  }
  const MachineFrameInfo &MFI = MF.getFrameInfo();
  const TargetFrameLowering &TFI = *MF.getSubtarget().getFrameLowering();
  int FI = MFI.getStackProtectorIndex();
  Register UnusedReg;
  StackOffset Off = TFI.getFrameIndexReferencePreferSP(
      MF, FI, UnusedReg, /*IgnoreSPUpdates=*/true);
  if (Off.getScalable() || Off.getFixed() < 0 || !isInt<32>(Off.getFixed()) ||
      (Off.getFixed() & 7) != 0)
    return std::nullopt;
  return static_cast<int>(Off.getFixed());
}

/// Return the /GS cookie slot offset for a Win64 AArch64 / ARM64EC function
/// when its unwind handler can validate the cookie. Realigned frames and SVE
/// frames keep only the epilogue check.
std::optional<int>
WinException::getWin64AArch64GSCookieOffset(const MachineFunction &MF) {
  const Function &F = MF.getFunction();
  if (F.hasPersonalityFn()) {
    EHPersonality Per =
        classifyEHPersonality(F.getPersonalityFn()->stripPointerCasts());
    // Native ARM64 MSVC CRT provides __GSHandlerCheck_EH (FH3) and
    // __GSHandlerCheck_SEH, not __GSHandlerCheck_EH4. ARM64EC additionally
    // provides #__GSHandlerCheck_EH4.
    if (Per == EHPersonality::MSVC_CXX &&
        isMSVCXXFrameHandler4(F.getPersonalityFn()) &&
        !Asm->TM.getTargetTriple().isWindowsArm64EC())
      return std::nullopt;
  }
  if (MF.getSubtarget().getRegisterInfo()->hasStackRealignment(MF))
    return std::nullopt;
  const MachineFrameInfo &MFI = MF.getFrameInfo();
  const TargetFrameLowering &TFI = *MF.getSubtarget().getFrameLowering();
  int FI = MFI.getStackProtectorIndex();
  // Reject SVE frames whose scalable allocations shift fixed offsets from CFA.
  StackOffset Off = TFI.getFrameIndexReferenceFromSP(MF, FI);
  if (Off.getScalable() || !isInt<32>(Off.getFixed()) ||
      (Off.getFixed() & 7) != 0)
    return std::nullopt;
  return static_cast<int>(Off.getFixed());
}

/// Return the /GS cookie slot offset for a Win64 RISC-V64 function when its
/// unwind handler (__GSHandlerCheck, __GSHandlerCheck_SEH, or
/// __GSHandlerCheck_EH4) can validate the cookie.
/// Without stack realignment, the offset is signed and relative to
/// EstablisherFrame (sp_entry / CFA). With stack realignment, GS_HAS_ALIGN is
/// set with AlignedBaseOffset = -StackSize and Alignment = MaxAlign, and the
/// returned offset is relative to the realigned base (BP).
std::optional<int>
WinException::getWin64RISCV64GSCookieOffset(const MachineFunction &MF) {
  const MachineFrameInfo &MFI = MF.getFrameInfo();
  for (int I = MFI.getObjectIndexBegin(), E = MFI.getObjectIndexEnd(); I != E;
       ++I) {
    if (MFI.getStackID(I) == TargetStackID::ScalableVector)
      return std::nullopt;
  }
  int FI = MFI.getStackProtectorIndex();
  if (MFI.getStackID(FI) != TargetStackID::Default)
    return std::nullopt;
  if (MF.getSubtarget().getRegisterInfo()->hasStackRealignment(MF)) {
    uint64_t Alignment = MFI.getMaxAlign().value();
    if (Alignment == 0 || Alignment > 0x40000000ULL)
      return std::nullopt;
    int64_t AlignedBaseOff = -static_cast<int64_t>(MFI.getStackSize());
    if (!isInt<32>(AlignedBaseOff))
      return std::nullopt;
    int64_t Off = MFI.getObjectOffset(FI) +
                  static_cast<int64_t>(MFI.getStackSize());
    if (Off < 0 || !isInt<32>(Off) || (Off & 7) != 0)
      return std::nullopt;
    return static_cast<int>(Off);
  }
  int64_t Off = MFI.getObjectOffset(FI);
  if (!isInt<32>(Off) || (Off & 7) != 0)
    return std::nullopt;
  return static_cast<int>(Off);
}

/// Return the /GS cookie slot offset for a Windows ARM32 (Thumb-2) function.
/// Windows ARM32 establishes frames at incoming SP (SP_entry), so the cookie
/// offset is the signed 4-byte-aligned SP_entry-relative object offset.
/// Realigned frames keep only the epilogue check (ARM32 __GSHandlerCheckCommon
/// has no GS_HAS_ALIGN support).
std::optional<int>
WinException::getWin64ARMGSCookieOffset(const MachineFunction &MF) {
  if (MF.getSubtarget().getRegisterInfo()->hasStackRealignment(MF))
    return std::nullopt;
  const MachineFrameInfo &MFI = MF.getFrameInfo();
  int64_t Off = MFI.getObjectOffset(MFI.getStackProtectorIndex());
  if (!isInt<32>(Off) || (Off & 3) != 0)
    return std::nullopt;
  return static_cast<int>(Off);
}

/// Return the /GS cookie slot offset for a Win64 IA-64 function.
/// Windows IA-64 establishes frames at incoming SP (psp), so the cookie offset
/// is the signed 8-byte-aligned psp-relative object offset.
std::optional<int>
WinException::getWin64IA64GSCookieOffset(const MachineFunction &MF) {
  const MachineFrameInfo &MFI = MF.getFrameInfo();
  int64_t Off = MFI.getObjectOffset(MFI.getStackProtectorIndex());
  if (!isInt<32>(Off) || (Off & 7) != 0)
    return std::nullopt;
  return static_cast<int>(Off);
}

/// Return the /GS cookie slot offset from the establisher frame when the
/// function's unwind handler can validate the cookie.
std::optional<int>
WinException::getWin64GSCookieOffset(const MachineFunction &MF) {
  const MachineFrameInfo &MFI = MF.getFrameInfo();
  const Triple &TT = Asm->TM.getTargetTriple();
  const bool IsWin64IA64 = usesIA64WindowsEH(*Asm);
  // Only MSVC and Windows-Itanium CRTs use __security_cookie and provide
  // __GSHandlerCheck*; MinGW uses __stack_chk_guard / __stack_chk_fail.
  if ((!TT.isWindowsMSVCEnvironment() && !TT.isWindowsItaniumEnvironment()) ||
      !MF.usesWindowsUnwindInfo() ||
      (!IsWin64IA64 && (!MF.hasWinCFI() || !MF.needsWinCFI())) ||
      !MFI.hasStackProtectorIndex())
    return std::nullopt;
  const Function &F = MF.getFunction();
  if (F.hasPersonalityFn()) {
    EHPersonality Per =
        classifyEHPersonality(F.getPersonalityFn()->stripPointerCasts());
    if (Per != EHPersonality::MSVC_TableSEH && Per != EHPersonality::MSVC_CXX)
      return std::nullopt;
  }
  if (TT.isX86_64())
    return getWin64X86GSCookieOffset(MF);
  if (TT.isAArch64())
    return getWin64AArch64GSCookieOffset(MF);
  if (TT.isARM() || TT.isThumb())
    return getWin64ARMGSCookieOffset(MF);
  if (TT.isRISCV64())
    return getWin64RISCV64GSCookieOffset(MF);
  if (IsWin64IA64)
    return getWin64IA64GSCookieOffset(MF);
  return std::nullopt;
}

const MCSymbol *WinException::getWin64GSHandlerSymbol(StringRef Name) {
  if (Asm->TM.getTargetTriple().isWindowsArm64EC()) {
    SmallString<32> ECName("#");
    ECName += Name;
    return Asm->OutContext.getOrCreateSymbol(ECName);
  }
  return Asm->OutContext.getOrCreateSymbol(Name);
}

/// Return true if \p F carries the MSVC C++ EH noexcept metadata attribute.
static bool hasMSVCXXNoexceptAttr(const Function &F) {
  return F.hasFnAttribute(MSVCXXNoexceptAttr);
}

/// Return the /GS-checking variant of the function's language handler:
/// __GSHandlerCheck, __GSHandlerCheck_SEH (__C_specific_handler),
/// __GSHandlerCheck_SEH_noexcept (__C_specific_handler_noexcept),
/// __GSHandlerCheck_EH (__CxxFrameHandler3), or
/// __GSHandlerCheck_EH4 (__CxxFrameHandler4).
const MCSymbol *WinException::getWin64GSHandler(const Function &F) {
  StringRef Name = "__GSHandlerCheck";
  if (F.hasPersonalityFn()) {
    EHPersonality Per =
        classifyEHPersonality(F.getPersonalityFn()->stripPointerCasts());
    if (Per == EHPersonality::MSVC_TableSEH)
      Name = isNoexceptSEHPersonality(F.getPersonalityFn())
                 ? "__GSHandlerCheck_SEH_noexcept"
                 : "__GSHandlerCheck_SEH";
    else if (Per == EHPersonality::MSVC_CXX &&
             isMSVCXXFrameHandler4(F.getPersonalityFn()))
      Name = "__GSHandlerCheck_EH4";
    else
      Name = "__GSHandlerCheck_EH";
  }
  return getWin64GSHandlerSymbol(Name);
}

/// Emit Win64 GSHandlerData after the wrapped handler's own data:
/// 4-byte GSUnwindInfo = CookieOffset | Flags, where bits 0..1 carry
/// UNW_FLAG_EHANDLER (0x1) / UNW_FLAG_UHANDLER (0x2) for the wrapped handler
/// (__C_specific_handler / __CxxFrameHandler3 / __CxxFrameHandler4).
/// On Win64 x86-64 realigned frames, bit 2 (GS_HAS_ALIGN = 0x4) is set and
/// followed by int32_t AlignedBaseOffset (0, since LLVM aligns RSP directly
/// from EstablisherFrame) and uint32_t Alignment.
void WinException::emitWin64GSHandlerData() {
  auto &OS = *Asm->OutStreamer;
  const MachineFunction &MF = *Asm->MF;
  const Triple &TT = Asm->TM.getTargetTriple();
  if (TT.isARM() || TT.isThumb()) {
    // Windows ARM32 __GSHandlerCheckCommon interprets bit 0 of GSUnwindInfo as
    // the SP-mixed cookie flag (matching __security_push_cookie), not x64
    // UNW_FLAG_EHANDLER / UNW_FLAG_UHANDLER. LLVM stores the raw unmixed
    // __security_cookie on ARM32, so emit the signed 4-byte-aligned offset
    // with flags = 0.
    if (OS.isVerboseAsm())
      OS.AddComment("GS handler data (cookie offset)");
    OS.emitInt32(static_cast<uint32_t>(*GSCookieOffset));
    return;
  }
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
          hasMSVCXXNoexceptAttr(F) ||
          llvm::any_of(FuncInfo.TryBlockMap,
                       [](const WinEHTryBlockMapEntry &Entry) {
                         return Entry.Owner == nullptr;
                       });
      GSFlags = (IsExceptionHandler ? 0x1u : 0u) | 0x2u;
    } else if (Per == EHPersonality::MSVC_TableSEH) {
      if (isNoexceptSEHPersonality(F.getPersonalityFn()))
        GSFlags |= 0x1u;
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
  const bool HasWin64RISCV64Align =
      isRISCV64 &&
      MF.getSubtarget().getRegisterInfo()->hasStackRealignment(MF);
  if (HasWin64X86Align || HasWin64RISCV64Align)
    GSFlags |= 0x4u; // GS_HAS_ALIGN

  if (OS.isVerboseAsm())
    OS.AddComment("GS handler data (cookie offset | flags)");
  OS.emitInt32(static_cast<uint32_t>(*GSCookieOffset) | GSFlags);
  if (HasWin64X86Align || HasWin64RISCV64Align) {
    int32_t AlignedBaseOff =
        HasWin64RISCV64Align
            ? -static_cast<int32_t>(MF.getFrameInfo().getStackSize())
            : 0;
    uint32_t StackAlignVal =
        HasWin64RISCV64Align
            ? static_cast<uint32_t>(MF.getFrameInfo().getMaxAlign().value())
            : static_cast<uint32_t>(getWin64X86StackAlignment(MF).value());
    if (OS.isVerboseAsm())
      OS.AddComment("GS aligned base offset");
    OS.emitInt32(AlignedBaseOff);
    if (OS.isVerboseAsm())
      OS.AddComment("GS stack alignment");
    OS.emitInt32(StackAlignVal);
  }
}

void WinException::beginFunction(const MachineFunction *MF) {
  shouldEmitMoves = shouldEmitPersonality = shouldEmitLSDA = false;
  HasExplicitWinCFIRanges = false;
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

  // A noexcept function using MSVC C++ EH metadata enforces termination even
  // when it has no invokes or funclets, so force the personality whenever a
  // potentially throwing call survives (even without uwtable). Call sites
  // inside a noexcept (nounwind) function may carry a call-site nounwind
  // attribute even when the callee can throw, so inspect the callee.
  bool IsCXXNoexcept =
      F.hasPersonalityFn() && hasMSVCXXNoexceptAttr(F) &&
      ((Per == EHPersonality::MSVC_CXX && !isLegacyMSVCCXXPersonality(F)) ||
       (Per == EHPersonality::MSVC_TableSEH &&
        isNoexceptSEHPersonality(PerFn))) &&
      llvm::any_of(F, [](const BasicBlock &BB) {
        return llvm::any_of(BB, [](const Instruction &I) {
          const auto *CB = dyn_cast<CallBase>(&I);
          return CB && mayThrowInMSVCXXNoexcept(*CB);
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
    shouldEmitLSDA =
        hasEHFunclets ||
        ((Per == EHPersonality::MSVC_CXX ||
          (Per == EHPersonality::MSVC_X86SEH &&
           isNoexceptSEHPersonality(PerFn))) &&
         F.hasFnAttribute(MSVCXXNoexceptAttr));
    shouldEmitPersonality = false;
    return;
  }

  GSCookieOffset = getWin64GSCookieOffset(*MF);
  MCSymbol *EntrySym =
      usesIA64WindowsEH(*Asm) ? Asm->getFunctionSymbolForDebug(&F)
                              : Asm->CurrentFnSym;
  beginFunclet(MF->front(), EntrySym);
}

void WinException::markFunctionEnd() {
  if ((isAArch64 || isRISCV64) && CurrentFuncletEntry &&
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

  // endFunclet will emit the necessary .xdata tables for table-based SEH
  // and legacy Windows NT MIPS/PowerPC/Alpha C++ EH.
  // On Windows IA-64, endFunclet emits only the 4-byte DIR32NB pointer to the
  // out-of-line ScopeTable, so endFunction still emits the ScopeTable body.
  if (Per == EHPersonality::MSVC_TableSEH &&
      (MF->hasEHFunclets() || isNoexceptSEHPersonality(F.getPersonalityFn()) ||
       usesMIPSWindowsEH(*Asm) || usesPPCWindowsEH(*Asm) ||
       usesAlphaWindowsEH(*Asm)) &&
      !usesIA64WindowsEH(*Asm))
    return;
  if (Per == EHPersonality::MSVC_CXX && isLegacyMSVCCXXPersonality(F) &&
      (usesMIPSWindowsEH(*Asm) || usesPPCWindowsEH(*Asm) ||
       usesAlphaWindowsEH(*Asm)))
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
        emitWin64GSHandlerData();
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

MCSymbol *
WinException::getCXXFuncInfoSymbol(const MachineBasicBlock &MBB) const {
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
  if (usesAlphaWindowsEH(*Asm) && MBB.isEHFuncletEntry())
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
          (!Owner && F.hasFnAttribute(MSVCXXNoexceptAttr)) ||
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
      PersHandlerSym = getWin64GSHandler(F);

    // Do not emit a .seh_handler directives for cleanup funclets.
    // FIXME: This means cleanup funclets cannot handle exceptions. Given that
    // Clang doesn't produce EH constructs inside cleanup funclets and LLVM's
    // inliner doesn't allow inlining them, this isn't a major problem in
    // practice.
    bool HandlerUnwind = true;
    bool HandlerExcept =
        IsExceptionHandler || (GSCookieOffset && !MBB.isEHFuncletEntry());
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
  } else if (GSCookieOffset && !MBB.isEHFuncletEntry()) {
    // A function with no active EH handler (including one whose EH pads were
    // optimized away) checks its cookie with __GSHandlerCheck while unwound.
    Asm->OutStreamer->emitWinEHHandler(
        getWin64GSHandlerSymbol("__GSHandlerCheck"), true, true);
  }
}

void WinException::endFunclet() {
  if ((isAArch64 || isRISCV64) && CurrentFuncletEntry &&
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
    // emitWinEHHandlerData() closes the code range.
    if (usesIA64WindowsEH(*Asm))
      Asm->OutStreamer->switchSection(CurrentFuncletTextSection);

    if (Per == EHPersonality::MSVC_CXX && isLegacyMSVCCXXPersonality(F) &&
        usesMIPSWindowsEH(*Asm)) {
      if (CurrentFuncletUsesPersonality && MF->getWinEHFuncInfo() &&
          !CurrentFuncletEntry->isCleanupFuncletEntry()) {
        // Emit a closing range label at the end of this function or catch
        // funclet so the $ip2state table can terminate with a sentinel entry.
        Asm->OutStreamer->switchSection(CurrentFuncletTextSection);
        MCSymbol *RangeEndSym =
            Asm->OutContext.createTempSymbol("eh_end", /*AlwaysAddSuffix=*/true);
        Asm->OutStreamer->emitLabel(RangeEndSym);
        // Windows NT MIPS .pdata HandlerData points directly to FuncInfo.
        Asm->OutStreamer->setCurrentWinEHHandlerDataSymbol(
            getCXXFuncInfoSymbol(*CurrentFuncletEntry));
        Asm->OutStreamer->emitWinEHHandlerData();
        emitMIPSCXXFrameHandlerTable(
            MF,
            CurrentFuncletEntry->isEHFuncletEntry() ? CurrentFuncletEntry
                                                    : nullptr,
            RangeEndSym);
      }
    } else if (Per == EHPersonality::MSVC_CXX &&
               isLegacyMSVCCXXPersonality(F) && usesPPCWindowsEH(*Asm)) {
      if (CurrentFuncletUsesPersonality && MF->getWinEHFuncInfo() &&
          !CurrentFuncletEntry->isCleanupFuncletEntry()) {
        // Windows NT PowerPC parent and catch funclets both carry
        // __CxxFrameHandler and the parent's 28-byte FuncInfo in .pdata.
        Asm->OutStreamer->setCurrentWinEHHandlerDataSymbol(
            getCXXFuncInfoSymbol(MF->front()));
        if (!CurrentFuncletEntry->isEHFuncletEntry()) {
          Asm->OutStreamer->emitWinEHHandlerData();
          emitPPCCXXFrameHandlerTable(MF);
        }
      }
    } else if (Per == EHPersonality::MSVC_CXX &&
               isLegacyMSVCCXXPersonality(F) && usesAlphaWindowsEH(*Asm)) {
      if (CurrentFuncletUsesPersonality && MF->getWinEHFuncInfo() &&
          !CurrentFuncletEntry->isEHFuncletEntry()) {
        // Windows Alpha32/Alpha64 .pdata HandlerData points directly to FuncInfo.
        Asm->OutStreamer->setCurrentWinEHHandlerDataSymbol(
            getCXXFuncInfoSymbol(MF->front()));
        Asm->OutStreamer->emitWinEHHandlerData();
        emitAlphaCXXFrameHandlerTable(MF);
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
        emitWin64GSHandlerData();
    } else if (Per == EHPersonality::MSVC_TableSEH &&
               CurrentFuncletUsesPersonality &&
               (MF->hasEHFunclets() ||
                isNoexceptSEHPersonality(F.getPersonalityFn()) ||
                usesIA64WindowsEH(*Asm) ||
                usesMIPSWindowsEH(*Asm) || usesPPCWindowsEH(*Asm) ||
                usesAlphaWindowsEH(*Asm)) &&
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
        emitWin64GSHandlerData();
    } else if (GSCookieOffset && !CurrentFuncletUsesPersonality &&
               !CurrentFuncletEntry->isEHFuncletEntry()) {
      Asm->OutStreamer->emitWinEHHandlerData();
      emitWin64GSHandlerData();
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
  const Triple &TT = Asm->TM.getTargetTriple();
  if (usesMIPSWindowsEH(*Asm))
    // Windows NT MIPS records frame displacements relative to the outermost
    // parent's establisher frame.
    return TFI.getFrameIndexReferenceFromSP(*Asm->MF, FrameIndex).getFixed() +
           TFI.getWinEHParentFrameOffset(*Asm->MF);
  if (usesPPCWindowsEH(*Asm) || usesAlphaWindowsEH(*Asm) ||
      usesIA64WindowsEH(*Asm) || TT.isARM() || TT.isThumb())
    // Windows NT PowerPC, Alpha64, IA-64, and ARM32 establish frames at
    // incoming SP, so CatchObjOffset and UnwindHelp displacements are signed
    // offsets from incoming SP.
    return Asm->MF->getFrameInfo().getObjectOffset(FrameIndex);

  Register UnusedReg;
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
  // Stack of currently open (State, EndLabel) EH ranges, outermost to
  // innermost. Async-EH block ranges can enclose inner synchronous invoke
  // ranges with a different state, so we split the enclosing range on entry
  // and resume it on exit rather than tracking a single scalar end label.
  SmallVector<std::pair<int, const MCSymbol *>, 4> ActiveRanges;
  // True while LastStateChange.NewState corresponds to an unclosed active
  // range; false after its range has closed at CurrentEndLabel.
  bool InOpenRange = false;
  int BaseState;
};

/// Return true if no real instruction appears between \p MBBI and a subsequent
/// EH label in the same block that opens a new range (or, when \p CheckEnd is
/// non-null, closes \p CheckEnd). Used to avoid emitting zero-byte transitions
/// when nested EH labels sit at the exact same PC.
static bool isFollowedImmediatelyByEHLabel(
    MachineBasicBlock::const_iterator MBBI,
    MachineBasicBlock::const_iterator MBBE, const WinEHFuncInfo &EHInfo,
    const MCSymbol *CheckEnd = nullptr) {
  for (auto It = std::next(MBBI); It != MBBE; ++It) {
    if (It->isEHLabel()) {
      const MCSymbol *NextLbl = It->getOperand(0).getMCSymbol();
      if (EHInfo.LabelToStateMap.contains(NextLbl) ||
          (CheckEnd && NextLbl == CheckEnd))
        return true;
      continue;
    }
    if (It->isMetaInstruction())
      continue;
    return false;
  }
  return false;
}

} // end anonymous namespace

InvokeStateChangeIterator &InvokeStateChangeIterator::scan() {
  bool IsNewBlock = false;
  for (; MFI != MFE; ++MFI, IsNewBlock = true) {
    if (IsNewBlock) {
      MBBI = MFI->begin();
      if (ActiveRanges.empty() && LastStateChange.NewState != BaseState &&
          MFI->hasAsyncEHState() && MFI->getAsyncEHState() == BaseState) {
        // This block belongs to BaseState and carries no EH_LABELs of its own.
        // Close out the preceding non-BaseState range at CurrentEndLabel so
        // hardware faults in this block are not erroneously covered by it.
        LastStateChange.PreviousEndLabel = CurrentEndLabel;
        LastStateChange.NewStartLabel = nullptr;
        LastStateChange.NewState = BaseState;
        CurrentEndLabel = nullptr;
        InOpenRange = false;
        return *this;
      }
    }
    for (auto MBBE = MFI->end(); MBBI != MBBE; ++MBBI) {
      const MachineInstr &MI = *MBBI;
      if (ActiveRanges.empty() && LastStateChange.NewState != BaseState &&
          MI.isCall() && !EHStreamer::callToNoUnwindFunction(&MI)) {
        // Indicate a change of state to the null state.  We don't have
        // start/end EH labels handy but the caller won't expect them for
        // null state regions.
        LastStateChange.PreviousEndLabel = CurrentEndLabel;
        LastStateChange.NewStartLabel = nullptr;
        LastStateChange.NewState = BaseState;
        CurrentEndLabel = nullptr;
        InOpenRange = false;
        // Don't re-visit this instr on the next scan
        ++MBBI;
        return *this;
      }

      // All other state changes are at EH labels before/after invokes.
      if (!MI.isEHLabel())
        continue;
      MCSymbol *Label = MI.getOperand(0).getMCSymbol();

      // Check whether this label closes an active EH range (innermost first).
      if (!ActiveRanges.empty()) {
        auto RevIt = llvm::find_if(
            llvm::reverse(ActiveRanges),
            [&](const std::pair<int, const MCSymbol *> &R) {
              return R.second == Label;
            });
        if (RevIt != ActiveRanges.rend()) {
          bool WasTop = (RevIt == ActiveRanges.rbegin());
          ActiveRanges.erase(std::next(RevIt).base());
          if (!WasTop) {
            if (CurrentEndLabel == Label && !ActiveRanges.empty())
              CurrentEndLabel = ActiveRanges.back().second;
            continue;
          }
          if (ActiveRanges.empty()) {
            InOpenRange = false;
            continue;
          }
          int OuterState = ActiveRanges.back().first;
          const MCSymbol *OuterEnd = ActiveRanges.back().second;
          if (OuterState == LastStateChange.NewState) {
            // Still inside an enclosing range of the same state.
            CurrentEndLabel = OuterEnd;
            InOpenRange = true;
            continue;
          }
          // The inner range ended at Label while an enclosing range with a
          // different state remains active. Record the inner end and resume the
          // enclosing state unless another EH label sits at the exact same PC.
          const MCSymbol *PrevEnd = InOpenRange ? Label : CurrentEndLabel;
          InOpenRange = false;
          CurrentEndLabel = PrevEnd;
          if (isFollowedImmediatelyByEHLabel(MBBI, MBBE, EHInfo, OuterEnd))
            continue;
          LastStateChange.PreviousEndLabel = PrevEnd;
          LastStateChange.NewStartLabel = Label;
          LastStateChange.NewState = OuterState;
          CurrentEndLabel = OuterEnd;
          InOpenRange = true;
          ++MBBI;
          return *this;
        }
      }

      auto InvokeMapIter = EHInfo.LabelToStateMap.find(Label);
      // Ignore EH labels that aren't the ones inserted before an invoke
      if (InvokeMapIter == EHInfo.LabelToStateMap.end())
        continue;
      auto &StateAndEnd = InvokeMapIter->second;
      int NewState = StateAndEnd.first;
      const MCSymbol *NewEnd = StateAndEnd.second;
      ActiveRanges.push_back({NewState, NewEnd});

      // If another EH range begins at this exact PC (e.g., an inner invoke
      // immediately inside a block-level async-EH label) or this range closes
      // immediately with zero instructions between its start and end labels,
      // defer reporting so we do not emit a degenerate zero-byte transition.
      if (isFollowedImmediatelyByEHLabel(MBBI, MBBE, EHInfo, NewEnd))
        continue;

      if (NewState == LastStateChange.NewState) {
        // The state isn't actually changing here. Only update CurrentEndLabel
        // when starting a new (non-nested) range; if we are already inside an
        // enclosing range for the same state, keep the outer end label so
        // instructions after an inner invoke remain covered.
        if (!InOpenRange) {
          CurrentEndLabel = NewEnd;
          InOpenRange = true;
        }
        continue;
      }

      // Found a state change to report. If we are splitting an currently open
      // enclosing range, close the preceding state at Label (not the enclosing
      // range's end label) so ranges stay strictly disjoint and ordered.
      LastStateChange.PreviousEndLabel = InOpenRange ? Label : CurrentEndLabel;
      LastStateChange.NewStartLabel = Label;
      LastStateChange.NewState = NewState;
      CurrentEndLabel = NewEnd;
      InOpenRange = true;
      // Don't re-visit this instr on the next scan
      ++MBBI;
      return *this;
    }
  }
  // Iteration hit the end of the block range.
  ActiveRanges.clear();
  InOpenRange = false;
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
  const WinEHFuncInfo *FuncInfo = MF->getWinEHFuncInfo();

  bool VerboseAsm = OS.isVerboseAsm();
  auto AddComment = [&](const Twine &Comment) {
    if (VerboseAsm)
      OS.AddComment(Comment);
  };

  // Emit a label assignment with the SEH frame offset so we can use it for
  // llvm.eh.recoverfp.
  {
    StringRef FLinkageName =
        GlobalValue::dropLLVMManglingEscape(MF->getFunction().getName());
    MCSymbol *ParentFrameOffset =
        Ctx.getOrCreateParentFrameOffsetSymbol(FLinkageName);
    const MCExpr *MCOffset =
        MCConstantExpr::create(FuncInfo ? FuncInfo->SEHSetFrameOffset : 0, Ctx);
    Asm->OutStreamer->emitAssignment(ParentFrameOffset, MCOffset);
  }

  // Use the assembler to compute the number of table entries through label
  // difference and division.
  MCSymbol *TableBegin =
      Ctx.createTempSymbol("lsda_begin", /*AlwaysAddSuffix=*/true);
  MCSymbol *TableEnd =
      Ctx.createTempSymbol("lsda_end", /*AlwaysAddSuffix=*/true);
  const MCExpr *LabelDiff = getOffset(TableEnd, TableBegin);
  const bool IsAlpha64 = usesAlpha64WindowsEH(*Asm);
  const MCExpr *EntrySize = MCConstantExpr::create(IsAlpha64 ? 32 : 16, Ctx);
  const MCExpr *EntryCount = MCBinaryExpr::createDiv(LabelDiff, EntrySize, Ctx);
  AddComment("Number of call sites");
  OS.emitValue(EntryCount, 4);
  if (IsAlpha64) {
    AddComment("Alignment padding");
    OS.emitInt32(0);
  }

  OS.emitLabel(TableBegin);

  // Iterate over all the invoke try ranges. Unlike MSVC, LLVM currently only
  // models exceptions from invokes. LLVM also allows arbitrary reordering of
  // the code, so our tables end up looking a bit different. Rather than
  // trying to match MSVC's tables exactly, we emit a denormalized table.  For
  // each range of invokes in the same state, we emit table entries for all
  // the actions that would be taken in that state. This means our tables are
  // slightly bigger, which is OK.
  if (FuncInfo) {
    const MCSymbol *LastStartLabel = nullptr;
    int LastEHState = -1;
    // Break out before we enter into a finally funclet.
    // FIXME: We need to emit separate EH tables for cleanups.
    MachineFunction::const_iterator End = MF->end();
    MachineFunction::const_iterator Stop = std::next(MF->begin());
    while (Stop != End && !Stop->isEHFuncletEntry())
      ++Stop;
    for (const auto &StateChange :
         InvokeStateChangeIterator::range(*FuncInfo, MF->begin(), Stop)) {
      // Emit all the actions for the state we just transitioned out of
      // if it was not the null state
      if (LastEHState != -1)
        emitSEHActionsForRange(*FuncInfo, LastStartLabel,
                               StateChange.PreviousEndLabel, LastEHState);
      LastStartLabel = StateChange.NewStartLabel;
      LastEHState = StateChange.NewState;
    }
  }

  OS.emitLabel(TableEnd);

  if (Asm->TM.getTargetTriple().isX86_64() || isAArch64 || isRISCV64) {
    StringRef FLinkageName =
        GlobalValue::dropLLVMManglingEscape(MF->getFunction().getName());
    MCSymbol *ParentFrameAlignMask = Ctx.getOrCreateSymbol(
        Asm->MAI.getInternalSymbolPrefix() + FLinkageName +
        "$parent_frame_align_mask");
    Asm->OutStreamer->emitAssignment(
        ParentFrameAlignMask,
        MCConstantExpr::create(FuncInfo ? FuncInfo->SEHFrameAlignMask : -1,
                               Ctx));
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

  const bool IsAlpha64 = usesAlpha64WindowsEH(*Asm);
  const unsigned PtrSize = IsAlpha64 ? 8 : 4;
  const bool NeedsLeafCatchAllFilter =
      usesMIPSWindowsEH(*Asm) || usesPPCWindowsEH(*Asm) ||
      usesAlphaWindowsEH(*Asm);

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
      // For an except, the filter can be 1 (catch-all) or a function
      // label. Legacy Windows NT __C_specific_handler implementations call
      // HandlerAddress unconditionally, so synthesize a leaf filter returning 1.
      MCSymbol *Filter = nullptr;
      if (UME.Filter) {
        // Descriptor-based targets (PowerPC, IA-64) invoke SEH filters at their
        // direct code entry point rather than through a function descriptor.
        Filter = (usesPPCWindowsEH(*Asm) || usesIA64WindowsEH(*Asm))
                     ? Asm->getFunctionSymbolForDebug(UME.Filter)
                     : Asm->getSymbol(UME.Filter);
      } else if (NeedsLeafCatchAllFilter) {
        if (!CatchAllFilterSym)
          CatchAllFilterSym = Ctx.createTempSymbol("seh_catch_all_filter");
        Filter = CatchAllFilterSym;
      }
      // On Windows IA-64, __C_specific_handler switches on
      // (HandlerAddress & 0x7): 7 = EXCEPTION_EXECUTE_HANDLER,
      // 5 = EXCEPTION_CONTINUE_SEARCH, 3 = EXCEPTION_CONTINUE_EXECUTION.
      const int64_t CatchAllSentinel = usesIA64WindowsEH(*Asm) ? 7 : 1;
      FilterOrFinally = Filter
                            ? create32bitRef(Filter)
                            : MCConstantExpr::create(CatchAllSentinel, Ctx);
      ExceptOrNull = create32bitRef(Handler->getSymbol());
    }

    AddComment("LabelStart");
    OS.emitValue(getLabel(BeginLabel), PtrSize);
    AddComment("LabelEnd");
    OS.emitValue(getLabel(EndLabel), PtrSize);
    AddComment(UME.IsFinally ? "FinallyFunclet"
                             : (UME.Filter || NeedsLeafCatchAllFilter)
                                   ? "FilterFunction"
                                   : "CatchAll");
    OS.emitValue(FilterOrFinally, PtrSize);
    AddComment(UME.IsFinally ? "Null" : "ExceptionHandler");
    OS.emitValue(ExceptOrNull, PtrSize);

    assert(UME.ToState < State && "states should decrease");
    State = UME.ToState;
  }
}

void WinException::emitCXXFrameHandler4Table(const MachineFunction *MF) {
  if (Asm->TM.getTargetTriple().getArch() != Triple::x86_64 && !isRISCV64)
    report_fatal_error(
        "__CxxFrameHandler4 is only supported on x86_64 and riscv64");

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

  const bool IsEHa = usesAsynchronousEH(F);
  const bool IsNoExcept = F.hasFnAttribute(MSVCXXNoexceptAttr);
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

    struct IPToStateSegment {
      const MCSymbol *BeginSym;
      SmallVector<std::pair<const MCExpr *, int>, 4> Entries;
    };
    SmallVector<IPToStateSegment, 2> IPToStateSegments;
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
      const MCSymbol *SegBegin = Asm->getFunctionBegin();
      if (FI.Owner) {
        BaseState = FuncInfo.FuncletBaseStateMap.find(FI.Owner)->second;
        SegBegin = getMCSymbolForMBB(Asm, &*FuncletStart);
      }

      MachineFunction::const_iterator SegStart = FuncletStart;
      for (MachineFunction::const_iterator It = FuncletStart; It != FuncletEnd;
           ++It) {
        auto SplitIt = FuncInfo.ChainedSplitSymbols.find(&*It);
        auto NextIt = std::next(It);
        if (SplitIt == FuncInfo.ChainedSplitSymbols.end() &&
            NextIt != FuncletEnd)
          continue;

        IPToStateSegment Segment{SegBegin, {}};
        const MCSymbol *PreviousLabel = SegBegin;
        for (const InvokeStateChange &StateChange :
             InvokeStateChangeIterator::range(FuncInfo, SegStart, NextIt,
                                              BaseState)) {
          const MCSymbol *ChangeLabel = StateChange.NewStartLabel;
          if (!ChangeLabel)
            ChangeLabel = StateChange.PreviousEndLabel;
          assert(ChangeLabel && "FH4 state change has no location");

          int LocalState = NullState;
          if (auto LIt = FI.LocalState.find(StateChange.NewState);
              LIt != FI.LocalState.end())
            LocalState = LIt->second;
          Segment.Entries.emplace_back(getOffset(ChangeLabel, PreviousLabel),
                                       LocalState);
          PreviousLabel = ChangeLabel;
        }
        IPToStateSegments.push_back(std::move(Segment));
        if (SplitIt != FuncInfo.ChainedSplitSymbols.end() &&
            NextIt != FuncletEnd) {
          SegStart = NextIt;
          SegBegin = SplitIt->second;
        }
      }
      break;
    }

    bool IsSeparated = IPToStateSegments.size() > 1;
    uint8_t Header = 0;
    if (FI.Owner)
      Header |= 1 << 0;
    if (IsSeparated)
      Header |= 1 << 1;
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
    if (FI.Owner)
      OS.emitWinEH4IntValue(TFI->getWinEHParentFrameOffset(*MF));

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
          if (isRISCV64)
            assert(ObjectOffset < 0 &&
                   "RISC-V64 FH4 destructor object offset must be below CFA");
          else
            assert(ObjectOffset >= 0 && "negative FH4 destructor object offset");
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
              (IsSeparated ||
               llvm::any_of(
                   HT.Continuations, [&](const MBBOrBasicBlock &Continuation) {
                     const MachineBasicBlock *ContMBB =
                         cast<MachineBasicBlock *>(Continuation);
                     if (ContMBB->getSectionID() != FI.Entry->getSectionID())
                       return true;
                     return MBBLayoutIndex.lookup(ContMBB) <
                            MBBLayoutIndex.lookup(FI.Entry);
                   }));
          unsigned ContinuationCount =
              EncodeContinuations ? HT.Continuations.size() : 0;
          int CatchObjOffset = 0;
          if (HT.CatchObj.FrameIndex != INT_MAX) {
            CatchObjOffset =
                getFrameIndexOffset(HT.CatchObj.FrameIndex, FuncInfo);
            assert(CatchObjOffset != 0 && "illegal FH4 catch object offset");
          }
          if (isRISCV64)
            assert(CatchObjOffset <= 0 &&
                   "RISC-V64 FH4 catch object offset must be below CFA");
          else
            assert(CatchObjOffset >= 0 && "negative FH4 catch object offset");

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
    if (IsSeparated) {
      OS.emitWinEH4IntValue(IPToStateSegments.size());
      SmallVector<MCSymbol *, 4> SegMapSyms;
      for (unsigned I = 0; I != IPToStateSegments.size(); ++I) {
        MCSymbol *SegMapSym = Asm->OutContext.getOrCreateSymbol(
            Twine("$ip2state$") + Twine(I) + "$" + Suffix);
        SegMapSyms.push_back(SegMapSym);
        OS.emitValue(create32bitRef(IPToStateSegments[I].BeginSym), 4);
        OS.emitValue(create32bitRef(SegMapSym), 4);
      }
      for (unsigned I = 0; I != IPToStateSegments.size(); ++I) {
        OS.emitLabel(SegMapSyms[I]);
        OS.emitWinEH4IntValue(IPToStateSegments[I].Entries.size());
        for (const auto &[IP, State] : IPToStateSegments[I].Entries) {
          OS.emitWinEH4Value(IP);
          OS.emitWinEH4IntValue(State + 1);
        }
      }
    } else {
      assert(IPToStateSegments.size() <= 1);
      ArrayRef<std::pair<const MCExpr *, int>> Entries =
          IPToStateSegments.empty()
              ? ArrayRef<std::pair<const MCExpr *, int>>{}
              : ArrayRef<std::pair<const MCExpr *, int>>(
                    IPToStateSegments[0].Entries);
      OS.emitWinEH4IntValue(Entries.size());
      for (const auto &[IP, State] : Entries) {
        OS.emitWinEH4Value(IP);
        OS.emitWinEH4IntValue(State + 1);
      }
    }
  }
}

void WinException::emitCXXFrameHandler3Table(const MachineFunction *MF) {
  const Function &F = MF->getFunction();
  auto &OS = *Asm->OutStreamer;
  const WinEHFuncInfo &FuncInfo = *MF->getWinEHFuncInfo();

  StringRef FuncLinkageName = GlobalValue::dropLLVMManglingEscape(F.getName());

  SmallVector<std::pair<const MCExpr *, int>, 4> IPToStateTable;
  MCSymbol *FuncInfoXData = nullptr;
  if (shouldEmitPersonality) {
    // If we're 64-bit, emit a pointer to the C++ EH data, and build a map from
    // IPs to state numbers.
    FuncInfoXData =
        Asm->OutContext.getOrCreateSymbol(Twine("$cppxdata$", FuncLinkageName));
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
  if (!FuncInfo.TryBlockMap.empty())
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

  // FuncInfo {
  //   uint32_t           MagicNumber
  //   int32_t            MaxState;
  //   UnwindMapEntry    *UnwindMap;
  //   uint32_t           NumTryBlocks;
  //   TryBlockMapEntry  *TryBlockMap;
  //   uint32_t           IPMapEntries; // always 0 for x86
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
  OS.emitInt32(0x19930522);

  AddComment("MaxState");
  OS.emitInt32(FuncInfo.CxxUnwindMap.size());

  AddComment("UnwindMap");
  OS.emitValue(create32bitRef(UnwindMapXData), 4);

  AddComment("NumTryBlocks");
  OS.emitInt32(FuncInfo.TryBlockMap.size());

  AddComment("TryBlockMap");
  OS.emitValue(create32bitRef(TryBlockMapXData), 4);

  AddComment("IPMapEntries");
  OS.emitInt32(IPToStateTable.size());

  AddComment("IPToStateXData");
  OS.emitValue(create32bitRef(IPToStateXData), 4);

  if (usesIA64WindowsEH(*Asm))
    assert(FuncInfo.UnwindHelpFrameIdx != std::numeric_limits<int>::max() &&
           "Windows IA-64 __CxxFrameHandler3 requires 40-byte FuncInfo with "
           "UnwindHelp");
  if (FuncInfo.UnwindHelpFrameIdx != std::numeric_limits<int>::max() &&
      MF->usesWindowsUnwindInfo()) {
    AddComment("UnwindHelp");
    OS.emitInt32(UnwindHelpOffset);
  }

  AddComment("ESTypeList");
  OS.emitInt32(0);

  AddComment("EHFlags");
  int EHFlags = usesAsynchronousEH(F) ? 0 : 1;
  if (F.hasFnAttribute(MSVCXXNoexceptAttr))
    EHFlags |= 4;
  OS.emitInt32(EHFlags);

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

  // TryBlockMap {
  //   int32_t      TryLow;
  //   int32_t      TryHigh;
  //   int32_t      CatchHigh;
  //   int32_t      NumCatches;
  //   HandlerType *HandlerArray;
  // };
  if (TryBlockMapXData) {
    OS.emitLabel(TryBlockMapXData);
    SmallVector<MCSymbol *, 1> HandlerMaps;
    for (size_t I = 0, E = FuncInfo.TryBlockMap.size(); I != E; ++I) {
      const WinEHTryBlockMapEntry &TBME = FuncInfo.TryBlockMap[I];

      MCSymbol *HandlerMapXData = nullptr;
      if (!TBME.HandlerArray.empty())
        HandlerMapXData =
            Asm->OutContext.getOrCreateSymbol(Twine("$handlerMap$")
                                                  .concat(Twine(I))
                                                  .concat("$")
                                                  .concat(FuncLinkageName));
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

      AddComment("CatchHigh");
      OS.emitInt32(TBME.CatchHigh);

      AddComment("NumCatches");
      OS.emitInt32(TBME.HandlerArray.size());

      AddComment("HandlerArray");
      OS.emitValue(create32bitRef(HandlerMapXData), 4);
    }

    const bool IsARM32EH = Asm->TM.getTargetTriple().isARM() ||
                           Asm->TM.getTargetTriple().isThumb();
    const bool IsIA64EH = usesIA64WindowsEH(*Asm);
    // All funclets use the same parent frame offset currently.
    unsigned ParentFrameOffset = 0;
    if (shouldEmitPersonality && !IsARM32EH && !IsIA64EH) {
      const TargetFrameLowering *TFI = MF->getSubtarget().getFrameLowering();
      ParentFrameOffset = TFI->getWinEHParentFrameOffset(*MF);
    }

    for (size_t I = 0, E = FuncInfo.TryBlockMap.size(); I != E; ++I) {
      const WinEHTryBlockMapEntry &TBME = FuncInfo.TryBlockMap[I];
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

        AddComment("Handler");
        OS.emitValue(create32bitRef(HandlerSym), 4);

        if (shouldEmitPersonality && !IsARM32EH && !IsIA64EH) {
          AddComment("ParentFrameOffset");
          OS.emitInt32(ParentFrameOffset);
        }
      }
    }
  }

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

void WinException::emitMIPSCXXFrameHandlerTable(
    const MachineFunction *MF, const MachineBasicBlock *CatchEntry,
    const MCSymbol *RangeEndSym) {
  const Function &F = MF->getFunction();
  auto &OS = *Asm->OutStreamer;
  const WinEHFuncInfo &FuncInfo = *MF->getWinEHFuncInfo();

  auto TriesOwnedBy = [&](const FuncletPadInst *Owner) {
    SmallVector<unsigned, 4> Indices;
    for (size_t I = 0, E = FuncInfo.TryBlockMap.size(); I != E; ++I)
      if (FuncInfo.TryBlockMap[I].Owner == Owner)
        Indices.push_back(I);
    return Indices;
  };

  struct MIPSCatchFuncInfo {
    const MachineBasicBlock *Entry;
    const FuncletPadInst *Pad;
    int TryBlockIndex;
    unsigned FrameNestLevel;
    MCSymbol *FuncInfoXData;
    MCSymbol *IPToStateXData;
    MCSymbol *UnwindMapXData;
    MCSymbol *TryBlockMapXData;
    int BaseState;
    SmallVector<std::pair<const MCExpr *, int>, 4> IPToStateTable;
  };

  SmallVector<MIPSCatchFuncInfo, 2> CatchInfos;
  DenseMap<const FuncletPadInst *, unsigned> OwnerTryCount;
  for (const WinEHTryBlockMapEntry &TryBlock : FuncInfo.TryBlockMap) {
    int LocalIndex = static_cast<int>(OwnerTryCount[TryBlock.Owner]++);
    for (const WinEHHandlerType &HT : TryBlock.HandlerArray) {
      const auto *Entry = dyn_cast_if_present<MachineBasicBlock *>(HT.Handler);
      if (!Entry || llvm::any_of(CatchInfos, [&](const auto &Info) {
            return Info.Entry == Entry;
          }))
        continue;

      MCSymbol *FuncletSym = getMCSymbolForMBB(Asm, Entry);
      CatchInfos.push_back(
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

  for (MIPSCatchFuncInfo &CatchInfo : CatchInfos) {
    for (auto FuncletStart = MF->begin(), End = MF->end(); FuncletStart != End;
         ++FuncletStart) {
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
           InvokeStateChangeIterator::range(FuncInfo, FuncletStart, FuncletEnd,
                                            BaseState->second)) {
        const MCSymbol *ChangeLabel = StateChange.NewStartLabel;
        if (!ChangeLabel)
          ChangeLabel = StateChange.PreviousEndLabel;
        CatchInfo.IPToStateTable.emplace_back(create32bitRef(ChangeLabel),
                                              StateChange.NewState);
      }
      if (CatchInfo.Entry == CatchEntry && RangeEndSym &&
          !CatchInfo.IPToStateTable.empty())
        CatchInfo.IPToStateTable.emplace_back(create32bitRef(RangeEndSym),
                                              NullState);
      break;
    }
  }

  StringRef FuncLinkageName = GlobalValue::dropLLVMManglingEscape(F.getName());
  int UnwindHelpOffset = 0;
  if (FuncInfo.UnwindHelpFrameIdx != std::numeric_limits<int>::max() &&
      MF->usesWindowsUnwindInfo())
    UnwindHelpOffset =
        getFrameIndexOffset(FuncInfo.UnwindHelpFrameIdx, FuncInfo);

  MCSymbol *UnwindMapXData = nullptr;
  if (!FuncInfo.CxxUnwindMap.empty())
    UnwindMapXData = Asm->OutContext.getOrCreateSymbol(
        Twine("$stateUnwindMap$", FuncLinkageName));

  bool VerboseAsm = OS.isVerboseAsm();
  auto AddComment = [&](const Twine &Comment) {
    if (VerboseAsm)
      OS.AddComment(Comment);
  };

  auto EmitTryBlockMap = [&](ArrayRef<unsigned> Tries, MCSymbol *MapSym,
                             StringRef Suffix) {
    OS.emitLabel(MapSym);
    SmallVector<MCSymbol *, 1> HandlerMaps;
    for (size_t I = 0, E = Tries.size(); I != E; ++I) {
      const WinEHTryBlockMapEntry &TBME = FuncInfo.TryBlockMap[Tries[I]];
      MCSymbol *HandlerMapXData = nullptr;
      if (!TBME.HandlerArray.empty())
        HandlerMapXData =
            Asm->OutContext.getOrCreateSymbol(Twine("$handlerMap$")
                                                  .concat(Twine(I))
                                                  .concat("$")
                                                  .concat(Suffix));
      HandlerMaps.push_back(HandlerMapXData);

      assert(0 <= TBME.TryLow && "bad trymap interval");
      assert(TBME.TryLow <= TBME.TryHigh && "bad trymap interval");
      assert(TBME.TryHigh < TBME.CatchHigh && "bad trymap interval");
      assert(TBME.CatchHigh < int(FuncInfo.CxxUnwindMap.size()) &&
             "bad trymap interval");

      AddComment("TryLow");
      OS.emitInt32(TBME.TryLow);
      AddComment("TryHigh");
      OS.emitInt32(TBME.TryHigh);

      // Windows NT MIPS TryBlockMapEntry.CatchHigh is the inclusive index into
      // this FuncInfo's TryBlockMap of the outermost enclosing try block.
      size_t Outermost = I;
      for (size_t J = I + 1; J != E; ++J) {
        const WinEHTryBlockMapEntry &Outer = FuncInfo.TryBlockMap[Tries[J]];
        if (Outer.TryLow <= TBME.TryLow && TBME.CatchHigh <= Outer.TryHigh)
          Outermost = J;
      }
      AddComment("CatchHigh");
      OS.emitInt32(Outermost);

      AddComment("NumCatches");
      OS.emitInt32(TBME.HandlerArray.size());
      AddComment("HandlerArray");
      OS.emitValue(create32bitRef(HandlerMapXData), 4);
    }

    for (size_t I = 0, E = Tries.size(); I != E; ++I) {
      const WinEHTryBlockMapEntry &TBME = FuncInfo.TryBlockMap[Tries[I]];
      MCSymbol *HandlerMapXData = HandlerMaps[I];
      if (!HandlerMapXData)
        continue;
      // MIPS HandlerType (20 bytes):
      //   uint32_t        Adjectives;
      //   TypeDescriptor *Type;
      //   int32_t         CatchObjOffset;
      //   uint32_t        FrameNestLevel;
      //   void          (*Handler)();
      OS.emitLabel(HandlerMapXData);
      for (const WinEHHandlerType &HT : TBME.HandlerArray) {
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
        AddComment("FrameNestLevel");
        OS.emitInt32(getMIPSFrameNestLevel(TBME.Owner));
        AddComment("Handler");
        OS.emitValue(create32bitRef(HandlerSym), 4);
      }
    }
  };

  if (CatchEntry) {
    auto CatchInfo = llvm::find_if(CatchInfos, [&](const auto &Info) {
      return Info.Entry == CatchEntry;
    });
    assert(CatchInfo != CatchInfos.end() && "missing MIPS catch FuncInfo");

    const SmallVector<unsigned, 4> Tries = TriesOwnedBy(CatchInfo->Pad);
    OS.emitValueToAlignment(Align(4));
    OS.emitLabel(CatchInfo->FuncInfoXData);
    AddComment("MagicNumber");
    OS.emitInt32(0x19930520);
    AddComment("MaxState");
    OS.emitInt32(FuncInfo.CxxUnwindMap.size());
    AddComment("UnwindMap");
    OS.emitValue(
        create32bitRef(UnwindMapXData ? CatchInfo->UnwindMapXData : nullptr),
        4);
    AddComment("NumTryBlocks");
    OS.emitInt32(Tries.size());
    AddComment("TryBlockMap");
    OS.emitValue(
        create32bitRef(Tries.empty() ? nullptr : CatchInfo->TryBlockMapXData),
        4);
    AddComment("IPMapEntries");
    OS.emitInt32(CatchInfo->IPToStateTable.size());
    AddComment("IPToStateXData");
    OS.emitValue(create32bitRef(CatchInfo->IPToStateXData), 4);
    AddComment("UnwindHelp");
    OS.emitInt32(UnwindHelpOffset);
    AddComment("TryBlockIndex");
    OS.emitInt32(CatchInfo->TryBlockIndex);
    AddComment("FrameNestLevel");
    OS.emitInt32(CatchInfo->FrameNestLevel);

    OS.emitLabel(CatchInfo->IPToStateXData);
    for (const auto &IPStatePair : CatchInfo->IPToStateTable) {
      AddComment("IP");
      OS.emitValue(IPStatePair.first, 4);
      AddComment("ToState");
      OS.emitInt32(IPStatePair.second);
    }

    if (UnwindMapXData) {
      OS.emitLabel(CatchInfo->UnwindMapXData);
      for (const auto &[State, UME] : enumerate(FuncInfo.CxxUnwindMap)) {
        MCSymbol *CleanupSym = getMCSymbolForMBB(
            Asm, dyn_cast_if_present<MachineBasicBlock *>(UME.Cleanup));
        AddComment("ToState");
        OS.emitInt32(int(State) == CatchInfo->BaseState ? -1 : UME.ToState);
        AddComment("Action");
        OS.emitValue(create32bitRef(CleanupSym), 4);
      }
    }

    if (!Tries.empty())
      EmitTryBlockMap(Tries, CatchInfo->TryBlockMapXData,
                      CatchInfo->FuncInfoXData->getName().drop_front(
                          StringRef("$cppxdata$").size()));
    return;
  }

  // Parent function 40-byte FuncInfo: scope $ip2state strictly to parent
  // blocks (catch funclets emit their own FuncInfo and $ip2state tables) and
  // append a closing sentinel at the parent range end so legacy GetCurrentState
  // (which returns -1 for ControlPc > last.Ip) resolves all parent IPs cleanly.
  SmallVector<std::pair<const MCExpr *, int>, 4> IPToStateTable;
  if (!MF->empty()) {
    auto ParentStart = MF->begin();
    auto ParentEnd = std::next(ParentStart);
    while (ParentEnd != MF->end() && !ParentEnd->isEHFuncletEntry())
      ++ParentEnd;

    MCSymbol *StartLabel = Asm->getFunctionBegin();
    assert(StartLabel && "need local function start label");
    IPToStateTable.emplace_back(create32bitRef(StartLabel), NullState);
    for (const InvokeStateChange &StateChange :
         InvokeStateChangeIterator::range(FuncInfo, ParentStart, ParentEnd,
                                          NullState)) {
      const MCSymbol *ChangeLabel = StateChange.NewStartLabel;
      if (!ChangeLabel)
        ChangeLabel = StateChange.PreviousEndLabel;
      IPToStateTable.emplace_back(create32bitRef(ChangeLabel),
                                  StateChange.NewState);
    }
    if (RangeEndSym)
      IPToStateTable.emplace_back(create32bitRef(RangeEndSym), NullState);
  }

  MCSymbol *FuncInfoXData =
      Asm->OutContext.getOrCreateSymbol(Twine("$cppxdata$", FuncLinkageName));
  const SmallVector<unsigned, 4> ParentTries = TriesOwnedBy(nullptr);
  MCSymbol *TryBlockMapXData =
      ParentTries.empty()
          ? nullptr
          : Asm->OutContext.getOrCreateSymbol(Twine("$tryMap$", FuncLinkageName));
  MCSymbol *IPToStateXData =
      IPToStateTable.empty()
          ? nullptr
          : Asm->OutContext.getOrCreateSymbol(
                Twine("$ip2state$", FuncLinkageName));

  OS.emitValueToAlignment(Align(4));
  OS.emitLabel(FuncInfoXData);
  AddComment("MagicNumber");
  OS.emitInt32(0x19930520);
  AddComment("MaxState");
  OS.emitInt32(FuncInfo.CxxUnwindMap.size());
  AddComment("UnwindMap");
  OS.emitValue(create32bitRef(UnwindMapXData), 4);
  AddComment("NumTryBlocks");
  OS.emitInt32(ParentTries.size());
  AddComment("TryBlockMap");
  OS.emitValue(create32bitRef(TryBlockMapXData), 4);
  AddComment("IPMapEntries");
  OS.emitInt32(IPToStateTable.size());
  AddComment("IPToStateXData");
  OS.emitValue(create32bitRef(IPToStateXData), 4);
  AddComment("UnwindHelp");
  OS.emitInt32(UnwindHelpOffset);
  AddComment("TryBlockIndex");
  OS.emitInt32(-1);
  AddComment("FrameNestLevel");
  OS.emitInt32(1);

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

  if (IPToStateXData) {
    OS.emitLabel(IPToStateXData);
    for (const auto &IPStatePair : IPToStateTable) {
      AddComment("IP");
      OS.emitValue(IPStatePair.first, 4);
      AddComment("ToState");
      OS.emitInt32(IPStatePair.second);
    }
  }
}

void WinException::emitPPCCXXFrameHandlerTable(const MachineFunction *MF) {
  const Function &F = MF->getFunction();
  auto &OS = *Asm->OutStreamer;
  const WinEHFuncInfo &FuncInfo = *MF->getWinEHFuncInfo();
  StringRef FuncLinkageName = GlobalValue::dropLLVMManglingEscape(F.getName());

  SmallVector<std::pair<const MCExpr *, int>, 4> IPToStateTable;
  computeIP2StateTable(MF, FuncInfo, IPToStateTable);

  MCSymbol *FuncInfoXData =
      Asm->OutContext.getOrCreateSymbol(Twine("$cppxdata$", FuncLinkageName));
  MCSymbol *UnwindMapXData =
      FuncInfo.CxxUnwindMap.empty()
          ? nullptr
          : Asm->OutContext.getOrCreateSymbol(
                Twine("$stateUnwindMap$", FuncLinkageName));
  MCSymbol *TryBlockMapXData =
      FuncInfo.TryBlockMap.empty()
          ? nullptr
          : Asm->OutContext.getOrCreateSymbol(Twine("$tryMap$", FuncLinkageName));
  MCSymbol *IPToStateXData =
      IPToStateTable.empty()
          ? nullptr
          : Asm->OutContext.getOrCreateSymbol(
                Twine("$ip2state$", FuncLinkageName));

  bool VerboseAsm = OS.isVerboseAsm();
  auto AddComment = [&](const Twine &Comment) {
    if (VerboseAsm)
      OS.AddComment(Comment);
  };

  // Windows NT PowerPC FuncInfo (28 bytes, 32-bit absolute VAs):
  //   uint32_t           MagicNumber;   // 0x19930520
  //   int32_t            MaxState;
  //   UnwindMapEntry    *UnwindMap;
  //   uint32_t           NumTryBlocks;
  //   TryBlockMapEntry  *TryBlockMap;
  //   uint32_t           IPMapEntries;
  //   IPToStateMapEntry *IPToStateMap;
  OS.emitValueToAlignment(Align(4));
  OS.emitLabel(FuncInfoXData);
  AddComment("MagicNumber");
  OS.emitInt32(0x19930520);
  AddComment("MaxState");
  OS.emitInt32(FuncInfo.CxxUnwindMap.size());
  AddComment("UnwindMap");
  OS.emitValue(create32bitRef(UnwindMapXData), 4);
  AddComment("NumTryBlocks");
  OS.emitInt32(FuncInfo.TryBlockMap.size());
  AddComment("TryBlockMap");
  OS.emitValue(create32bitRef(TryBlockMapXData), 4);
  AddComment("IPMapEntries");
  OS.emitInt32(IPToStateTable.size());
  AddComment("IPToStateXData");
  OS.emitValue(create32bitRef(IPToStateXData), 4);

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

  if (TryBlockMapXData) {
    OS.emitLabel(TryBlockMapXData);
    SmallVector<MCSymbol *, 1> HandlerMaps;
    for (size_t I = 0, E = FuncInfo.TryBlockMap.size(); I != E; ++I) {
      const WinEHTryBlockMapEntry &TBME = FuncInfo.TryBlockMap[I];
      MCSymbol *HandlerMapXData = nullptr;
      if (!TBME.HandlerArray.empty())
        HandlerMapXData =
            Asm->OutContext.getOrCreateSymbol(Twine("$handlerMap$")
                                                  .concat(Twine(I))
                                                  .concat("$")
                                                  .concat(FuncLinkageName));
      HandlerMaps.push_back(HandlerMapXData);

      assert(0 <= TBME.TryLow && "bad trymap interval");
      assert(TBME.TryLow <= TBME.TryHigh && "bad trymap interval");
      assert(TBME.TryHigh < TBME.CatchHigh && "bad trymap interval");
      assert(TBME.CatchHigh < int(FuncInfo.CxxUnwindMap.size()) &&
             "bad trymap interval");

      AddComment("TryLow");
      OS.emitInt32(TBME.TryLow);
      AddComment("TryHigh");
      OS.emitInt32(TBME.TryHigh);
      AddComment("CatchHigh");
      OS.emitInt32(TBME.CatchHigh);
      AddComment("NumCatches");
      OS.emitInt32(TBME.HandlerArray.size());
      AddComment("HandlerArray");
      OS.emitValue(create32bitRef(HandlerMapXData), 4);
    }

    for (size_t I = 0, E = FuncInfo.TryBlockMap.size(); I != E; ++I) {
      const WinEHTryBlockMapEntry &TBME = FuncInfo.TryBlockMap[I];
      MCSymbol *HandlerMapXData = HandlerMaps[I];
      if (!HandlerMapXData)
        continue;
      // Windows NT PowerPC HandlerType (16 bytes, direct code VA):
      //   uint32_t        Adjectives;
      //   TypeDescriptor *Type;
      //   int32_t         CatchObjOffset;
      //   void          (*Handler)();
      OS.emitLabel(HandlerMapXData);
      for (const WinEHHandlerType &HT : TBME.HandlerArray) {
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
        AddComment("Handler");
        OS.emitValue(create32bitRef(HandlerSym), 4);
      }
    }
  }

  if (IPToStateXData) {
    OS.emitLabel(IPToStateXData);
    for (const auto &IPStatePair : IPToStateTable) {
      AddComment("IP");
      OS.emitValue(IPStatePair.first, 4);
      AddComment("ToState");
      OS.emitInt32(IPStatePair.second);
    }
  }
}

void WinException::emitAlphaCXXFrameHandlerTable(const MachineFunction *MF) {
  const Function &F = MF->getFunction();
  auto &OS = *Asm->OutStreamer;
  const WinEHFuncInfo &FuncInfo = *MF->getWinEHFuncInfo();
  const unsigned PtrSize = usesAlpha32WindowsEH(*Asm) ? 4 : 8;
  StringRef FuncLinkageName = GlobalValue::dropLLVMManglingEscape(F.getName());

  MCSymbol *FuncInfoXData =
      Asm->OutContext.getOrCreateSymbol(Twine("$cppxdata$", FuncLinkageName));
  MCSymbol *UnwindMapXData =
      FuncInfo.CxxUnwindMap.empty()
          ? nullptr
          : Asm->OutContext.getOrCreateSymbol(
                Twine("$stateUnwindMap$", FuncLinkageName));
  MCSymbol *TryBlockMapXData =
      FuncInfo.TryBlockMap.empty()
          ? nullptr
          : Asm->OutContext.getOrCreateSymbol(Twine("$tryMap$", FuncLinkageName));

  int EHContextDelta = 0;
  if (FuncInfo.EHRegNodeFrameIndex != std::numeric_limits<int>::max())
    EHContextDelta =
        MF->getFrameInfo().getObjectOffset(FuncInfo.EHRegNodeFrameIndex);
  assert((EHContextDelta != 0 || FuncInfo.CxxUnwindMap.empty()) &&
         "Alpha C++ EH states without an EH context record");

  bool VerboseAsm = OS.isVerboseAsm();
  auto AddComment = [&](const Twine &Comment) {
    if (VerboseAsm)
      OS.AddComment(Comment);
  };

  // Windows Alpha FuncInfo (#pragma pack(4), 32 bytes on Alpha32 / 44 bytes on
  // Alpha64, absolute VAs):
  //   uint32_t           MagicNumber;     // 0x19930520
  //   int32_t            MaxState;
  //   UnwindMapEntry    *UnwindMap;       // PtrSize bytes
  //   uint32_t           NumTryBlocks;
  //   TryBlockMapEntry  *TryBlockMap;     // PtrSize bytes
  //   int32_t            EHContextDelta;
  //   uint32_t           IPMapEntries;    // always 0
  //   IPToStateMapEntry *IPToStateMap;    // always 0, PtrSize bytes
  OS.emitValueToAlignment(Align(4));
  OS.emitLabel(FuncInfoXData);
  AddComment("MagicNumber");
  OS.emitInt32(0x19930520);
  AddComment("MaxState");
  OS.emitInt32(FuncInfo.CxxUnwindMap.size());
  AddComment("UnwindMap");
  OS.emitValue(create32bitRef(UnwindMapXData), PtrSize);
  AddComment("NumTryBlocks");
  OS.emitInt32(FuncInfo.TryBlockMap.size());
  AddComment("TryBlockMap");
  OS.emitValue(create32bitRef(TryBlockMapXData), PtrSize);
  AddComment("EHContextDelta");
  OS.emitInt32(EHContextDelta);
  AddComment("IPMapEntries");
  OS.emitInt32(0);
  AddComment("IPToStateXData");
  OS.emitIntValue(0, PtrSize);

  // UnwindMapEntry (#pragma pack(4), 8 bytes on Alpha32 / 12 bytes on Alpha64):
  //   int32_t ToState;
  //   void  (*Action)(); // PtrSize bytes
  if (UnwindMapXData) {
    OS.emitLabel(UnwindMapXData);
    for (const CxxUnwindMapEntry &UME : FuncInfo.CxxUnwindMap) {
      MCSymbol *CleanupSym = getMCSymbolForMBB(
          Asm, dyn_cast_if_present<MachineBasicBlock *>(UME.Cleanup));
      AddComment("ToState");
      OS.emitInt32(UME.ToState);
      AddComment("Action");
      OS.emitValue(create32bitRef(CleanupSym), PtrSize);
    }
  }

  // TryBlockMapEntry (#pragma pack(4), 16 bytes on Alpha32 / 20 bytes on
  // Alpha64; omits CatchHigh on Alpha):
  //   int32_t      TryLow;
  //   int32_t      TryHigh;
  //   int32_t      NumCatches;
  //   HandlerType *HandlerArray; // PtrSize bytes
  if (TryBlockMapXData) {
    OS.emitLabel(TryBlockMapXData);
    SmallVector<MCSymbol *, 1> HandlerMaps;
    for (size_t I = 0, E = FuncInfo.TryBlockMap.size(); I != E; ++I) {
      const WinEHTryBlockMapEntry &TBME = FuncInfo.TryBlockMap[I];
      MCSymbol *HandlerMapXData = nullptr;
      if (!TBME.HandlerArray.empty())
        HandlerMapXData =
            Asm->OutContext.getOrCreateSymbol(Twine("$handlerMap$")
                                                  .concat(Twine(I))
                                                  .concat("$")
                                                  .concat(FuncLinkageName));
      HandlerMaps.push_back(HandlerMapXData);

      assert(0 <= TBME.TryLow && "bad trymap interval");
      assert(TBME.TryLow <= TBME.TryHigh && "bad trymap interval");
      assert(TBME.TryHigh < TBME.CatchHigh && "bad trymap interval");
      assert(TBME.CatchHigh < int(FuncInfo.CxxUnwindMap.size()) &&
             "bad trymap interval");

      AddComment("TryLow");
      OS.emitInt32(TBME.TryLow);
      AddComment("TryHigh");
      OS.emitInt32(TBME.TryHigh);
      AddComment("NumCatches");
      OS.emitInt32(TBME.HandlerArray.size());
      AddComment("HandlerArray");
      OS.emitValue(create32bitRef(HandlerMapXData), PtrSize);
    }

    // HandlerType (#pragma pack(4), 16 bytes on Alpha32 / 24 bytes on Alpha64):
    //   uint32_t        Adjectives;
    //   TypeDescriptor *Type;           // PtrSize bytes
    //   int32_t         CatchObjOffset; // signed offset from VirtualFP
    //   void          (*Handler)();     // PtrSize bytes
    for (size_t I = 0, E = FuncInfo.TryBlockMap.size(); I != E; ++I) {
      const WinEHTryBlockMapEntry &TBME = FuncInfo.TryBlockMap[I];
      MCSymbol *HandlerMapXData = HandlerMaps[I];
      if (!HandlerMapXData)
        continue;
      OS.emitLabel(HandlerMapXData);
      for (const WinEHHandlerType &HT : TBME.HandlerArray) {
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
        OS.emitValue(create32bitRef(HT.TypeDescriptor), PtrSize);
        AddComment("CatchObjOffset");
        OS.emitValue(FrameAllocOffsetRef, 4);
        AddComment("Handler");
        OS.emitValue(create32bitRef(HandlerSym), PtrSize);
      }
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
  if (PerName == "_except_handler4" || PerName == "_except_handler4_noexcept") {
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

  assert((!FuncInfo.SEHUnwindMap.empty() || isNoexceptSEHPersonality(Per)) &&
         "expected SEH unwind map");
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
