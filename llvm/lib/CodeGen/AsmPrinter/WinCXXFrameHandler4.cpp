//===-- CodeGen/AsmPrinter/WinCXXFrameHandler4.cpp - FH4 EH Tables --------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file implements compact Windows C++ EH table emission for
// __CxxFrameHandler4 (FH4).
//
//===----------------------------------------------------------------------===//

#include "WinException.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/Twine.h"
#include "llvm/CodeGen/AsmPrinter.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/TargetFrameLowering.h"
#include "llvm/CodeGen/TargetRegisterInfo.h"
#include "llvm/CodeGen/TargetSubtargetInfo.h"
#include "llvm/CodeGen/WinEHFuncInfo.h"
#include "llvm/IR/AsyncEH.h"
#include "llvm/IR/EHPersonalities.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/Instructions.h"
#include "llvm/MC/MCContext.h"
#include "llvm/MC/MCStreamer.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Target/TargetMachine.h"

using namespace llvm;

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
  const SmallVector<WinEHFuncletSlice, 4> Slices =
      collectWinEHFuncletSlices(*MF);

  DenseMap<const MachineBasicBlock *, unsigned> MBBLayoutIndex;
  unsigned LayoutIdx = 0;
  for (const MachineBasicBlock &MBB : *MF)
    MBBLayoutIndex[&MBB] = LayoutIdx++;

  auto EmitIP2StateEntries =
      [&](ArrayRef<std::pair<const MCExpr *, int>> Entries) {
        OS.emitWinEH4IntValue(Entries.size());
        for (const auto &[IP, State] : Entries) {
          OS.emitWinEH4Value(IP);
          OS.emitWinEH4IntValue(State + 1);
        }
      };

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

    for (const WinEHFuncletSlice &Slice : Slices) {
      if (Slice.Owner != FI.Owner)
        continue;

      int BaseState = NullState;
      const MCSymbol *SegBegin = Asm->getFunctionBegin();
      if (FI.Owner) {
        BaseState = FuncInfo.FuncletBaseStateMap.find(FI.Owner)->second;
        SegBegin = getMCSymbolForMBB(Asm, &*Slice.Begin);
      }

      MachineFunction::const_iterator SegStart = Slice.Begin;
      for (MachineFunction::const_iterator It = Slice.Begin; It != Slice.End;
           ++It) {
        auto SplitIt = FuncInfo.ChainedSplitSymbols.find(&*It);
        auto NextIt = std::next(It);
        if (SplitIt == FuncInfo.ChainedSplitSymbols.end() &&
            NextIt != Slice.End)
          continue;

        IPToStateSegment Segment{SegBegin, {}};
        const MCSymbol *PreviousLabel = SegBegin;
        for (const WinEHStateChange &StateChange :
             buildWinEHStateChanges(FuncInfo, SegStart, NextIt, BaseState)) {
          const MCSymbol *ChangeLabel = StateChange.NewStartLabel
                                            ? StateChange.NewStartLabel
                                            : StateChange.PreviousEndLabel;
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
            NextIt != Slice.End) {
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
      OS.emitWinEH4IntValue(TFI->getWinEHParentFrameOffset(*MF, FI.Entry));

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
          int64_t ObjectOffset =
              static_cast<int64_t>(
                  getFrameIndexOffset(UME.Object.FrameIndex, FuncInfo)) +
              UME.ObjectOffset;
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
        EmitIP2StateEntries(IPToStateSegments[I].Entries);
      }
    } else {
      assert(IPToStateSegments.size() <= 1);
      ArrayRef<std::pair<const MCExpr *, int>> Entries;
      if (!IPToStateSegments.empty())
        Entries = IPToStateSegments[0].Entries;
      EmitIP2StateEntries(Entries);
    }
  }
}
