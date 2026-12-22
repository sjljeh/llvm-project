//===- EHPersonalities.cpp - Compute EH-related information ---------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "llvm/IR/EHPersonalities.h"
#include "llvm/ADT/StringSwitch.h"
#include "llvm/IR/CFG.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/Module.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/TargetParser/Triple.h"
using namespace llvm;

static StringRef getPersonalityName(const Value *Pers) {
  const GlobalValue *F =
      Pers ? dyn_cast<GlobalValue>(Pers->stripPointerCasts()) : nullptr;
  if (!F || !F->getValueType() || !F->getValueType()->isFunctionTy())
    return {};

  StringRef Name = F->getName();
  if (F->getParent() &&
      F->getParent()->getTargetTriple().isWindowsArm64EC()) {
    // ARM64EC function symbols are mangled by prefixing them with "#".
    // Demangle them by skipping this prefix.
    Name.consume_front("#");
  }
  return Name;
}

/// See if the given exception handling personality function is one that we
/// understand.  If so, return a description of it; otherwise return Unknown.
EHPersonality llvm::classifyEHPersonality(const Value *Pers) {
  StringRef Name = getPersonalityName(Pers);
  if (Name.empty())
    return EHPersonality::Unknown;

  return StringSwitch<EHPersonality>(Name)
      .Case("__gnat_eh_personality", EHPersonality::GNU_Ada)
      .Case("__gxx_personality_v0", EHPersonality::GNU_CXX)
      .Case("__gxx_personality_seh0", EHPersonality::GNU_CXX)
      .Case("__gxx_personality_sj0", EHPersonality::GNU_CXX_SjLj)
      .Case("__gcc_personality_v0", EHPersonality::GNU_C)
      .Case("__gcc_personality_seh0", EHPersonality::GNU_C)
      .Case("__gcc_personality_sj0", EHPersonality::GNU_C_SjLj)
      .Case("__objc_personality_v0", EHPersonality::GNU_ObjC)
      .Case("_except_handler3", EHPersonality::MSVC_X86SEH)
      .Case("_except_handler3_noexcept", EHPersonality::MSVC_X86SEH)
      .Case("_except_handler4", EHPersonality::MSVC_X86SEH)
      .Case("_except_handler4_noexcept", EHPersonality::MSVC_X86SEH)
      .Case("__C_specific_handler", EHPersonality::MSVC_TableSEH)
      .Case("__C_specific_handler_noexcept", EHPersonality::MSVC_TableSEH)
      .Case("_CxxFrameHandler", EHPersonality::MSVC_CXX)
      .Case("__CxxFrameHandler", EHPersonality::MSVC_CXX)
      .Case("__CxxFrameHandler3", EHPersonality::MSVC_CXX)
      .Case("__CxxFrameHandler4", EHPersonality::MSVC_CXX)
      .Case("ProcessCLRException", EHPersonality::CoreCLR)
      // Rust mangles its personality function, so we can't test exact equality.
      .EndsWith("rust_eh_personality", EHPersonality::Rust)
      .Case("__gxx_wasm_personality_v0", EHPersonality::Wasm_CXX)
      .Case("__xlcxx_personality_v1", EHPersonality::XL_CXX)
      .Case("__zos_cxx_personality_v2", EHPersonality::ZOS_CXX)
      .Case("_d_eh_personality_wasm", EHPersonality::Wasm_D)
      .Default(EHPersonality::Unknown);
}

bool llvm::isMSVCXXFrameHandler4(const Value *Pers) {
  return getPersonalityName(Pers) == "__CxxFrameHandler4";
}

bool llvm::isNoexceptSEHPersonality(const Value *Pers) {
  StringRef Name = getPersonalityName(Pers);
  return Name == "__C_specific_handler_noexcept" ||
         Name == "_except_handler3_noexcept" ||
         Name == "_except_handler4_noexcept";
}

bool llvm::mayThrowInMSVCXXNoexcept(const CallBase &CB) {
  if (!CB.doesNotThrow())
    return true;
  if (CB.isInlineAsm())
    return false;
  const Function *Callee = CB.getCalledFunction();
  return !Callee || (!Callee->isIntrinsic() && !Callee->doesNotThrow());
}

bool llvm::isMSVCCatchByRefObjectUse(const Use &U) {
  const auto *CPI = dyn_cast<CatchPadInst>(U.getUser());
  if (!CPI || CPI->arg_size() != 3 || U.getOperandNo() != 2)
    return false;
  const Function *Fn = CPI->getFunction();
  if (!Fn->hasPersonalityFn() ||
      classifyEHPersonality(Fn->getPersonalityFn()) != EHPersonality::MSVC_CXX)
    return false;
  const auto *Adj = dyn_cast<ConstantInt>(CPI->getArgOperand(1));
  return Adj && Adj->getBitWidth() <= 64 &&
         (Adj->getZExtValue() & WinEHHTIsReference) != 0;
}

StringRef llvm::getEHPersonalityName(EHPersonality Pers) {
  switch (Pers) {
  case EHPersonality::GNU_Ada:
    return "__gnat_eh_personality";
  case EHPersonality::GNU_CXX:
    return "__gxx_personality_v0";
  case EHPersonality::GNU_CXX_SjLj:
    return "__gxx_personality_sj0";
  case EHPersonality::GNU_C:
    return "__gcc_personality_v0";
  case EHPersonality::GNU_C_SjLj:
    return "__gcc_personality_sj0";
  case EHPersonality::GNU_ObjC:
    return "__objc_personality_v0";
  case EHPersonality::MSVC_X86SEH:
    return "_except_handler3";
  case EHPersonality::MSVC_TableSEH:
    return "__C_specific_handler";
  case EHPersonality::MSVC_CXX:
    return "__CxxFrameHandler3";
  case EHPersonality::CoreCLR:
    return "ProcessCLRException";
  case EHPersonality::Rust:
    llvm_unreachable(
        "Cannot get personality name of Rust personality, since it is mangled");
  case EHPersonality::Wasm_CXX:
    return "__gxx_wasm_personality_v0";
  case EHPersonality::XL_CXX:
    return "__xlcxx_personality_v1";
  case EHPersonality::ZOS_CXX:
    return "__zos_cxx_personality_v2";
  case EHPersonality::Wasm_D:
    return "_d_eh_personality_wasm";
  case EHPersonality::Unknown:
    llvm_unreachable("Unknown EHPersonality!");
  }

  llvm_unreachable("Invalid EHPersonality!");
}

EHPersonality llvm::getDefaultEHPersonality(const Triple &T) {
  if (T.isPS5())
    return EHPersonality::GNU_CXX;
  else
    return EHPersonality::GNU_C;
}

bool llvm::canSimplifyInvokeNoUnwind(const Function *F) {
  EHPersonality Personality = classifyEHPersonality(F->getPersonalityFn());
  // We can't simplify any invokes to nounwind functions if the personality
  // function wants to catch asynch exceptions.  The nounwind attribute only
  // implies that the function does not throw synchronous exceptions.

  // Cannot simplify CXX Personality under AsynchEH
  return !usesAsynchronousEH(*F) && !isAsynchronousEHPersonality(Personality);
}

DenseMap<BasicBlock *, ColorVector> llvm::colorEHFunclets(Function &F) {
  SmallVector<std::pair<BasicBlock *, BasicBlock *>, 16> Worklist;
  BasicBlock *EntryBlock = &F.getEntryBlock();
  DenseMap<BasicBlock *, ColorVector> BlockColors;

  // Build up the color map, which maps each block to its set of 'colors'.
  // For any block B the "colors" of B are the set of funclets F (possibly
  // including a root "funclet" representing the main function) such that
  // F will need to directly contain B or a copy of B (where the term "directly
  // contain" is used to distinguish from being "transitively contained" in
  // a nested funclet).
  //
  // Note: Despite not being a funclet in the truest sense, a catchswitch is
  // considered to belong to its own funclet for the purposes of coloring.

  DEBUG_WITH_TYPE("win-eh-prepare-coloring",
                  dbgs() << "\nColoring funclets for " << F.getName() << "\n");

  Worklist.push_back({EntryBlock, EntryBlock});

  while (!Worklist.empty()) {
    BasicBlock *Visiting;
    BasicBlock *Color;
    std::tie(Visiting, Color) = Worklist.pop_back_val();
    DEBUG_WITH_TYPE("win-eh-prepare-coloring",
                    dbgs() << "Visiting " << Visiting->getName() << ", "
                           << Color->getName() << "\n");
    BasicBlock::iterator VisitingHead = Visiting->getFirstNonPHIIt();
    if (VisitingHead->isEHPad()) {
      // Mark this funclet head as a member of itself.
      Color = Visiting;
    }
    // Note that this is a member of the given color.
    ColorVector &Colors = BlockColors[Visiting];
    if (!is_contained(Colors, Color))
      Colors.push_back(Color);
    else
      continue;

    DEBUG_WITH_TYPE("win-eh-prepare-coloring",
                    dbgs() << "  Assigned color \'" << Color->getName()
                           << "\' to block \'" << Visiting->getName()
                           << "\'.\n");

    BasicBlock *SuccColor = Color;
    Instruction *Terminator = Visiting->getTerminator();
    if (auto *CatchRet = dyn_cast<CatchReturnInst>(Terminator)) {
      Value *ParentPad = CatchRet->getCatchSwitchParentPad();
      if (isa<ConstantTokenNone>(ParentPad))
        SuccColor = EntryBlock;
      else
        SuccColor = cast<Instruction>(ParentPad)->getParent();
    }

    for (BasicBlock *Succ : successors(Visiting))
      Worklist.push_back({Succ, SuccColor});
  }
  return BlockColors;
}

bool llvm::isLegalToMoveCallAcrossEHFunclets(
    const CallBase &CB, const BasicBlock &DestBB,
    DenseMap<BasicBlock *, ColorVector> &BlockColors) {
  const BasicBlock *SrcBB = CB.getParent();
  if (!SrcBB || SrcBB == &DestBB)
    return true;
  if (!CB.getOperandBundle(LLVMContext::OB_funclet) &&
      (CB.isInlineAsm() || (CB.getIntrinsicID() != Intrinsic::not_intrinsic &&
                            CB.doesNotThrow())))
    return true;
  const Function *F = SrcBB->getParent();
  if (!F || !F->hasPersonalityFn() ||
      !isFuncletEHPersonality(classifyEHPersonality(F->getPersonalityFn())))
    return true;

  if (BlockColors.empty())
    BlockColors = colorEHFunclets(*const_cast<Function *>(F));

  auto SrcIt = BlockColors.find(const_cast<BasicBlock *>(SrcBB));
  auto DstIt = BlockColors.find(const_cast<BasicBlock *>(&DestBB));
  return SrcIt != BlockColors.end() && DstIt != BlockColors.end() &&
         SrcIt->second.size() == 1 && DstIt->second.size() == 1 &&
         SrcIt->second.front() == DstIt->second.front();
}
