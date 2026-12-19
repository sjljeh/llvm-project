//===-- AlphaWinEHState.cpp - Windows Alpha C++ EH state tracking ---------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// The NT Alpha C++ runtime (__CxxFrameHandler) has no IP-to-state map. It reads
// the current EH state from a record { ULONG State; PVOID Rfp; } in the
// function's frame, at EstablisherFrame + FuncInfo.EHContextDelta.
// Compiler-generated code stores the real
// frame pointer once on entry (AlphaFrameLowering::emitPrologue) and the state
// number before each call site that can throw (this pass).
//
// Modeled on X86WinEHState: the record is an entry-block alloca marked with
// !alpha.ehcontext, and stores are elided where the state is already known.
//
//===----------------------------------------------------------------------===//

#include "Alpha.h"
#include "llvm/ADT/PostOrderIterator.h"
#include "llvm/CodeGen/WinEHFuncInfo.h"
#include "llvm/IR/AsyncEH.h"
#include "llvm/IR/DiagnosticInfo.h"
#include "llvm/IR/EHPersonalities.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/Module.h"
#include "llvm/Pass.h"
#include "llvm/TargetParser/Triple.h"
#include <deque>

using namespace llvm;

#define DEBUG_TYPE "alpha-winehstate"

namespace {
constexpr int OverdefinedState = INT_MIN;
constexpr int ParentBaseState = -1;

class AlphaWinEHStateImpl {
public:
  bool run(Function &F);

private:
  void insertStateStore(Instruction *IP, int State);
  int getBaseStateForBB(DenseMap<BasicBlock *, ColorVector> &BlockColors,
                        WinEHFuncInfo &FuncInfo, BasicBlock *BB);
  int getStateForCall(DenseMap<BasicBlock *, ColorVector> &BlockColors,
                      WinEHFuncInfo &FuncInfo, CallBase &Call);

  AllocaInst *EHContext = nullptr;
};

static bool runAlphaWinEHState(Function &F) {
  return AlphaWinEHStateImpl().run(F);
}

class AlphaWinEHStateLegacy : public FunctionPass {
public:
  static char ID;
  AlphaWinEHStateLegacy() : FunctionPass(ID) {
    initializeAlphaWinEHStateLegacyPass(*PassRegistry::getPassRegistry());
  }

  bool runOnFunction(Function &F) override { return runAlphaWinEHState(F); }
  StringRef getPassName() const override {
    return "Windows Alpha C++ EH state stores";
  }
  void getAnalysisUsage(AnalysisUsage &AU) const override {
    AU.setPreservesCFG();
  }
};
} // end anonymous namespace

char AlphaWinEHStateLegacy::ID = 0;

INITIALIZE_PASS(AlphaWinEHStateLegacy, DEBUG_TYPE,
                "Windows Alpha C++ EH state stores", false, false)

FunctionPass *llvm::createAlphaWinEHStatePass() {
  return new AlphaWinEHStateLegacy();
}

PreservedAnalyses AlphaWinEHStatePass::run(Function &F,
                                           FunctionAnalysisManager &FAM) {
  if (!runAlphaWinEHState(F))
    return PreservedAnalyses::all();
  PreservedAnalyses PA = PreservedAnalyses::none();
  PA.preserveSet<CFGAnalyses>();
  return PA;
}

bool llvm::isAlphaWinCXXEHContext(const AllocaInst &AI) {
  return AI.getMetadata("alpha.ehcontext") != nullptr;
}

static bool usesLegacyCxxFrameHandler(const Function &F) {
  if (!F.hasPersonalityFn())
    return false;
  const auto *PerFn =
      dyn_cast<Function>(F.getPersonalityFn()->stripPointerCasts());
  return PerFn && isLegacyMSVCCXXPersonalityName(PerFn->getName()) &&
         classifyEHPersonality(PerFn) == EHPersonality::MSVC_CXX;
}

void AlphaWinEHStateImpl::insertStateStore(Instruction *IP, int State) {
  IRBuilder<> Builder(IP);
  // Volatile: nothing in this function reads the state; the runtime does.
  Builder.CreateAlignedStore(Builder.getInt32(State), EHContext, Align(4),
                             /*isVolatile=*/true);
}

int AlphaWinEHStateImpl::getBaseStateForBB(
    DenseMap<BasicBlock *, ColorVector> &BlockColors, WinEHFuncInfo &FuncInfo,
    BasicBlock *BB) {
  auto &BBColors = BlockColors[BB];
  assert(BBColors.size() == 1 && "multi-color BB not removed by preparation");
  BasicBlock *FuncletEntryBB = BBColors.front();
  if (auto *FuncletPad =
          dyn_cast<FuncletPadInst>(FuncletEntryBB->getFirstNonPHIIt())) {
    auto BaseStateI = FuncInfo.FuncletBaseStateMap.find(FuncletPad);
    if (BaseStateI != FuncInfo.FuncletBaseStateMap.end())
      return BaseStateI->second;
  }
  return ParentBaseState;
}

static bool isIntrinsic(const CallBase &Call, Intrinsic::ID ID) {
  const Function *Callee = Call.getCalledFunction();
  return Callee && Callee->getIntrinsicID() == ID;
}

static bool isSehScopeBegin(const CallBase &Call) {
  return isIntrinsic(Call, Intrinsic::seh_scope_begin);
}

static bool isSehScopeEnd(const CallBase &Call) {
  return isIntrinsic(Call, Intrinsic::seh_scope_end);
}

static bool isSehTryBegin(const CallBase &Call) {
  return isIntrinsic(Call, Intrinsic::seh_try_begin);
}

static bool isSehTryEnd(const CallBase &Call) {
  return isIntrinsic(Call, Intrinsic::seh_try_end);
}

int AlphaWinEHStateImpl::getStateForCall(
    DenseMap<BasicBlock *, ColorVector> &BlockColors, WinEHFuncInfo &FuncInfo,
    CallBase &Call) {
  if (auto *II = dyn_cast<InvokeInst>(&Call)) {
    if (isSehTryEnd(*II) || isSehScopeEnd(*II)) {
      auto It = FuncInfo.BlockToStateMap.find(II->getNormalDest());
      if (It != FuncInfo.BlockToStateMap.end() && It->second >= 0)
        return It->second;
      return getBaseStateForBB(BlockColors, FuncInfo, II->getNormalDest());
    }
    assert(FuncInfo.InvokeStateMap.count(II) && "invoke has no state!");
    return FuncInfo.InvokeStateMap[II];
  }
  // Under asynchronous EH (/EHa), nounwind calls (e.g. memory intrinsics) and
  // inline asm can still hardware-fault; preserve the active EH scope state.
  if (usesAsynchronousEH(*Call.getFunction()) &&
      (Call.doesNotThrow() || Call.isInlineAsm())) {
    if (auto It = FuncInfo.BlockToStateMap.find(Call.getParent());
        It != FuncInfo.BlockToStateMap.end())
      return It->second < 0
                 ? getBaseStateForBB(BlockColors, FuncInfo, Call.getParent())
                 : It->second;
  }
  // A call without an unwind edge has nothing to unwind in this funclet.
  return getBaseStateForBB(BlockColors, FuncInfo, Call.getParent());
}

// The state shared by the ends of all of BB's predecessors.
static int getPredState(DenseMap<BasicBlock *, int> &FinalStates, Function &F,
                        BasicBlock *BB) {
  if (&F.getEntryBlock() == BB)
    return ParentBaseState;
  // An EH pad is entered from the runtime, which leaves the parent's state at
  // the try block's enclosing state.
  if (BB->isEHPad())
    return OverdefinedState;

  int CommonState = OverdefinedState;
  for (BasicBlock *PredBB : predecessors(BB)) {
    auto PredEndState = FinalStates.find(PredBB);
    if (PredEndState == FinalStates.end())
      return OverdefinedState;
    // A catch funclet may have stored its own states before returning here.
    if (isa<CatchReturnInst>(PredBB->getTerminator()))
      return OverdefinedState;
    int PredState = PredEndState->second;
    if (CommonState == OverdefinedState)
      CommonState = PredState;
    if (CommonState != PredState)
      return OverdefinedState;
  }
  return CommonState;
}

// The state shared by the starts of all of BB's successors.
static int getSuccState(DenseMap<BasicBlock *, int> &InitialStates,
                        BasicBlock *BB) {
  if (isa<CatchReturnInst>(BB->getTerminator()))
    return OverdefinedState;

  int CommonState = OverdefinedState;
  for (BasicBlock *SuccBB : successors(BB)) {
    auto SuccStartState = InitialStates.find(SuccBB);
    if (SuccStartState == InitialStates.end())
      return OverdefinedState;
    if (SuccBB->isEHPad())
      return OverdefinedState;
    int SuccState = SuccStartState->second;
    if (CommonState == OverdefinedState)
      CommonState = SuccState;
    if (CommonState != SuccState)
      return OverdefinedState;
  }
  return CommonState;
}

static bool isStateStoreNeeded(CallBase &Call) {
  if (isSehScopeBegin(Call) || isSehScopeEnd(Call) || isSehTryBegin(Call) ||
      isSehTryEnd(Call))
    return true;
  if (!Call.doesNotThrow())
    return true;
  if (usesAsynchronousEH(*Call.getFunction()))
    return !isa<IntrinsicInst>(&Call) || isa<ConstrainedFPIntrinsic>(&Call) ||
           isa<MemIntrinsic>(&Call);
  return false;
}

bool AlphaWinEHStateImpl::run(Function &F) {
  if (F.hasAvailableExternallyLinkage() || !usesLegacyCxxFrameHandler(F))
    return false;

  bool HasPads = false, Diagnosed = false;
  for (BasicBlock &BB : F) {
    if (!BB.isEHPad())
      continue;
    HasPads = true;
    // The runtime calls a catch as a nested function with no catch depth:
    // a try block
    // inside a funclet would need the funclet to carry its own FuncInfo and
    // EH context record, and catch objects in the funclet's frame.
    // Diagnose it; the tables below are still emitted, but wrong.
    if (auto *CS = dyn_cast<CatchSwitchInst>(BB.getFirstNonPHIIt()))
      if (!isa<ConstantTokenNone>(CS->getParentPad()) && !Diagnosed) {
        F.getContext().diagnose(DiagnosticInfoUnsupported(
            F, "Windows Alpha C++ EH: try blocks inside catch or cleanup "
               "handlers are not supported"));
        Diagnosed = true;
      }
  }
  if (!HasPads)
    return false;

  // the { ULONG State; PVOID Rfp; } EH context record at the top of the frame.
  // PEI allocates it first (WinEHFuncInfo::EHRegNodeFrameIndex).
  LLVMContext &Ctx = F.getContext();
  IRBuilder<> Builder(&*F.getEntryBlock().getFirstInsertionPt());
  // Use a struct type (not an array type) so this compiler-synthesized EH
  // context record does not itself trigger sspstrong (/GS) protection.
  // Layout is { ULONG State; ULONG Pad; PVOID Rfp; }: 16 bytes on Alpha64
  // (Rfp at +8).
  StructType *EHContextTy =
      StructType::get(Ctx, {Builder.getInt32Ty(), PointerType::getUnqual(Ctx)});
  EHContext = Builder.CreateAlloca(EHContextTy, nullptr, "ehcontext");
  EHContext->setAlignment(Align(8));
  EHContext->setMetadata("alpha.ehcontext", MDNode::get(Ctx, {}));
  insertStateStore(EHContext->getNextNode(), ParentBaseState);

  WinEHFuncInfo FuncInfo;
  calculateWinCXXEHStateNumbers(&F, FuncInfo);

  DenseMap<BasicBlock *, ColorVector> BlockColors = colorEHFunclets(F);
  ReversePostOrderTraversal<Function *> RPOT(&F);

  // InitialStates yields the state of the first call-site for a BasicBlock.
  DenseMap<BasicBlock *, int> InitialStates;
  // FinalStates yields the state of the last call-site for a BasicBlock.
  DenseMap<BasicBlock *, int> FinalStates;
  std::deque<BasicBlock *> Worklist;
  for (BasicBlock *BB : RPOT) {
    int InitialState = OverdefinedState;
    int FinalState = OverdefinedState;
    if (&F.getEntryBlock() == BB)
      InitialState = FinalState = ParentBaseState;
    for (Instruction &I : *BB) {
      auto *Call = dyn_cast<CallBase>(&I);
      if (!Call || !isStateStoreNeeded(*Call))
        continue;
      int State = getStateForCall(BlockColors, FuncInfo, *Call);
      if (InitialState == OverdefinedState)
        InitialState = State;
      FinalState = State;
    }
    if (InitialState == OverdefinedState) {
      Worklist.push_back(BB);
      continue;
    }
    InitialStates.insert({BB, InitialState});
    FinalStates.insert({BB, FinalState});
  }

  // Infer the states of blocks without call sites from their predecessors.
  while (!Worklist.empty()) {
    BasicBlock *BB = Worklist.front();
    Worklist.pop_front();
    if (InitialStates.count(BB) != 0)
      continue;
    int PredState = getPredState(FinalStates, F, BB);
    if (PredState == OverdefinedState)
      continue;
    InitialStates.insert({BB, PredState});
    FinalStates.insert({BB, PredState});
    for (BasicBlock *SuccBB : successors(BB))
      Worklist.push_back(SuccBB);
  }

  // Hoist stores from successors that agree on their initial state.
  for (BasicBlock *BB : RPOT) {
    int SuccState = getSuccState(InitialStates, BB);
    if (SuccState == OverdefinedState)
      continue;
    FinalStates.insert({BB, SuccState});
  }

  DenseSet<BasicBlock *> FuncletsWithStateStores;
  for (BasicBlock *BB : RPOT) {
    // An exception leaving a cleanup is fatal;
    // the runtime tracks the state while it unwinds.
    BasicBlock *FuncletEntryBB = BlockColors[BB].front();
    if (isa<CleanupPadInst>(FuncletEntryBB->getFirstNonPHIIt()))
      continue;

    int PrevState = getPredState(FinalStates, F, BB);
    for (Instruction &I : *BB) {
      auto *Call = dyn_cast<CallBase>(&I);
      if (!Call || !isStateStoreNeeded(*Call))
        continue;
      int State = getStateForCall(BlockColors, FuncInfo, *Call);
      if (State != PrevState) {
        insertStateStore(&I, State);
        FuncletsWithStateStores.insert(FuncletEntryBB);
      }
      PrevState = State;
    }

    if (auto *CRI = dyn_cast<CatchReturnInst>(BB->getTerminator())) {
      // __CxxEHGoto triggers STATUS_UNWIND_CONSOLIDATE to unwind to TargetState.
      // Only when the catch funclet itself wrote to EHContext.State (e.g. a
      // throwing call inside the catch block) must we reset EHContext.State to
      // TargetState before catchret so objects already destroyed inside the
      // catch block are not unwound a second time.
      if (FuncletsWithStateStores.contains(FuncletEntryBB)) {
        int TargetState = ParentBaseState;
        if (const CatchPadInst *CP = CRI->getCatchPad()) {
          for (const WinEHTryBlockMapEntry &TBME : FuncInfo.TryBlockMap) {
            for (const WinEHHandlerType &H : TBME.HandlerArray) {
              if (auto *HBB =
                      dyn_cast_if_present<const BasicBlock *>(H.Handler);
                  HBB == CP->getParent()) {
                if (TBME.TryLow >= 0 &&
                    static_cast<size_t>(TBME.TryLow) <
                        FuncInfo.CxxUnwindMap.size())
                  TargetState = FuncInfo.CxxUnwindMap[TBME.TryLow].ToState;
                break;
              }
            }
          }
        }
        if (PrevState != TargetState)
          insertStateStore(CRI, TargetState);
      }
      continue;
    }

    auto EndState = FinalStates.find(BB);
    if (EndState != FinalStates.end() && EndState->second != PrevState) {
      insertStateStore(BB->getTerminator(), EndState->second);
      FuncletsWithStateStores.insert(FuncletEntryBB);
    }
  }

  EHContext = nullptr;
  return true;
}
