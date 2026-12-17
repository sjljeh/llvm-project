//===--- CGException.cpp - Emit LLVM Code for C++ exceptions ----*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This contains code dealing with C++ exception related code generation.
//
//===----------------------------------------------------------------------===//

#include "CGCXXABI.h"
#include "CGCleanup.h"
#include "CGDebugInfo.h"
#include "CGObjCRuntime.h"
#include "CodeGenFunction.h"
#include "ConstantEmitter.h"
#include "TargetInfo.h"
#include "clang/AST/Mangle.h"
#include "clang/AST/StmtCXX.h"
#include "clang/AST/StmtObjC.h"
#include "clang/AST/StmtVisitor.h"
#include "clang/Basic/DiagnosticSema.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/IR/EHPersonalities.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/IntrinsicsWebAssembly.h"
#include "llvm/Support/SaveAndRestore.h"

using namespace clang;
using namespace CodeGen;

static llvm::FunctionCallee getFreeExceptionFn(CodeGenModule &CGM) {
  // void __cxa_free_exception(void *thrown_exception);

  llvm::FunctionType *FTy =
    llvm::FunctionType::get(CGM.VoidTy, CGM.Int8PtrTy, /*isVarArg=*/false);

  return CGM.CreateRuntimeFunction(FTy, "__cxa_free_exception");
}

static llvm::FunctionCallee getUnexpectedFn(CodeGenModule &CGM) {
  // void __cxa_call_unexpected(void *thrown_exception);

  llvm::FunctionType *FTy =
    llvm::FunctionType::get(CGM.VoidTy, CGM.Int8PtrTy, /*isVarArg=*/false);

  return CGM.CreateRuntimeFunction(FTy, "__cxa_call_unexpected");
}

llvm::FunctionCallee CodeGenModule::getTerminateFn() {
  // void __terminate();

  llvm::FunctionType *FTy =
    llvm::FunctionType::get(VoidTy, /*isVarArg=*/false);

  StringRef name;

  // In C++, use std::terminate().
  if (getLangOpts().CPlusPlus &&
      getTarget().getCXXABI().isItaniumFamily()) {
    name = "_ZSt9terminatev";
  } else if (getLangOpts().CPlusPlus &&
             getTarget().getCXXABI().isMicrosoft()) {
    if (getLangOpts().isCompatibleWithMSVC(LangOptions::MSVC2015))
      name = "__std_terminate";
    else
      name = "?terminate@@YAXXZ";
  } else if (getLangOpts().ObjC &&
             getLangOpts().ObjCRuntime.hasTerminate())
    name = "objc_terminate";
  else
    name = "abort";
  return CreateRuntimeFunction(FTy, name);
}

static llvm::FunctionCallee getCatchallRethrowFn(CodeGenModule &CGM,
                                                 StringRef Name) {
  llvm::FunctionType *FTy =
    llvm::FunctionType::get(CGM.VoidTy, CGM.Int8PtrTy, /*isVarArg=*/false);

  return CGM.CreateRuntimeFunction(FTy, Name);
}

namespace clang::CodeGen {

const EHPersonality &getEHPersonality(CodeGenModule &CGM,
                                      const FunctionDecl *FD) {
  return CodeGenUtils::getEHPersonality(CGM.getTarget(), CGM.getLangOpts(),
                                        CGM.getCodeGenOpts(), FD);
}

const EHPersonality &getEHPersonality(CodeGenFunction &CGF) {
  const auto *FD = CGF.CurCodeDecl;
  // For outlined finallys and filters, use the SEH personality in case they
  // contain more SEH. This mostly only affects finallys. Filters could
  // hypothetically use gnu statement expressions to sneak in nested SEH.
  FD = FD ? FD : CGF.CurSEHParent.getDecl();
  return getEHPersonality(CGF.CGM, dyn_cast_or_null<FunctionDecl>(FD));
}

} // namespace clang::CodeGen

static llvm::FunctionCallee getPersonalityFn(CodeGenModule &CGM,
                                             const EHPersonality &Personality) {
  llvm::FunctionType *FTy;

  if (Personality.isWasmPersonality()) {
    FTy = llvm::FunctionType::get(CGM.Int32Ty, {CGM.VoidPtrTy}, false);
  } else {
    FTy = llvm::FunctionType::get(CGM.Int32Ty, true);
  }
  return CGM.CreateRuntimeFunction(FTy, Personality.PersonalityFn,
                                   llvm::AttributeList(), /*Local=*/true);
}

static llvm::Constant *getOpaquePersonalityFn(CodeGenModule &CGM,
                                        const EHPersonality &Personality) {
  llvm::FunctionCallee Fn = getPersonalityFn(CGM, Personality);
  return cast<llvm::Constant>(Fn.getCallee());
}

static bool useMSVCXXNoexceptMetadata(CodeGenFunction &CGF) {
  const EHPersonality &Personality = getEHPersonality(CGF);
  if (&Personality == &EHPersonality::MSVC_CxxFrameHandler4 ||
      &Personality == &EHPersonality::MSVC_C_specific_handler_noexcept ||
      &Personality == &EHPersonality::MSVC_except_handler_noexcept)
    return true;
  if (&Personality == &EHPersonality::MSVC_CxxFrameHandler3) {
    const llvm::Triple &TT = CGF.getTarget().getTriple();
    if (!TT.isX86() && !TT.isAArch64() && !TT.isARM() && !TT.isThumb())
      return false;
    // FH3 FuncInfo3::EHFlags bit 2 (FI_EHNOEXCEPT_FLAG = 0x4) is supported by
    // vcruntime140 (MSVC 2017 / 19.10+); preserve legacy terminate cleanuppads
    // when explicitly targeting MSVC 2013/2015 (18.00 / 19.00).
    return !CGF.getLangOpts().isCompatibleWithMSVC() ||
           CGF.getLangOpts().isCompatibleWithMSVC(LangOptions::MSVC2017);
  }
  return false;
}

static void beginNoexceptScope(CodeGenFunction &CGF) {
  if (!useMSVCXXNoexceptMetadata(CGF)) {
    CGF.EHStack.pushTerminate();
    return;
  }
  CGF.MSVCXXNoexcept = true;
}

void CodeGenFunction::activateMSVCXXNoexcept() {
  assert(MSVCXXNoexcept && "activating an inactive MSVC C++ EH noexcept scope");
  // MSVC C++ EH enforces noexcept directly from FuncInfo metadata. Install the
  // personality only when an operation can throw, so true leaf functions remain
  // handler-free.
  if (!CurFn->hasPersonalityFn()) {
    const EHPersonality &Personality = getEHPersonality(*this);
    CurFn->setPersonalityFn(getOpaquePersonalityFn(CGM, Personality));
  }
  CurFn->addFnAttr(llvm::MSVCXXNoexceptAttr);
}

/// Check whether a landingpad instruction only uses C++ features.
static bool LandingPadHasOnlyCXXUses(llvm::LandingPadInst *LPI) {
  for (unsigned I = 0, E = LPI->getNumClauses(); I != E; ++I) {
    // Look for something that would've been returned by the ObjC
    // runtime's GetEHType() method.
    llvm::Value *Val = LPI->getClause(I)->stripPointerCasts();
    if (LPI->isCatch(I)) {
      // Check if the catch value has the ObjC prefix.
      if (llvm::GlobalVariable *GV = dyn_cast<llvm::GlobalVariable>(Val))
        // ObjC EH selector entries are always global variables with
        // names starting like this.
        if (GV->getName().starts_with("OBJC_EHTYPE"))
          return false;
    } else {
      // Check if any of the filter values have the ObjC prefix.
      llvm::Constant *CVal = cast<llvm::Constant>(Val);
      for (llvm::User::op_iterator
              II = CVal->op_begin(), IE = CVal->op_end(); II != IE; ++II) {
        if (llvm::GlobalVariable *GV =
            cast<llvm::GlobalVariable>((*II)->stripPointerCasts()))
          // ObjC EH selector entries are always global variables with
          // names starting like this.
          if (GV->getName().starts_with("OBJC_EHTYPE"))
            return false;
      }
    }
  }
  return true;
}

/// Check whether a personality function could reasonably be swapped
/// for a C++ personality function.
static bool PersonalityHasOnlyCXXUses(llvm::Constant *Fn) {
  for (llvm::User *U : Fn->users()) {
    // Conditionally white-list bitcasts.
    if (llvm::ConstantExpr *CE = dyn_cast<llvm::ConstantExpr>(U)) {
      if (CE->getOpcode() != llvm::Instruction::BitCast) return false;
      if (!PersonalityHasOnlyCXXUses(CE))
        return false;
      continue;
    }

    // Otherwise it must be a function.
    llvm::Function *F = dyn_cast<llvm::Function>(U);
    if (!F) return false;

    for (llvm::BasicBlock &BB : *F) {
      if (BB.isLandingPad())
        if (!LandingPadHasOnlyCXXUses(BB.getLandingPadInst()))
          return false;
    }
  }

  return true;
}

/// Try to use the C++ personality function in ObjC++.  Not doing this
/// can cause some incompatibilities with gcc, which is more
/// aggressive about only using the ObjC++ personality in a function
/// when it really needs it.
void CodeGenModule::SimplifyPersonality() {
  // If we're not in ObjC++ -fexceptions, there's nothing to do.
  if (!LangOpts.CPlusPlus || !LangOpts.ObjC || !LangOpts.Exceptions)
    return;

  // Both the problem this endeavors to fix and the way the logic
  // above works is specific to the NeXT runtime.
  if (!LangOpts.ObjCRuntime.isNeXTFamily())
    return;

  const EHPersonality &ObjCXX = getEHPersonality(*this, /*FD=*/nullptr);
  const EHPersonality &CXX =
      CodeGenUtils::getCXXEHPersonality(getTarget(), CodeGenOpts);
  if (&ObjCXX == &CXX)
    return;

  assert(std::strcmp(ObjCXX.PersonalityFn, CXX.PersonalityFn) != 0 &&
         "Different EHPersonalities using the same personality function.");

  llvm::Function *Fn = getModule().getFunction(ObjCXX.PersonalityFn);

  // Nothing to do if it's unused.
  if (!Fn || Fn->use_empty()) return;

  // Can't do the optimization if it has non-C++ uses.
  if (!PersonalityHasOnlyCXXUses(Fn)) return;

  // Create the C++ personality function and kill off the old
  // function.
  llvm::FunctionCallee CXXFn = getPersonalityFn(*this, CXX);

  // This can happen if the user is screwing with us.
  if (Fn->getType() != CXXFn.getCallee()->getType())
    return;

  Fn->replaceAllUsesWith(CXXFn.getCallee());
  Fn->eraseFromParent();
}

/// Returns the value to inject into a selector to indicate the
/// presence of a catch-all.
static llvm::Constant *getCatchAllValue(CodeGenFunction &CGF) {
  // Possibly we should use @llvm.eh.catch.all.value here.
  return llvm::ConstantPointerNull::get(CGF.Int8PtrTy);
}

namespace {
  /// A cleanup to free the exception object if its initialization
  /// throws.
  struct FreeException final : EHScopeStack::Cleanup {
    llvm::Value *exn;
    FreeException(llvm::Value *exn) : exn(exn) {}
    void Emit(CodeGenFunction &CGF, Flags flags) override {
      CGF.EmitNounwindRuntimeCall(getFreeExceptionFn(CGF.CGM), exn);
    }
  };
} // end anonymous namespace

// Emits an exception expression into the given location.  This
// differs from EmitAnyExprToMem only in that, if a final copy-ctor
// call is required, an exception within that copy ctor causes
// std::terminate to be invoked.
void CodeGenFunction::EmitAnyExprToExn(const Expr *e, Address addr) {
  // Make sure the exception object is cleaned up if there's an
  // exception during initialization.
  pushFullExprCleanup<FreeException>(EHCleanup, addr.emitRawPointer(*this));
  EHScopeStack::stable_iterator cleanup = EHStack.stable_begin();

  // __cxa_allocate_exception returns a void*;  we need to cast this
  // to the appropriate type for the object.
  llvm::Type *ty = ConvertTypeForMem(e->getType());
  Address typedAddr = addr.withElementType(ty);

  // FIXME: this isn't quite right!  If there's a final unelided call
  // to a copy constructor, then according to [except.terminate]p1 we
  // must call std::terminate() if that constructor throws, because
  // technically that copy occurs after the exception expression is
  // evaluated but before the exception is caught.  But the best way
  // to handle that is to teach EmitAggExpr to do the final copy
  // differently if it can't be elided.
  EmitAnyExprToMem(e, typedAddr, e->getType().getQualifiers(),
                   /*IsInit*/ true);

  // Deactivate the cleanup block.
  DeactivateCleanupBlock(
      cleanup, cast<llvm::Instruction>(typedAddr.emitRawPointer(*this)));
}

Address CodeGenFunction::getExceptionSlot() {
  if (!ExceptionSlot)
    ExceptionSlot = CreateTempAlloca(Int8PtrTy, "exn.slot");
  return Address(ExceptionSlot, Int8PtrTy, getPointerAlign());
}

Address CodeGenFunction::getEHSelectorSlot() {
  if (!EHSelectorSlot)
    EHSelectorSlot = CreateTempAlloca(Int32Ty, "ehselector.slot");
  return Address(EHSelectorSlot, Int32Ty, CharUnits::fromQuantity(4));
}

llvm::Value *CodeGenFunction::getExceptionFromSlot() {
  return Builder.CreateLoad(getExceptionSlot(), "exn");
}

llvm::Value *CodeGenFunction::getSelectorFromSlot() {
  return Builder.CreateLoad(getEHSelectorSlot(), "sel");
}

void CodeGenFunction::EmitCXXThrowExpr(const CXXThrowExpr *E,
                                       bool KeepInsertionPoint) {
  // If the exception is being emitted in an OpenMP target region,
  // and the target is a GPU, we do not support exception handling.
  // Therefore, we emit a trap which will abort the program, and
  // prompt a warning indicating that a trap will be emitted.
  const llvm::Triple &T = Target.getTriple();
  if (CGM.getLangOpts().OpenMPIsTargetDevice && T.isGPU()) {
    EmitTrapCall(llvm::Intrinsic::trap);
    return;
  }
  if (const Expr *SubExpr = E->getSubExpr()) {
    QualType ThrowType = SubExpr->getType();
    if (ThrowType->isObjCObjectPointerType()) {
      const Stmt *ThrowStmt = E->getSubExpr();
      const ObjCAtThrowStmt S(E->getExprLoc(), const_cast<Stmt *>(ThrowStmt));
      CGM.getObjCRuntime().EmitThrowStmt(*this, S, false);
    } else {
      CGM.getCXXABI().emitThrow(*this, E);
    }
  } else {
    CGM.getCXXABI().emitRethrow(*this, /*isNoReturn=*/true);
  }

  // throw is an expression, and the expression emitters expect us
  // to leave ourselves at a valid insertion point.
  if (KeepInsertionPoint)
    EmitBlock(createBasicBlock("throw.cont"));
}

void CodeGenFunction::EmitStartEHSpec(const Decl *D) {
  if (!CGM.getLangOpts().CXXExceptions)
    return;

  const FunctionDecl* FD = dyn_cast_or_null<FunctionDecl>(D);
  if (!FD) {
    // Check if CapturedDecl is nothrow and create terminate scope for it.
    if (const CapturedDecl* CD = dyn_cast_or_null<CapturedDecl>(D)) {
      if (CD->isNothrow())
        beginNoexceptScope(*this);
    }
    return;
  }
  const FunctionProtoType *Proto = FD->getType()->getAs<FunctionProtoType>();
  if (!Proto)
    return;

  ExceptionSpecificationType EST = Proto->getExceptionSpecType();
  // In C++17 and later, 'throw()' aka EST_DynamicNone is treated the same way
  // as noexcept. In earlier standards, it is handled in this block, along with
  // 'throw(X...)'.
  if (EST == EST_Dynamic ||
      (EST == EST_DynamicNone && !getLangOpts().CPlusPlus17)) {
    // TODO: Revisit exception specifications for the MS ABI.  There is a way to
    // encode these in an object file but MSVC doesn't do anything with it.
    if (getTarget().getCXXABI().isMicrosoft())
      return;
    // In Wasm EH we currently treat 'throw()' in the same way as 'noexcept'. In
    // case of throw with types, we ignore it and print a warning for now.
    // TODO Correctly handle exception specification in Wasm EH
    if (CGM.getCodeGenOpts().hasWasmExceptions()) {
      if (EST == EST_DynamicNone)
        EHStack.pushTerminate();
      else
        CGM.getDiags().Report(D->getLocation(),
                              diag::warn_wasm_dynamic_exception_spec_ignored)
            << FD->getExceptionSpecSourceRange();
      return;
    }
    // Currently Emscripten EH only handles 'throw()' but not 'throw' with
    // types. 'throw()' handling will be done in JS glue code so we don't need
    // to do anything in that case. Just print a warning message in case of
    // throw with types.
    // TODO Correctly handle exception specification in Emscripten EH
    if (getTarget().getCXXABI() == TargetCXXABI::WebAssembly &&
        (CGM.getCodeGenOpts().getExceptionHandling() ==
             CodeGenOptions::ExceptionHandlingKind::None ||
         CGM.getCodeGenOpts().getExceptionHandling() ==
             CodeGenOptions::ExceptionHandlingKind::Default) &&
        EST == EST_Dynamic)
      CGM.getDiags().Report(D->getLocation(),
                            diag::warn_wasm_dynamic_exception_spec_ignored)
          << FD->getExceptionSpecSourceRange();

    unsigned NumExceptions = Proto->getNumExceptions();
    EHFilterScope *Filter = EHStack.pushFilter(NumExceptions);

    for (unsigned I = 0; I != NumExceptions; ++I) {
      QualType Ty = Proto->getExceptionType(I);
      QualType ExceptType = Ty.getNonReferenceType().getUnqualifiedType();
      llvm::Value *EHType = CGM.GetAddrOfRTTIDescriptor(ExceptType,
                                                        /*ForEH=*/true);
      Filter->setFilter(I, EHType);
    }
  } else if (Proto->canThrow() == CT_Cannot) {
    // On Microsoft ABI, __declspec(nothrow) (EST_NoThrow) is an optimization
    // hint rather than a runtime std::terminate boundary (matching MSVC).
    if (EST == EST_NoThrow && getTarget().getCXXABI().isMicrosoft())
      return;
    // noexcept functions are simple terminate scopes. Under -EHa, a terminate
    // cleanuppad would wrongly intercept asynchronous hardware faults, so only
    // enforce noexcept via FuncInfo3/FuncInfo4 NoExcept metadata or MSVC's
    // noexcept SEH personalities (which only terminate on C++ exceptions and
    // let SEH faults unwind to outer frames).
    if (!getLangOpts().EHAsynch || useMSVCXXNoexceptMetadata(*this))
      beginNoexceptScope(*this);
  }
}

/// Emit the dispatch block for a filter scope if necessary.
static void emitFilterDispatchBlock(CodeGenFunction &CGF,
                                    EHFilterScope &filterScope) {
  llvm::BasicBlock *dispatchBlock = filterScope.getCachedEHDispatchBlock();
  if (!dispatchBlock) return;
  if (dispatchBlock->use_empty()) {
    delete dispatchBlock;
    return;
  }

  CGF.EmitBlockAfterUses(dispatchBlock);

  // If this isn't a catch-all filter, we need to check whether we got
  // here because the filter triggered.
  if (filterScope.getNumFilters()) {
    // Load the selector value.
    llvm::Value *selector = CGF.getSelectorFromSlot();
    llvm::BasicBlock *unexpectedBB = CGF.createBasicBlock("ehspec.unexpected");

    llvm::Value *zero = CGF.Builder.getInt32(0);
    llvm::Value *failsFilter =
        CGF.Builder.CreateICmpSLT(selector, zero, "ehspec.fails");
    CGF.Builder.CreateCondBr(failsFilter, unexpectedBB,
                             CGF.getEHResumeBlock(false));

    CGF.EmitBlock(unexpectedBB);
  }

  // Call __cxa_call_unexpected.  This doesn't need to be an invoke
  // because __cxa_call_unexpected magically filters exceptions
  // according to the last landing pad the exception was thrown
  // into.  Seriously.
  llvm::Value *exn = CGF.getExceptionFromSlot();
  CGF.EmitRuntimeCall(getUnexpectedFn(CGF.CGM), exn)
    ->setDoesNotReturn();
  CGF.Builder.CreateUnreachable();
}

void CodeGenFunction::EmitEndEHSpec(const Decl *D) {
  if (!CGM.getLangOpts().CXXExceptions)
    return;

  const FunctionDecl* FD = dyn_cast_or_null<FunctionDecl>(D);
  if (!FD) {
    // Check if CapturedDecl is nothrow and pop terminate scope for it.
    if (const CapturedDecl* CD = dyn_cast_or_null<CapturedDecl>(D)) {
      if (CD->isNothrow()) {
        if (useMSVCXXNoexceptMetadata(*this))
          MSVCXXNoexcept = false;
        else if (!EHStack.empty())
          EHStack.popTerminate();
      }
    }
    return;
  }
  const FunctionProtoType *Proto = FD->getType()->getAs<FunctionProtoType>();
  if (!Proto)
    return;

  ExceptionSpecificationType EST = Proto->getExceptionSpecType();
  if (EST == EST_Dynamic ||
      (EST == EST_DynamicNone && !getLangOpts().CPlusPlus17)) {
    // TODO: Revisit exception specifications for the MS ABI.  There is a way to
    // encode these in an object file but MSVC doesn't do anything with it.
    if (getTarget().getCXXABI().isMicrosoft())
      return;
    // In wasm we currently treat 'throw()' in the same way as 'noexcept'. In
    // case of throw with types, we ignore it and print a warning for now.
    // TODO Correctly handle exception specification in wasm
    if (CGM.getCodeGenOpts().hasWasmExceptions()) {
      if (EST == EST_DynamicNone)
        EHStack.popTerminate();
      return;
    }
    EHFilterScope &filterScope = cast<EHFilterScope>(*EHStack.begin());
    emitFilterDispatchBlock(*this, filterScope);
    EHStack.popFilter();
  } else if (Proto->canThrow() == CT_Cannot) {
    if (EST == EST_NoThrow && getTarget().getCXXABI().isMicrosoft())
      return;
    if (useMSVCXXNoexceptMetadata(*this))
      MSVCXXNoexcept = false;
    else if (!EHStack.empty())
      // The stack can be empty under asynchronous exceptions.
      EHStack.popTerminate();
  }
}

namespace {
struct EmitSEHTryScopeEnd final : EHScopeStack::Cleanup {
  void Emit(CodeGenFunction &CGF, Flags F) override {
    if (CGF.HaveInsertPoint() && CGF.getInvokeDest())
      CGF.EmitSehTryScopeEnd();
  }
};
} // end anonymous namespace

void CodeGenFunction::EmitCXXTryStmt(const CXXTryStmt &S) {
  const llvm::Triple &T = Target.getTriple();
  // If we encounter a try statement on in an OpenMP target region offloaded to
  // a GPU, we treat it as a basic block.
  const bool IsTargetDevice =
      (CGM.getLangOpts().OpenMPIsTargetDevice && T.isGPU());
  if (!IsTargetDevice)
    EnterCXXTryStmt(S);
  EmitStmt(S.getTryBlock());
  if (!IsTargetDevice)
    ExitCXXTryStmt(S);
}

void CodeGenFunction::EnterCXXTryStmt(const CXXTryStmt &S, bool IsFnTryBlock) {
  // HIPStdPar device compilation emits unannotated host functions and removes
  // the ones that are not reachable from an accelerator kernel in the middle
  // end. Device code generation otherwise drops the EH representation of
  // a try statement, so preserving an unsupported-operation marker for the
  // accelerator code selection pass to diagnose if this function is reachable.
  if (CGM.getLangOpts().HIPStdPar && CGM.getLangOpts().CUDAIsDevice) {
    constexpr llvm::StringLiteral MarkerName =
        "__CXX_EXCEPTION__hipstdpar_unsupported";
    llvm::FunctionType *MarkerTy =
        llvm::FunctionType::get(VoidTy, /*isVarArg=*/false);
    llvm::FunctionCallee Marker =
        CGM.getModule().getOrInsertFunction(MarkerName, MarkerTy);
    Builder.CreateCall(Marker);
  }

  unsigned NumHandlers = S.getNumHandlers();
  EHCatchScope *CatchScope = EHStack.pushCatch(NumHandlers);

  for (unsigned I = 0; I != NumHandlers; ++I) {
    const CXXCatchStmt *C = S.getHandler(I);

    llvm::BasicBlock *Handler = createBasicBlock("catch");
    if (C->getExceptionDecl()) {
      // FIXME: Dropping the reference type on the type into makes it
      // impossible to correctly implement catch-by-reference
      // semantics for pointers.  Unfortunately, this is what all
      // existing compilers do, and it's not clear that the standard
      // personality routine is capable of doing this right.  See C++ DR 388:
      //   http://www.open-std.org/jtc1/sc22/wg21/docs/cwg_active.html#388
      Qualifiers CaughtTypeQuals;
      QualType CaughtType = CGM.getContext().getUnqualifiedArrayType(
          C->getCaughtType().getNonReferenceType(), CaughtTypeQuals);

      CatchTypeInfo TypeInfo{nullptr, 0};
      if (CaughtType->isObjCObjectPointerType())
        TypeInfo.RTTI = CGM.getObjCRuntime().GetEHType(CaughtType);
      else
        TypeInfo = CGM.getCXXABI().getAddrOfCXXCatchHandlerType(
            CaughtType, C->getCaughtType());
      CatchScope->setHandler(I, TypeInfo, Handler);
    } else {
      // No exception decl indicates '...', a catch-all.
      CatchScope->setHandler(I, CGM.getCXXABI().getCatchAllTypeInfo(), Handler);
    }
  }
  // Under async exceptions (/EHa), any C++ try block — whether catch(...) or a
  // typed catch (reachable via _set_se_translator) — can catch hardware faults.
  // Mark the scope with seh.try.begin and push a normal-only cleanup so every
  // normal exit edge leaving the try (fallthrough, goto, break, continue,
  // return) emits llvm.seh.try.end() before popping the catch scope.
  if (getLangOpts().EHAsynch) {
    if (HaveInsertPoint())
      EmitSehTryScopeBegin();
    EHStack.pushCleanup<EmitSEHTryScopeEnd>(NormalCleanup);
  }
}

llvm::BasicBlock *
CodeGenFunction::getEHDispatchBlock(EHScopeStack::stable_iterator si) {
  if (getEHPersonality(*this).usesFuncletPads())
    return getFuncletEHDispatchBlock(si);

  // The dispatch block for the end of the scope chain is a block that
  // just resumes unwinding.
  if (si == EHStack.stable_end())
    return getEHResumeBlock(true);

  // Otherwise, we should look at the actual scope.
  EHScope &scope = *EHStack.find(si);

  llvm::BasicBlock *dispatchBlock = scope.getCachedEHDispatchBlock();
  if (!dispatchBlock) {
    switch (scope.getKind()) {
    case EHScope::Catch: {
      // Apply a special case to a single catch-all.
      EHCatchScope &catchScope = cast<EHCatchScope>(scope);
      if (catchScope.getNumHandlers() == 1 &&
          catchScope.getHandler(0).isCatchAll()) {
        dispatchBlock = catchScope.getHandler(0).Block;

      // Otherwise, make a dispatch block.
      } else {
        dispatchBlock = createBasicBlock("catch.dispatch");
      }
      break;
    }

    case EHScope::Cleanup:
      dispatchBlock = createBasicBlock("ehcleanup");
      break;

    case EHScope::Filter:
      dispatchBlock = createBasicBlock("filter.dispatch");
      break;

    case EHScope::Terminate:
      dispatchBlock = getTerminateHandler();
      break;
    }
    scope.setCachedEHDispatchBlock(dispatchBlock);
  }
  return dispatchBlock;
}

llvm::BasicBlock *
CodeGenFunction::getFuncletEHDispatchBlock(EHScopeStack::stable_iterator SI) {
  // Returning nullptr indicates that the previous dispatch block should unwind
  // to caller.
  if (SI == EHStack.stable_end())
    return nullptr;

  // Otherwise, we should look at the actual scope.
  EHScope &EHS = *EHStack.find(SI);

  llvm::BasicBlock *DispatchBlock = EHS.getCachedEHDispatchBlock();
  if (DispatchBlock)
    return DispatchBlock;

  if (EHS.getKind() == EHScope::Terminate)
    DispatchBlock = getTerminateFunclet();
  else
    DispatchBlock = createBasicBlock();

  switch (EHS.getKind()) {
  case EHScope::Catch:
    DispatchBlock->setName("catch.dispatch");
    break;

  case EHScope::Cleanup:
    DispatchBlock->setName("ehcleanup");
    break;

  case EHScope::Filter:
    llvm_unreachable("exception specifications not handled yet!");

  case EHScope::Terminate:
    DispatchBlock->setName("terminate");
    break;
  }
  EHS.setCachedEHDispatchBlock(DispatchBlock);
  return DispatchBlock;
}

/// Check whether this is a non-EH scope, i.e. a scope which doesn't
/// affect exception handling.  Currently, the only non-EH scopes are
/// normal-only cleanup scopes.
static bool isNonEHScope(const EHScope &S) {
  switch (S.getKind()) {
  case EHScope::Cleanup:
    return !cast<EHCleanupScope>(S).isEHCleanup();
  case EHScope::Filter:
  case EHScope::Catch:
  case EHScope::Terminate:
    return false;
  }

  llvm_unreachable("Invalid EHScope Kind!");
}

llvm::BasicBlock *CodeGenFunction::getInvokeDestImpl() {
  assert(EHStack.requiresLandingPad());
  assert(!EHStack.empty());

  // If exceptions are disabled/ignored and SEH is not in use, then there is no
  // invoke destination. SEH "works" even if exceptions are off. In practice,
  // this means that C++ destructors and other EH cleanups don't run, which is
  // consistent with MSVC's behavior, except in the presence of -EHa
  const LangOptions &LO = CGM.getLangOpts();
  if (!LO.Exceptions || LO.IgnoreExceptions) {
    if (!LO.Borland && !LO.MicrosoftExt)
      return nullptr;
    if (!currentFunctionUsesSEHTry())
      return nullptr;
  }

  // CUDA device code doesn't have exceptions.
  if (LO.CUDA && LO.CUDAIsDevice)
    return nullptr;

  // Check the innermost scope for a cached landing pad.  If this is
  // a non-EH cleanup, we'll check enclosing scopes in EmitLandingPad.
  llvm::BasicBlock *LP = EHStack.begin()->getCachedLandingPad();
  if (LP) return LP;

  const EHPersonality &Personality = getEHPersonality(*this);

  if (!CurFn->hasPersonalityFn())
    CurFn->setPersonalityFn(getOpaquePersonalityFn(CGM, Personality));

  if (Personality.usesFuncletPads()) {
    // We don't need separate landing pads in the funclet model.
    LP = getEHDispatchBlock(EHStack.getInnermostEHScope());
  } else {
    // Build the landing pad for this scope.
    LP = EmitLandingPad();
  }

  assert(LP);

  // Cache the landing pad on the innermost scope.  If this is a
  // non-EH scope, cache the landing pad on the enclosing scope, too.
  for (EHScopeStack::iterator ir = EHStack.begin(); true; ++ir) {
    ir->setCachedLandingPad(LP);
    if (!isNonEHScope(*ir)) break;
  }

  return LP;
}

llvm::BasicBlock *CodeGenFunction::EmitLandingPad() {
  assert(EHStack.requiresLandingPad());
  assert(!CGM.getLangOpts().IgnoreExceptions &&
         "LandingPad should not be emitted when -fignore-exceptions are in "
         "effect.");
  EHScope &innermostEHScope = *EHStack.find(EHStack.getInnermostEHScope());
  switch (innermostEHScope.getKind()) {
  case EHScope::Terminate:
    return getTerminateLandingPad();

  case EHScope::Catch:
  case EHScope::Cleanup:
  case EHScope::Filter:
    if (llvm::BasicBlock *lpad = innermostEHScope.getCachedLandingPad())
      return lpad;
  }

  // Save the current IR generation state.
  CGBuilderTy::InsertPoint savedIP = Builder.saveAndClearIP();
  auto DL = ApplyDebugLocation::CreateDefaultArtificial(*this, CurEHLocation);

  // Create and configure the landing pad.
  llvm::BasicBlock *lpad = createBasicBlock("lpad");
  EmitBlock(lpad);

  llvm::LandingPadInst *LPadInst =
      Builder.CreateLandingPad(llvm::StructType::get(Int8PtrTy, Int32Ty), 0);

  llvm::Value *LPadExn = Builder.CreateExtractValue(LPadInst, 0);
  Builder.CreateStore(LPadExn, getExceptionSlot());
  llvm::Value *LPadSel = Builder.CreateExtractValue(LPadInst, 1);
  Builder.CreateStore(LPadSel, getEHSelectorSlot());

  // Save the exception pointer.  It's safe to use a single exception
  // pointer per function because EH cleanups can never have nested
  // try/catches.
  // Build the landingpad instruction.

  // Accumulate all the handlers in scope.
  bool hasCatchAll = false;
  bool hasCleanup = false;
  bool hasFilter = false;
  SmallVector<llvm::Value*, 4> filterTypes;
  llvm::SmallPtrSet<llvm::Value*, 4> catchTypes;
  for (EHScopeStack::iterator I = EHStack.begin(), E = EHStack.end(); I != E;
       ++I) {

    switch (I->getKind()) {
    case EHScope::Cleanup:
      // If we have a cleanup, remember that.
      hasCleanup = (hasCleanup || cast<EHCleanupScope>(*I).isEHCleanup());
      continue;

    case EHScope::Filter: {
      assert(I.next() == EHStack.end() && "EH filter is not end of EH stack");
      assert(!hasCatchAll && "EH filter reached after catch-all");

      // Filter scopes get added to the landingpad in weird ways.
      EHFilterScope &filter = cast<EHFilterScope>(*I);
      hasFilter = true;

      // Add all the filter values.
      for (unsigned i = 0, e = filter.getNumFilters(); i != e; ++i)
        filterTypes.push_back(filter.getFilter(i));
      goto done;
    }

    case EHScope::Terminate:
      // Terminate scopes are basically catch-alls.
      assert(!hasCatchAll);
      hasCatchAll = true;
      goto done;

    case EHScope::Catch:
      break;
    }

    EHCatchScope &catchScope = cast<EHCatchScope>(*I);
    for (unsigned hi = 0, he = catchScope.getNumHandlers(); hi != he; ++hi) {
      EHCatchScope::Handler handler = catchScope.getHandler(hi);
      assert(handler.Type.Flags == 0 &&
             "landingpads do not support catch handler flags");

      // If this is a catch-all, register that and abort.
      if (!handler.Type.RTTI) {
        assert(!hasCatchAll);
        hasCatchAll = true;
        goto done;
      }

      // Check whether we already have a handler for this type.
      if (catchTypes.insert(handler.Type.RTTI).second)
        // If not, add it directly to the landingpad.
        LPadInst->addClause(handler.Type.RTTI);
    }
  }

 done:
  // If we have a catch-all, add null to the landingpad.
  assert(!(hasCatchAll && hasFilter));
  if (hasCatchAll) {
    LPadInst->addClause(getCatchAllValue(*this));

  // If we have an EH filter, we need to add those handlers in the
  // right place in the landingpad, which is to say, at the end.
  } else if (hasFilter) {
    // Create a filter expression: a constant array indicating which filter
    // types there are. The personality routine only lands here if the filter
    // doesn't match.
    SmallVector<llvm::Constant*, 8> Filters;
    llvm::ArrayType *AType =
      llvm::ArrayType::get(!filterTypes.empty() ?
                             filterTypes[0]->getType() : Int8PtrTy,
                           filterTypes.size());

    for (llvm::Value *filterType : filterTypes)
      Filters.push_back(cast<llvm::Constant>(filterType));
    llvm::Constant *FilterArray = llvm::ConstantArray::get(AType, Filters);
    LPadInst->addClause(FilterArray);

    // Also check whether we need a cleanup.
    if (hasCleanup)
      LPadInst->setCleanup(true);

  // Otherwise, signal that we at least have cleanups.
  } else if (hasCleanup) {
    LPadInst->setCleanup(true);
  }

  assert((LPadInst->getNumClauses() > 0 || LPadInst->isCleanup()) &&
         "landingpad instruction has no clauses!");

  // Tell the backend how to generate the landing pad.
  Builder.CreateBr(getEHDispatchBlock(EHStack.getInnermostEHScope()));

  // Restore the old IR generation state.
  Builder.restoreIP(savedIP);

  return lpad;
}

static void emitCatchPadBlock(CodeGenFunction &CGF, EHCatchScope &CatchScope) {
  llvm::BasicBlock *DispatchBlock = CatchScope.getCachedEHDispatchBlock();
  assert(DispatchBlock);

  CGBuilderTy::InsertPoint SavedIP = CGF.Builder.saveIP();
  CGF.EmitBlockAfterUses(DispatchBlock);

  llvm::Value *ParentPad = CGF.CurrentFuncletPad;
  if (!ParentPad)
    ParentPad = llvm::ConstantTokenNone::get(CGF.getLLVMContext());
  llvm::BasicBlock *UnwindBB =
      CGF.getEHDispatchBlock(CatchScope.getEnclosingEHScope());

  unsigned NumHandlers = CatchScope.getNumHandlers();
  llvm::CatchSwitchInst *CatchSwitch =
      CGF.Builder.CreateCatchSwitch(ParentPad, UnwindBB, NumHandlers);

  // Test against each of the exception types we claim to catch.
  for (unsigned I = 0; I < NumHandlers; ++I) {
    const EHCatchScope::Handler &Handler = CatchScope.getHandler(I);

    CatchTypeInfo TypeInfo = Handler.Type;
    if (!TypeInfo.RTTI)
      TypeInfo.RTTI = llvm::Constant::getNullValue(CGF.VoidPtrTy);

    CGF.Builder.SetInsertPoint(Handler.Block);

    if (getEHPersonality(CGF).isMSVCXXPersonality()) {
      CGF.Builder.CreateCatchPad(
          CatchSwitch, {TypeInfo.RTTI, CGF.Builder.getInt32(TypeInfo.Flags),
                        llvm::Constant::getNullValue(CGF.VoidPtrTy)});
    } else {
      CGF.Builder.CreateCatchPad(CatchSwitch, {TypeInfo.RTTI});
    }

    CatchSwitch->addHandler(Handler.Block);
  }
  CGF.Builder.restoreIP(SavedIP);
}

// Wasm uses Windows-style EH instructions, but it merges all catch clauses into
// one big catchpad, within which we use Itanium's landingpad-style selector
// comparison instructions.
static void emitWasmCatchPadBlock(CodeGenFunction &CGF,
                                  EHCatchScope &CatchScope) {
  llvm::BasicBlock *DispatchBlock = CatchScope.getCachedEHDispatchBlock();
  assert(DispatchBlock);

  CGBuilderTy::InsertPoint SavedIP = CGF.Builder.saveIP();
  CGF.EmitBlockAfterUses(DispatchBlock);

  llvm::Value *ParentPad = CGF.CurrentFuncletPad;
  if (!ParentPad)
    ParentPad = llvm::ConstantTokenNone::get(CGF.getLLVMContext());
  llvm::BasicBlock *UnwindBB =
      CGF.getEHDispatchBlock(CatchScope.getEnclosingEHScope());

  unsigned NumHandlers = CatchScope.getNumHandlers();
  llvm::CatchSwitchInst *CatchSwitch =
      CGF.Builder.CreateCatchSwitch(ParentPad, UnwindBB, NumHandlers);

  // We don't use a landingpad instruction, so generate intrinsic calls to
  // provide exception and selector values.
  llvm::BasicBlock *WasmCatchStartBlock = CGF.createBasicBlock("catch.start");
  CatchSwitch->addHandler(WasmCatchStartBlock);
  CGF.EmitBlockAfterUses(WasmCatchStartBlock);

  // Create a catchpad instruction.
  SmallVector<llvm::Value *, 4> CatchTypes;
  for (unsigned I = 0, E = NumHandlers; I < E; ++I) {
    const EHCatchScope::Handler &Handler = CatchScope.getHandler(I);
    CatchTypeInfo TypeInfo = Handler.Type;
    if (!TypeInfo.RTTI)
      TypeInfo.RTTI = llvm::Constant::getNullValue(CGF.VoidPtrTy);
    CatchTypes.push_back(TypeInfo.RTTI);
  }
  auto *CPI = CGF.Builder.CreateCatchPad(CatchSwitch, CatchTypes);

  // Create calls to wasm.get.exception and wasm.get.ehselector intrinsics.
  // Before they are lowered appropriately later, they provide values for the
  // exception and selector.
  llvm::Function *GetExnFn =
      CGF.CGM.getIntrinsic(llvm::Intrinsic::wasm_get_exception);
  llvm::Function *GetSelectorFn =
      CGF.CGM.getIntrinsic(llvm::Intrinsic::wasm_get_ehselector);
  llvm::CallInst *Exn = CGF.Builder.CreateCall(GetExnFn, CPI);
  CGF.Builder.CreateStore(Exn, CGF.getExceptionSlot());
  llvm::CallInst *Selector = CGF.Builder.CreateCall(GetSelectorFn, CPI);

  llvm::Function *TypeIDFn =
      CGF.CGM.getIntrinsic(llvm::Intrinsic::eh_typeid_for, {CGF.VoidPtrTy});

  // If there's only a single catch-all, branch directly to its handler.
  if (CatchScope.getNumHandlers() == 1 &&
      CatchScope.getHandler(0).isCatchAll()) {
    CGF.Builder.CreateBr(CatchScope.getHandler(0).Block);
    CGF.Builder.restoreIP(SavedIP);
    return;
  }

  // Test against each of the exception types we claim to catch.
  for (unsigned I = 0, E = NumHandlers;; ++I) {
    assert(I < E && "ran off end of handlers!");
    const EHCatchScope::Handler &Handler = CatchScope.getHandler(I);
    CatchTypeInfo TypeInfo = Handler.Type;
    if (!TypeInfo.RTTI)
      TypeInfo.RTTI = llvm::Constant::getNullValue(CGF.VoidPtrTy);

    // Figure out the next block.
    llvm::BasicBlock *NextBlock;

    bool EmitNextBlock = false, NextIsEnd = false;

    // If this is the last handler, we're at the end, and the next block is a
    // block that contains a call to the rethrow function, so we can unwind to
    // the enclosing EH scope. The call itself will be generated later.
    if (I + 1 == E) {
      NextBlock = CGF.createBasicBlock("rethrow");
      EmitNextBlock = true;
      NextIsEnd = true;

      // If the next handler is a catch-all, we're at the end, and the
      // next block is that handler.
    } else if (CatchScope.getHandler(I + 1).isCatchAll()) {
      NextBlock = CatchScope.getHandler(I + 1).Block;
      NextIsEnd = true;

      // Otherwise, we're not at the end and we need a new block.
    } else {
      NextBlock = CGF.createBasicBlock("catch.fallthrough");
      EmitNextBlock = true;
    }

    // Figure out the catch type's index in the LSDA's type table.
    llvm::CallInst *TypeIndex = CGF.Builder.CreateCall(TypeIDFn, TypeInfo.RTTI);

    llvm::Value *MatchesTypeIndex =
        CGF.Builder.CreateICmpEQ(Selector, TypeIndex, "matches");
    CGF.Builder.CreateCondBr(MatchesTypeIndex, Handler.Block, NextBlock);

    if (EmitNextBlock)
      CGF.EmitBlock(NextBlock);
    if (NextIsEnd)
      break;
  }

  CGF.Builder.restoreIP(SavedIP);
}

/// Emit the structure of the dispatch block for the given catch scope.
/// It is an invariant that the dispatch block already exists.
static void emitCatchDispatchBlock(CodeGenFunction &CGF,
                                   EHCatchScope &catchScope) {
  if (getEHPersonality(CGF).isWasmPersonality())
    return emitWasmCatchPadBlock(CGF, catchScope);
  if (getEHPersonality(CGF).usesFuncletPads())
    return emitCatchPadBlock(CGF, catchScope);

  llvm::BasicBlock *dispatchBlock = catchScope.getCachedEHDispatchBlock();
  assert(dispatchBlock);

  // If there's only a single catch-all, getEHDispatchBlock returned
  // that catch-all as the dispatch block.
  if (catchScope.getNumHandlers() == 1 &&
      catchScope.getHandler(0).isCatchAll()) {
    assert(dispatchBlock == catchScope.getHandler(0).Block);
    return;
  }

  CGBuilderTy::InsertPoint savedIP = CGF.Builder.saveIP();
  CGF.EmitBlockAfterUses(dispatchBlock);

  // Select the right handler.
  llvm::Function *llvm_eh_typeid_for =
      CGF.CGM.getIntrinsic(llvm::Intrinsic::eh_typeid_for, {CGF.VoidPtrTy});
  llvm::Type *argTy = llvm_eh_typeid_for->getArg(0)->getType();

  // Load the selector value.
  llvm::Value *selector = CGF.getSelectorFromSlot();

  // Test against each of the exception types we claim to catch.
  for (unsigned i = 0, e = catchScope.getNumHandlers(); ; ++i) {
    assert(i < e && "ran off end of handlers!");
    const EHCatchScope::Handler &handler = catchScope.getHandler(i);

    llvm::Value *typeValue = handler.Type.RTTI;
    assert(handler.Type.Flags == 0 &&
           "landingpads do not support catch handler flags");
    assert(typeValue && "fell into catch-all case!");
    // With opaque ptrs, only the address space can be a mismatch.
    if (typeValue->getType() != argTy)
      typeValue = CGF.performAddrSpaceCast(typeValue, argTy);

    // Figure out the next block.
    bool nextIsEnd;
    llvm::BasicBlock *nextBlock;

    // If this is the last handler, we're at the end, and the next
    // block is the block for the enclosing EH scope.
    if (i + 1 == e) {
      nextBlock = CGF.getEHDispatchBlock(catchScope.getEnclosingEHScope());
      nextIsEnd = true;

    // If the next handler is a catch-all, we're at the end, and the
    // next block is that handler.
    } else if (catchScope.getHandler(i+1).isCatchAll()) {
      nextBlock = catchScope.getHandler(i+1).Block;
      nextIsEnd = true;

    // Otherwise, we're not at the end and we need a new block.
    } else {
      nextBlock = CGF.createBasicBlock("catch.fallthrough");
      nextIsEnd = false;
    }

    // Figure out the catch type's index in the LSDA's type table.
    llvm::CallInst *typeIndex =
      CGF.Builder.CreateCall(llvm_eh_typeid_for, typeValue);

    llvm::Value *matchesTypeIndex =
      CGF.Builder.CreateICmpEQ(selector, typeIndex, "matches");
    CGF.Builder.CreateCondBr(matchesTypeIndex, handler.Block, nextBlock);

    // If the next handler is a catch-all, we're completely done.
    if (nextIsEnd) {
      CGF.Builder.restoreIP(savedIP);
      return;
    }
    // Otherwise we need to emit and continue at that block.
    CGF.EmitBlock(nextBlock);
  }
}

void CodeGenFunction::popCatchScope() {
  EHCatchScope &catchScope = cast<EHCatchScope>(*EHStack.begin());
  if (catchScope.hasEHBranches())
    emitCatchDispatchBlock(*this, catchScope);
  EHStack.popCatch();
}

void CodeGenFunction::WasmEmitFallthroughRethrow(
    llvm::BasicBlock *WasmCatchStartBlock) {
  assert(WasmCatchStartBlock);
  // Navigate for the "rethrow" block. For CXX exceptions this was created in
  // emitWasmCatchPadBlock(). Wasm uses landingpad-style conditional branches
  // to compare selectors, so we follow the false destination for each of the
  // cond branches to reach the rethrow block.
  llvm::BasicBlock *RethrowBlock = WasmCatchStartBlock;
  while (llvm::Instruction *TI = RethrowBlock->getTerminatorOrNull())
    RethrowBlock = cast<llvm::CondBrInst>(TI)->getSuccessor(1);
  assert(RethrowBlock != WasmCatchStartBlock && RethrowBlock->empty());
  Builder.SetInsertPoint(RethrowBlock);
  llvm::Function *RethrowInCatchFn =
      CGM.getIntrinsic(llvm::Intrinsic::wasm_rethrow);
  EmitNoreturnRuntimeCallOrInvoke(RethrowInCatchFn, {});
}

void CodeGenFunction::ExitCXXTryStmt(const CXXTryStmt &S, bool IsFnTryBlock) {
  unsigned NumHandlers = S.getNumHandlers();
  if (getLangOpts().EHAsynch) {
    // Emit llvm.seh.try.end() on every normal exit edge leaving the try body
    // before popping the catch scope.
    PopCleanupBlock();
  }
  EHCatchScope &CatchScope = cast<EHCatchScope>(*EHStack.begin());
  assert(CatchScope.getNumHandlers() == NumHandlers);
  llvm::BasicBlock *DispatchBlock = CatchScope.getCachedEHDispatchBlock();

  // If the catch was not required, bail out now.
  if (!CatchScope.hasEHBranches()) {
    CatchScope.clearHandlerBlocks();
    EHStack.popCatch();
    return;
  }

  // Emit the structure of the EH dispatch for this catch.
  emitCatchDispatchBlock(*this, CatchScope);

  // Copy the handler blocks off before we pop the EH stack.  Emitting
  // the handlers might scribble on this memory.
  SmallVector<EHCatchScope::Handler, 8> Handlers(
      CatchScope.begin(), CatchScope.begin() + NumHandlers);

  EHStack.popCatch();

  // The fall-through block.
  llvm::BasicBlock *ContBB = createBasicBlock("try.cont");

  // We just emitted the body of the try; jump to the continue block.
  if (HaveInsertPoint())
    Builder.CreateBr(ContBB);

  // Determine if we need an implicit rethrow for all these catch handlers;
  // see the comment below.
  bool doImplicitRethrow = false;
  if (IsFnTryBlock)
    doImplicitRethrow = isa<CXXDestructorDecl>(CurCodeDecl) ||
                        isa<CXXConstructorDecl>(CurCodeDecl);

  // Wasm uses Windows-style EH instructions, but merges all catch clauses into
  // one big catchpad. So we save the old funclet pad here before we traverse
  // each catch handler.
  SaveAndRestore RestoreCurrentFuncletPad(CurrentFuncletPad);
  llvm::BasicBlock *WasmCatchStartBlock = nullptr;
  if (getEHPersonality(*this).isWasmPersonality()) {
    auto *CatchSwitch =
        cast<llvm::CatchSwitchInst>(DispatchBlock->getFirstNonPHIIt());
    WasmCatchStartBlock = CatchSwitch->hasUnwindDest()
                              ? CatchSwitch->getSuccessor(1)
                              : CatchSwitch->getSuccessor(0);
    auto *CPI =
        cast<llvm::CatchPadInst>(WasmCatchStartBlock->getFirstNonPHIIt());
    CurrentFuncletPad = CPI;
  }

  // Perversely, we emit the handlers backwards precisely because we
  // want them to appear in source order.  In all of these cases, the
  // catch block will have exactly one predecessor, which will be a
  // particular block in the catch dispatch.  However, in the case of
  // a catch-all, one of the dispatch blocks will branch to two
  // different handlers, and EmitBlockAfterUses will cause the second
  // handler to be moved before the first.
  bool HasCatchAll = false;
  for (unsigned I = NumHandlers; I != 0; --I) {
    HasCatchAll |= Handlers[I - 1].isCatchAll();
    llvm::BasicBlock *CatchBlock = Handlers[I-1].Block;
    EmitBlockAfterUses(CatchBlock);

    // Catch the exception if this isn't a catch-all.
    const CXXCatchStmt *C = S.getHandler(I-1);

    ApplyDebugLocation DebugLoc = ApplyDebugLocation::CreateDefaultArtificial(
        *this, C->getHandlerBlock()->getBeginLoc());

    // Enter a cleanup scope, including the catch variable and the
    // end-catch.
    RunCleanupsScope CatchScope(*this);

    // Initialize the catch variable and set up the cleanups.
    SaveAndRestore RestoreCurrentFuncletPad(CurrentFuncletPad);
    CGM.getCXXABI().emitBeginCatch(*this, C);

    // Emit the PGO counter increment.
    incrementProfileCounter(C);

    // Perform the body of the catch.
    EmitStmt(C->getHandlerBlock());

    // [except.handle]p11:
    //   The currently handled exception is rethrown if control
    //   reaches the end of a handler of the function-try-block of a
    //   constructor or destructor.

    // It is important that we only do this on fallthrough and not on
    // return.  Note that it's illegal to put a return in a
    // constructor function-try-block's catch handler (p14), so this
    // really only applies to destructors.
    if (doImplicitRethrow && HaveInsertPoint()) {
      CGM.getCXXABI().emitRethrow(*this, /*isNoReturn*/false);
      Builder.CreateUnreachable();
      Builder.ClearInsertionPoint();
    }

    // Fall out through the catch cleanups.
    CatchScope.ForceCleanup();

    // Branch out of the try.
    if (HaveInsertPoint())
      Builder.CreateBr(ContBB);
  }

  if (getEHPersonality(*this).isWasmPersonality() && !HasCatchAll) {
    WasmEmitFallthroughRethrow(WasmCatchStartBlock);
  }

  EmitBlock(ContBB);
  incrementProfileCounter(&S);
}

namespace {
  struct CallEndCatchForFinally final : EHScopeStack::Cleanup {
    llvm::Value *ForEHVar;
    llvm::FunctionCallee EndCatchFn;
    CallEndCatchForFinally(llvm::Value *ForEHVar,
                           llvm::FunctionCallee EndCatchFn)
        : ForEHVar(ForEHVar), EndCatchFn(EndCatchFn) {}

    void Emit(CodeGenFunction &CGF, Flags flags) override {
      llvm::BasicBlock *EndCatchBB = CGF.createBasicBlock("finally.endcatch");
      llvm::BasicBlock *CleanupContBB =
        CGF.createBasicBlock("finally.cleanup.cont");

      llvm::Value *ShouldEndCatch =
        CGF.Builder.CreateFlagLoad(ForEHVar, "finally.endcatch");
      CGF.Builder.CreateCondBr(ShouldEndCatch, EndCatchBB, CleanupContBB);
      CGF.EmitBlock(EndCatchBB);
      CGF.EmitRuntimeCallOrInvoke(EndCatchFn); // catch-all, so might throw
      CGF.EmitBlock(CleanupContBB);
    }
  };

  struct PerformFinally final : EHScopeStack::Cleanup {
    const Stmt *Body;
    llvm::Value *ForEHVar;
    llvm::FunctionCallee EndCatchFn;
    llvm::FunctionCallee RethrowFn;
    llvm::Value *SavedExnVar;

    PerformFinally(const Stmt *Body, llvm::Value *ForEHVar,
                   llvm::FunctionCallee EndCatchFn,
                   llvm::FunctionCallee RethrowFn, llvm::Value *SavedExnVar)
        : Body(Body), ForEHVar(ForEHVar), EndCatchFn(EndCatchFn),
          RethrowFn(RethrowFn), SavedExnVar(SavedExnVar) {}

    void Emit(CodeGenFunction &CGF, Flags flags) override {
      // Enter a cleanup to call the end-catch function if one was provided.
      if (EndCatchFn)
        CGF.EHStack.pushCleanup<CallEndCatchForFinally>(NormalAndEHCleanup,
                                                        ForEHVar, EndCatchFn);

      // Save the current cleanup destination in case there are
      // cleanups in the finally block.
      llvm::Value *SavedCleanupDest =
        CGF.Builder.CreateLoad(CGF.getNormalCleanupDestSlot(),
                               "cleanup.dest.saved");

      // Emit the finally block.
      CGF.EmitStmt(Body);

      // If the end of the finally is reachable, check whether this was
      // for EH.  If so, rethrow.
      if (CGF.HaveInsertPoint()) {
        llvm::BasicBlock *RethrowBB = CGF.createBasicBlock("finally.rethrow");
        llvm::BasicBlock *ContBB = CGF.createBasicBlock("finally.cont");

        llvm::Value *ShouldRethrow =
          CGF.Builder.CreateFlagLoad(ForEHVar, "finally.shouldthrow");
        CGF.Builder.CreateCondBr(ShouldRethrow, RethrowBB, ContBB);

        CGF.EmitBlock(RethrowBB);
        if (SavedExnVar) {
          CGF.EmitNoreturnRuntimeCallOrInvoke(
              RethrowFn,
              {CGF.Builder.CreateAlignedLoad(CGF.Int8PtrTy, SavedExnVar,
                                             CGF.getPointerAlign())});
        } else {
          CGF.EmitNoreturnRuntimeCallOrInvoke(RethrowFn, {});
        }

        CGF.EmitBlock(ContBB);

        // Restore the cleanup destination.
        CGF.Builder.CreateStore(SavedCleanupDest,
                                CGF.getNormalCleanupDestSlot());
      }

      // Leave the end-catch cleanup.  As an optimization, pretend that
      // the fallthrough path was inaccessible; we've dynamically proven
      // that we're not in the EH case along that path.
      if (EndCatchFn) {
        CGBuilderTy::InsertPoint SavedIP = CGF.Builder.saveAndClearIP();
        CGF.PopCleanupBlock();
        CGF.Builder.restoreIP(SavedIP);
      }

      // Now make sure we actually have an insertion point or the
      // cleanup gods will hate us.
      CGF.EnsureInsertPoint();
    }
  };
} // end anonymous namespace

/// Enters a finally block for an implementation using zero-cost
/// exceptions.  This is mostly general, but hard-codes some
/// language/ABI-specific behavior in the catch-all sections.
void CodeGenFunction::FinallyInfo::enter(CodeGenFunction &CGF, const Stmt *body,
                                         llvm::FunctionCallee beginCatchFn,
                                         llvm::FunctionCallee endCatchFn,
                                         llvm::FunctionCallee rethrowFn) {
  assert((!!beginCatchFn) == (!!endCatchFn) &&
         "begin/end catch functions not paired");
  assert(rethrowFn && "rethrow function is required");

  BeginCatchFn = beginCatchFn;

  // The rethrow function has one of the following two types:
  //   void (*)()
  //   void (*)(void*)
  // In the latter case we need to pass it the exception object.
  // But we can't use the exception slot because the @finally might
  // have a landing pad (which would overwrite the exception slot).
  llvm::FunctionType *rethrowFnTy = rethrowFn.getFunctionType();
  SavedExnVar = nullptr;
  if (rethrowFnTy->getNumParams())
    SavedExnVar = CGF.CreateTempAlloca(CGF.Int8PtrTy, "finally.exn");

  // A finally block is a statement which must be executed on any edge
  // out of a given scope.  Unlike a cleanup, the finally block may
  // contain arbitrary control flow leading out of itself.  In
  // addition, finally blocks should always be executed, even if there
  // are no catch handlers higher on the stack.  Therefore, we
  // surround the protected scope with a combination of a normal
  // cleanup (to catch attempts to break out of the block via normal
  // control flow) and an EH catch-all (semantically "outside" any try
  // statement to which the finally block might have been attached).
  // The finally block itself is generated in the context of a cleanup
  // which conditionally leaves the catch-all.

  // Jump destination for performing the finally block on an exception
  // edge.  We'll never actually reach this block, so unreachable is
  // fine.
  RethrowDest = CGF.getJumpDestInCurrentScope(CGF.getUnreachableBlock());

  // Whether the finally block is being executed for EH purposes.
  ForEHVar = CGF.CreateTempAlloca(CGF.Builder.getInt1Ty(), "finally.for-eh");
  CGF.Builder.CreateFlagStore(false, ForEHVar);

  // Enter a normal cleanup which will perform the @finally block.
  CGF.EHStack.pushCleanup<PerformFinally>(NormalCleanup, body,
                                          ForEHVar, endCatchFn,
                                          rethrowFn, SavedExnVar);

  // Enter a catch-all scope.
  llvm::BasicBlock *catchBB = CGF.createBasicBlock("finally.catchall");
  EHCatchScope *catchScope = CGF.EHStack.pushCatch(1);
  catchScope->setCatchAllHandler(0, catchBB);
}

void CodeGenFunction::FinallyInfo::exit(CodeGenFunction &CGF) {
  // Leave the finally catch-all.
  EHCatchScope &catchScope = cast<EHCatchScope>(*CGF.EHStack.begin());
  llvm::BasicBlock *catchBB = catchScope.getHandler(0).Block;

  llvm::BasicBlock *DispatchBlock = nullptr;
  if (catchScope.hasEHBranches())
    DispatchBlock = catchScope.getCachedEHDispatchBlock();
  CGF.popCatchScope();

  llvm::CatchPadInst *CPI = nullptr;

  // If there are any references to the catch-all block, emit it.
  if (catchBB->use_empty()) {
    delete catchBB;
  } else {
    SaveAndRestore RestoreCurrentFuncletPad(CGF.CurrentFuncletPad);
    if (getEHPersonality(CGF).isWasmPersonality() && DispatchBlock) {
      auto *CatchSwitch =
          cast<llvm::CatchSwitchInst>(DispatchBlock->getFirstNonPHIIt());
      llvm::BasicBlock *CatchStartBlock = CatchSwitch->hasUnwindDest()
                                              ? CatchSwitch->getSuccessor(1)
                                              : CatchSwitch->getSuccessor(0);
      CPI = cast<llvm::CatchPadInst>(CatchStartBlock->getFirstNonPHIIt());
      CGF.CurrentFuncletPad = CPI;
    }

    CGBuilderTy::InsertPoint savedIP = CGF.Builder.saveAndClearIP();
    CGF.EmitBlock(catchBB);

    if (CPI)
      CGF.EHStack.pushCleanup<CatchRetScope>(NormalCleanup, CPI);

    llvm::Value *exn = nullptr;

    // If there's a begin-catch function, call it.
    if (BeginCatchFn) {
      exn = CGF.getExceptionFromSlot();
      CGF.EmitNounwindRuntimeCall(BeginCatchFn, exn);
    }

    // If we need to remember the exception pointer to rethrow later, do so.
    if (SavedExnVar) {
      if (!exn) exn = CGF.getExceptionFromSlot();
      CGF.Builder.CreateAlignedStore(exn, SavedExnVar, CGF.getPointerAlign());
    }

    // Tell the cleanups in the finally block that we're do this for EH.
    CGF.Builder.CreateFlagStore(true, ForEHVar);

    // Thread a jump through the finally cleanup.
    CGF.EmitBranchThroughCleanup(RethrowDest);

    // The catchret must be emitted while the catchpad is active. The branch
    // through the finally cleanup is then resolved after leaving the catchpad.
    if (CPI)
      CGF.PopCleanupBlock();

    CGF.Builder.restoreIP(savedIP);
  }

  // Finally, leave the @finally cleanup.
  CGF.PopCleanupBlock();
}

llvm::BasicBlock *CodeGenFunction::getTerminateLandingPad() {
  if (TerminateLandingPad)
    return TerminateLandingPad;

  CGBuilderTy::InsertPoint SavedIP = Builder.saveAndClearIP();

  // This will get inserted at the end of the function.
  TerminateLandingPad = createBasicBlock("terminate.lpad");
  Builder.SetInsertPoint(TerminateLandingPad);

  // Tell the backend that this is a landing pad.
  const EHPersonality &Personality = getEHPersonality(*this);

  if (!CurFn->hasPersonalityFn())
    CurFn->setPersonalityFn(getOpaquePersonalityFn(CGM, Personality));

  llvm::LandingPadInst *LPadInst =
      Builder.CreateLandingPad(llvm::StructType::get(Int8PtrTy, Int32Ty), 0);
  LPadInst->addClause(getCatchAllValue(*this));

  llvm::Value *Exn = nullptr;
  if (getLangOpts().CPlusPlus)
    Exn = Builder.CreateExtractValue(LPadInst, 0);
  llvm::CallInst *terminateCall =
      CGM.getCXXABI().emitTerminateForUnexpectedException(*this, Exn);
  terminateCall->setDoesNotReturn();
  Builder.CreateUnreachable();

  // Restore the saved insertion state.
  Builder.restoreIP(SavedIP);

  return TerminateLandingPad;
}

llvm::BasicBlock *CodeGenFunction::getTerminateHandler() {
  if (TerminateHandler)
    return TerminateHandler;

  // Set up the terminate handler.  This block is inserted at the very
  // end of the function by FinishFunction.
  TerminateHandler = createBasicBlock("terminate.handler");
  CGBuilderTy::InsertPoint SavedIP = Builder.saveAndClearIP();
  Builder.SetInsertPoint(TerminateHandler);

  llvm::Value *Exn = nullptr;
  if (getLangOpts().CPlusPlus)
    Exn = getExceptionFromSlot();
  llvm::CallInst *terminateCall =
      CGM.getCXXABI().emitTerminateForUnexpectedException(*this, Exn);
  terminateCall->setDoesNotReturn();
  Builder.CreateUnreachable();

  // Restore the saved insertion state.
  Builder.restoreIP(SavedIP);

  return TerminateHandler;
}

llvm::BasicBlock *CodeGenFunction::getTerminateFunclet() {
  assert(getEHPersonality(*this).usesFuncletPads() &&
         "use getTerminateLandingPad for non-funclet EH");

  llvm::BasicBlock *&TerminateFunclet = TerminateFunclets[CurrentFuncletPad];
  if (TerminateFunclet)
    return TerminateFunclet;

  CGBuilderTy::InsertPoint SavedIP = Builder.saveAndClearIP();

  // Set up the terminate handler.  This block is inserted at the very
  // end of the function by FinishFunction.
  TerminateFunclet = createBasicBlock("terminate.handler");
  Builder.SetInsertPoint(TerminateFunclet);

  // Create the cleanuppad using the current parent pad as its token. Use 'none'
  // if this is a top-level terminate scope, which is the common case.
  SaveAndRestore RestoreCurrentFuncletPad(CurrentFuncletPad);
  llvm::Value *ParentPad = CurrentFuncletPad;
  if (!ParentPad)
    ParentPad = llvm::ConstantTokenNone::get(CGM.getLLVMContext());
  CurrentFuncletPad = Builder.CreateCleanupPad(ParentPad);

  // Emit the __std_terminate call.
  llvm::CallInst *terminateCall =
      CGM.getCXXABI().emitTerminateForUnexpectedException(*this, nullptr);
  terminateCall->setDoesNotReturn();
  Builder.CreateUnreachable();

  // Restore the saved insertion state.
  Builder.restoreIP(SavedIP);

  return TerminateFunclet;
}

llvm::BasicBlock *CodeGenFunction::getEHResumeBlock(bool isCleanup) {
  if (EHResumeBlock) return EHResumeBlock;

  CGBuilderTy::InsertPoint SavedIP = Builder.saveIP();

  // We emit a jump to a notional label at the outermost unwind state.
  EHResumeBlock = createBasicBlock("eh.resume");
  Builder.SetInsertPoint(EHResumeBlock);

  const EHPersonality &Personality = getEHPersonality(*this);

  // This can always be a call because we necessarily didn't find
  // anything on the EH stack which needs our help.
  const char *RethrowName = Personality.CatchallRethrowFn;
  if (RethrowName != nullptr && !isCleanup) {
    EmitRuntimeCall(getCatchallRethrowFn(CGM, RethrowName),
                    getExceptionFromSlot())->setDoesNotReturn();
    Builder.CreateUnreachable();
    Builder.restoreIP(SavedIP);
    return EHResumeBlock;
  }

  // Recreate the landingpad's return value for the 'resume' instruction.
  llvm::Value *Exn = getExceptionFromSlot();
  llvm::Value *Sel = getSelectorFromSlot();

  llvm::Type *LPadType = llvm::StructType::get(Exn->getType(), Sel->getType());
  llvm::Value *LPadVal = llvm::PoisonValue::get(LPadType);
  LPadVal = Builder.CreateInsertValue(LPadVal, Exn, 0, "lpad.val");
  LPadVal = Builder.CreateInsertValue(LPadVal, Sel, 1, "lpad.val");

  Builder.CreateResume(LPadVal);
  Builder.restoreIP(SavedIP);
  return EHResumeBlock;
}

void CodeGenFunction::EmitSEHTryStmt(const SEHTryStmt &S) {
  EnterSEHTryStmt(S);
  {
    JumpDest TryExit = getJumpDestInCurrentScope("__try.__leave");

    SEHTryEpilogueStack.push_back(&TryExit);

    if (HaveInsertPoint())
      EmitCallOrInvoke(CGM.getIntrinsic(llvm::Intrinsic::seh_try_begin), {});
    llvm::BasicBlock *TryBB = nullptr;
    llvm::SmallPtrSet<llvm::BasicBlock *, 10> Visited;
    if (SEHTryEpilogueStack.size() == 1) { // outermost only
      TryBB = Builder.GetInsertBlock();
      if (TryBB) {
        // Pre-mark blocks that existed before entering __try so backward
        // branches leaving __try cannot volatilize instructions outside it.
        for (llvm::BasicBlock &BB : *CurFn)
          if (&BB != TryBB)
            Visited.insert(&BB);
      }
    }

    EmitStmt(S.getTryBlock());

    // Volatilize all blocks in Try, till current insert point
    if (TryBB)
      VolatilizeTryBlocks(TryBB, Visited);

    SEHTryEpilogueStack.pop_back();

    if (!TryExit.getBlock()->use_empty())
      EmitBlock(TryExit.getBlock(), /*IsFinished=*/true);
    else
      delete TryExit.getBlock();
  }
  ExitSEHTryStmt(S);
}

//  Recursively walk through blocks in a _try
//      and make all memory instructions volatile
void CodeGenFunction::VolatilizeTryBlocks(
    llvm::BasicBlock *BB, llvm::SmallPtrSet<llvm::BasicBlock *, 10> &V) {
  if (BB == SEHTryEpilogueStack.back()->getBlock() /* end of Try */ ||
      !V.insert(BB).second /* already visited */ ||
      !BB->getParent() /* not emitted */ || BB->empty())
    return;

  // Emission of the try body may end in a conditional-expression merge that
  // contains only PHIs. isEHPad() requires a non-PHI instruction; this block
  // has no memory operations or successors to visit yet.
  auto FirstNonPHI = BB->getFirstNonPHIIt();
  if (FirstNonPHI == BB->end())
    return;

  if (!FirstNonPHI->isEHPad()) {
    llvm::Value *CleanupDestPtr =
        NormalCleanupDest.isValid() ? NormalCleanupDest.getPointer() : nullptr;
    for (llvm::BasicBlock::iterator J = BB->begin(), JE = BB->end(); J != JE;
         ++J) {
      if (auto *LI = dyn_cast<llvm::LoadInst>(J)) {
        if (getLangOpts().EHAsynch || LI->getPointerOperand() != CleanupDestPtr)
          LI->setVolatile(true);
      } else if (auto *SI = dyn_cast<llvm::StoreInst>(J)) {
        if (getLangOpts().EHAsynch || SI->getPointerOperand() != CleanupDestPtr)
          SI->setVolatile(true);
      } else if (auto *MCI = dyn_cast<llvm::MemIntrinsic>(J)) {
        MCI->setVolatile(llvm::ConstantInt::get(Builder.getInt1Ty(), 1));
      }
    }
  }
  if (const llvm::Instruction *TI = BB->getTerminatorOrNull()) {
    unsigned N = TI->getNumSuccessors();
    for (unsigned I = 0; I < N; I++)
      VolatilizeTryBlocks(TI->getSuccessor(I), V);
  }
}

namespace {
static llvm::BasicBlock *
emitSEHFinallyBailoutDispatch(CodeGenFunction &CGF,
                              CodeGenFunction::SEHFinallyBailoutInfo &Info,
                              bool CheckForBailout) {
  llvm::BasicBlock *Continue = nullptr;
  llvm::BasicBlock *DispatchBlock = CGF.Builder.GetInsertBlock();
  llvm::Value *Destination = nullptr;
  if (CheckForBailout) {
    Destination =
        CGF.Builder.CreateLoad(Info.DestinationSlot, "seh.finally.bailout");
    llvm::Value *HasBailout =
        CGF.Builder.CreateICmpNE(Destination, CGF.Builder.getInt32(0));
    llvm::BasicBlock *Dispatch =
        CGF.createBasicBlock("seh.finally.bailout.dispatch");
    Info.DispatchBlock = Dispatch;
    DispatchBlock = Dispatch;
    Continue = CGF.createBasicBlock("seh.finally.bailout.cont");
    CGF.Builder.CreateCondBr(HasBailout, Dispatch, Continue);
    CGF.EmitBlock(Dispatch);
    // On x86-32, catchret from __except.localunwind also targets Dispatch, so
    // the pre-branch load does not dominate Dispatch.
    if (CGF.CGM.getTarget().getTriple().getArch() == llvm::Triple::x86)
      Destination = nullptr;
  }

  if (!Destination)
    Destination =
        CGF.Builder.CreateLoad(Info.DestinationSlot, "seh.finally.bailout");
  llvm::BasicBlock *Invalid =
      CGF.createBasicBlock("seh.finally.bailout.invalid");
  llvm::SwitchInst *Switch =
      llvm::SwitchInst::Create(Destination, Invalid, Info.Statements.size(),
                               CGF.Builder.GetInsertBlock());

  for (auto [Index, S] : llvm::enumerate(Info.Statements)) {
    llvm::BasicBlock *Case = CGF.createBasicBlock("seh.finally.bailout.case");
    Switch->addCase(CGF.Builder.getInt32(Index + 1), Case);
    CGF.EmitBlock(Case);

    if (const auto *G = dyn_cast<GotoStmt>(S)) {
      if (!CGF.EmitSEHFinallyBailout(*G))
        CGF.EmitBranchThroughCleanup(CGF.getJumpDestForLabel(G->getLabel()));
    } else if (const auto *LC = dyn_cast<LoopControlStmt>(S)) {
      if (const auto *Dest = CGF.TryGetDestForLoopControlStmt(*LC)) {
        CGF.EmitBranchThroughCleanup(isa<BreakStmt>(LC) ? Dest->BreakBlock
                                                        : Dest->ContinueBlock);
      } else if (!CGF.EmitSEHFinallyBailout(*LC)) {
        CGF.Builder.CreateUnreachable();
        CGF.Builder.ClearInsertionPoint();
      }
    } else if (const auto *R = dyn_cast<ReturnStmt>(S)) {
      if (!CGF.EmitSEHFinallyBailout(*R))
        CGF.EmitBranchThroughCleanup(CGF.ReturnBlock);
    } else if (const auto *L = dyn_cast<SEHLeaveStmt>(S)) {
      if (CGF.isSEHTryScope()) {
        CGF.EmitBranchThroughCleanup(*CGF.SEHTryEpilogueStack.back());
      } else if (!CGF.EmitSEHFinallyBailout(*L)) {
        CGF.Builder.CreateUnreachable();
        CGF.Builder.ClearInsertionPoint();
      }
    } else {
      llvm_unreachable("unexpected SEH finally bailout");
    }
  }

  CGF.EmitBlock(Invalid);
  CGF.Builder.CreateUnreachable();
  CGF.Builder.ClearInsertionPoint();
  if (Continue)
    CGF.EmitBlock(Continue);
  return DispatchBlock;
}

struct PerformSEHFinally final : EHScopeStack::Cleanup {
  llvm::Function *OutlinedFinally;
  PerformSEHFinally(llvm::Function *OutlinedFinally)
      : OutlinedFinally(OutlinedFinally) {}

  void Emit(CodeGenFunction &CGF, Flags F) override {
    ASTContext &Context = CGF.getContext();
    CodeGenModule &CGM = CGF.CGM;

    CallArgList Args;

    // Compute the two argument values.
    QualType ArgTys[2] = {Context.UnsignedCharTy, Context.VoidPtrTy};
    // Always pass the immediate enclosing function's frame pointer so nested
    // SEH helpers can recover both immediate-parent locals and, via the
    // spilled frame_pointer chain, locals from any outer ancestor.
    llvm::Function *LocalAddrFn =
        CGM.getIntrinsic(llvm::Intrinsic::localaddress);
    llvm::Value *FP = CGF.Builder.CreateCall(LocalAddrFn);

    llvm::Value *IsForEH =
        llvm::ConstantInt::get(CGF.ConvertType(ArgTys[0]), F.isForEHCleanup());

    // Except _leave and fall-through at the end, all other exits in a _try
    //   (return/goto/continue/break) are considered as abnormal terminations
    //   since _leave/fall-through is always Indexed 0,
    //   just use NormalCleanupDestSlot (>= 1 for goto/return/..),
    //   as 1st Arg to indicate abnormal termination
    if (!F.isForEHCleanup() && F.hasNormalCleanupDest()) {
      Address Addr = CGF.getNormalCleanupDestSlot();
      llvm::Value *Load = CGF.Builder.CreateLoad(Addr, "cleanup.dest");
      llvm::Value *Zero = llvm::Constant::getNullValue(CGM.Int32Ty);
      IsForEH = CGF.Builder.CreateICmpNE(Load, Zero);
    }

    Args.add(RValue::get(IsForEH), ArgTys[0]);
    Args.add(RValue::get(FP), ArgTys[1]);

    // Arrange a two-arg function info and type.
    const CGFunctionInfo &FnInfo =
        CGM.getTypes().arrangeBuiltinFunctionCall(Context.VoidTy, Args);

    auto Callee = CGCallee::forDirect(OutlinedFinally);

    auto BailoutIt = CGF.SEHFinallyBailouts.find(OutlinedFinally);
    bool HasBailouts = BailoutIt != CGF.SEHFinallyBailouts.end() &&
                       BailoutIt->second.DestinationSlot.isValid();
    if (HasBailouts)
      CGF.Builder.CreateStore(CGF.Builder.getInt32(0),
                              BailoutIt->second.DestinationSlot);

    CGF.EmitCall(FnInfo, Callee, ReturnValueSlot(), Args);

    // A jump out of an outlined finally cannot directly target a block in the
    // parent function. Dispatch it after the helper returns instead.
    if (HasBailouts && !F.isForEHCleanup() && CGF.HaveInsertPoint())
      emitSEHFinallyBailoutDispatch(CGF, BailoutIt->second,
                                    /*CheckForBailout=*/true);

    if (HasBailouts && F.isForEHCleanup() && CGF.HaveInsertPoint()) {
      llvm::Value *Destination = CGF.Builder.CreateLoad(
          BailoutIt->second.DestinationSlot, "seh.finally.bailout");
      llvm::Value *HasBailout =
          CGF.Builder.CreateICmpNE(Destination, CGF.Builder.getInt32(0));
      llvm::BasicBlock *Continue =
          CGF.createBasicBlock("seh.finally.bailout.cont");
      llvm::BasicBlock *LocalUnwind =
          CGF.createBasicBlock("seh.finally.localunwind");
      CGF.Builder.CreateCondBr(HasBailout, LocalUnwind, Continue);
      CGF.EmitBlock(LocalUnwind);
      CGF.EmitSEHLocalUnwind();
      CGF.Builder.CreateUnreachable();
      CGF.Builder.ClearInsertionPoint();
      CGF.EmitBlock(Continue);
    }
  }
};
} // end anonymous namespace

namespace {
static bool isOutlinedStmtBody(const Stmt *S) {
  return isa<LambdaExpr, BlockExpr, CapturedStmt>(S);
}

struct SEHFinallyLocalFinder : ConstStmtVisitor<SEHFinallyLocalFinder> {
  llvm::DenseSet<const LabelDecl *> Labels;
  llvm::DenseSet<const Stmt *> BreakContinueTargets;

  void Visit(const Stmt *S) {
    if (!S || isOutlinedStmtBody(S))
      return;
    if (const auto *ES = dyn_cast<SEHExceptStmt>(S)) {
      // Filter expressions are outlined separately; only the __except block
      // executes in this function.
      Visit(ES->getBlock());
      return;
    }
    if (const auto *LS = dyn_cast<LabelStmt>(S))
      Labels.insert(LS->getDecl());
    if (isa<WhileStmt, DoStmt, ForStmt, CXXForRangeStmt, ObjCForCollectionStmt,
            SwitchStmt>(S))
      BreakContinueTargets.insert(S);
    for (const Stmt *Child : S->children())
      Visit(Child);
  }
};

struct SEHFinallyBailoutFinder : ConstStmtVisitor<SEHFinallyBailoutFinder> {
  const SEHFinallyLocalFinder &Locals;
  llvm::SmallVector<const Stmt *, 4> Statements;
  unsigned LoopDepth = 0;
  unsigned BreakDepth = 0;
  unsigned SEHTryDepth = 0;

  explicit SEHFinallyBailoutFinder(const SEHFinallyLocalFinder &Locals)
      : Locals(Locals) {}

  void Visit(const Stmt *S) {
    if (!S || isOutlinedStmtBody(S))
      return;

    if (const auto *TS = dyn_cast<SEHTryStmt>(S)) {
      ++SEHTryDepth;
      Visit(TS->getTryBlock());
      --SEHTryDepth;
      Visit(TS->getHandler());
      return;
    }
    if (const auto *ES = dyn_cast<SEHExceptStmt>(S)) {
      Visit(ES->getBlock());
      return;
    }

    bool IsLoop =
        isa<WhileStmt, DoStmt, ForStmt, CXXForRangeStmt, ObjCForCollectionStmt>(
            S);
    bool IsBreakTarget = IsLoop || isa<SwitchStmt>(S);
    LoopDepth += IsLoop;
    BreakDepth += IsBreakTarget;
    ConstStmtVisitor<SEHFinallyBailoutFinder>::Visit(S);
    for (const Stmt *Child : S->children())
      Visit(Child);
    BreakDepth -= IsBreakTarget;
    LoopDepth -= IsLoop;
  }

  void VisitGotoStmt(const GotoStmt *S) {
    if (!Locals.Labels.contains(S->getLabel()))
      Statements.push_back(S);
  }

  void VisitBreakStmt(const BreakStmt *S) {
    bool IsLocal =
        S->isNamed()
            ? Locals.BreakContinueTargets.contains(S->getNamedLoopOrSwitch())
            : BreakDepth != 0;
    if (!IsLocal)
      Statements.push_back(S);
  }

  void VisitContinueStmt(const ContinueStmt *S) {
    bool IsLocal =
        S->isNamed()
            ? Locals.BreakContinueTargets.contains(S->getNamedLoopOrSwitch())
            : LoopDepth != 0;
    if (!IsLocal)
      Statements.push_back(S);
  }

  void VisitReturnStmt(const ReturnStmt *S) { Statements.push_back(S); }

  void VisitSEHLeaveStmt(const SEHLeaveStmt *S) {
    if (SEHTryDepth == 0)
      Statements.push_back(S);
  }
};
} // end anonymous namespace

namespace {
/// Find all local variable captures in the statement.
struct CaptureFinder : ConstStmtVisitor<CaptureFinder> {
  CodeGenFunction &ParentCGF;
  const VarDecl *ParentThis;
  bool IsFilter;
  llvm::function_ref<bool(const Expr *)> HasCapturedVLASize;
  unsigned NestedExceptDepth = 0;
  unsigned NestedFinallyDepth = 0;
  llvm::SmallSetVector<const VarDecl *, 4> Captures;
  llvm::SmallSetVector<const Expr *, 4> CapturedVLASizeExprs;
  Address SEHCodeSlot = Address::invalid();
  bool NeedsAbnormalTermination = false;
  bool NeedsVAList = false;
  CaptureFinder(CodeGenFunction &ParentCGF, const VarDecl *ParentThis,
                bool IsFilter,
                llvm::function_ref<bool(const Expr *)> HasCapturedVLASize)
      : ParentCGF(ParentCGF), ParentThis(ParentThis), IsFilter(IsFilter),
        HasCapturedVLASize(HasCapturedVLASize) {}

  void visitType(QualType T) {
    SmallVector<QualType, 4> Worklist;
    if (!T.isNull() && T->isVariablyModifiedType())
      Worklist.push_back(T);
    while (!Worklist.empty()) {
      QualType Cur = Worklist.pop_back_val();
      while (!Cur.isNull() && Cur->isVariablyModifiedType()) {
        const Type *Ty = Cur.getTypePtr();
        if (const auto *VAT = dyn_cast<VariableArrayType>(Ty)) {
          if (const Expr *Size = VAT->getSizeExpr()) {
            if (HasCapturedVLASize(Size))
              CapturedVLASizeExprs.insert(Size);
            else
              Visit(Size);
          }
          Cur = VAT->getElementType();
        } else if (const auto *AT = dyn_cast<ArrayType>(Ty)) {
          Cur = AT->getElementType();
        } else if (const auto *PT = dyn_cast<PointerType>(Ty)) {
          Cur = PT->getPointeeType();
        } else if (const auto *RT = dyn_cast<ReferenceType>(Ty)) {
          Cur = RT->getPointeeType();
        } else if (const auto *MP = dyn_cast<MemberPointerType>(Ty)) {
          Cur = MP->getPointeeType();
        } else if (const auto *BP = dyn_cast<BlockPointerType>(Ty)) {
          Cur = BP->getPointeeType();
        } else if (const auto *FT = dyn_cast<FunctionProtoType>(Ty)) {
          for (QualType ParamTy : FT->param_types())
            if (ParamTy->isVariablyModifiedType())
              Worklist.push_back(ParamTy);
          Cur = FT->getReturnType();
        } else if (const auto *Atomic = dyn_cast<AtomicType>(Ty)) {
          Cur = Atomic->getValueType();
        } else if (const auto *Pipe = dyn_cast<PipeType>(Ty)) {
          Cur = Pipe->getElementType();
        } else {
          QualType Desugared =
              Cur.getSingleStepDesugaredType(ParentCGF.getContext());
          if (Desugared == Cur)
            break;
          Cur = Desugared;
        }
      }
    }
  }

  // Return true if we need to do any capturing work.
  bool foundCaptures() {
    return !Captures.empty() || !CapturedVLASizeExprs.empty() ||
           SEHCodeSlot.isValid() || NeedsAbnormalTermination || NeedsVAList;
  }

  void Visit(const Stmt *S) {
    if (const auto *LE = dyn_cast<LambdaExpr>(S)) {
      // Only visit capture initializers, which execute in this outlined SEH
      // helper. Do not recurse into the lambda body: it is a separate function
      // whose DeclRefExpr captures refer to the lambda's own closure object
      // rather than ParentCGF's 'this'.
      for (const Expr *Init : LE->capture_inits())
        if (Init)
          Visit(Init);
      return;
    }
    if (const auto *E = dyn_cast<Expr>(S))
      visitType(E->getType());
    // See if this is a capture, then recurse.
    ConstStmtVisitor<CaptureFinder>::Visit(S);
    if (isa<SEHExceptStmt>(S))
      ++NestedExceptDepth;
    if (isa<SEHFinallyStmt>(S))
      ++NestedFinallyDepth;
    for (const Stmt *Child : S->children())
      if (Child)
        Visit(Child);
    if (isa<SEHFinallyStmt>(S))
      --NestedFinallyDepth;
    if (isa<SEHExceptStmt>(S))
      --NestedExceptDepth;
  }

  void VisitDeclStmt(const DeclStmt *DS) {
    for (const Decl *D : DS->decls()) {
      if (const auto *VD = dyn_cast<ValueDecl>(D))
        visitType(VD->getType());
      else if (const auto *TD = dyn_cast<TypedefNameDecl>(D))
        visitType(TD->getUnderlyingType());
    }
  }

  void VisitExplicitCastExpr(const ExplicitCastExpr *E) {
    visitType(E->getTypeAsWritten());
  }

  void VisitUnaryExprOrTypeTraitExpr(const UnaryExprOrTypeTraitExpr *E) {
    if (E->isArgumentType())
      visitType(E->getArgumentType());
  }

  void VisitDeclRefExpr(const DeclRefExpr *E) {
    // If this is already a capture, just make sure we capture 'this'.
    if (E->refersToEnclosingVariableOrCapture())
      Captures.insert(ParentThis);

    if (const auto *BD = dyn_cast<BindingDecl>(E->getDecl())) {
      if (const auto *DD = dyn_cast_or_null<VarDecl>(BD->getDecomposedDecl()))
        if (DD->isLocalVarDeclOrParm() && DD->hasLocalStorage())
          Captures.insert(DD);
      if (const VarDecl *HV = BD->getHoldingVar())
        if (HV->isLocalVarDeclOrParm() && HV->hasLocalStorage())
          Captures.insert(HV);
      if (const Expr *Binding = BD->getBinding())
        Visit(Binding);
      return;
    }

    const auto *D = dyn_cast<VarDecl>(E->getDecl());
    if (D && D->isLocalVarDeclOrParm() && D->hasLocalStorage())
      Captures.insert(D);
  }

  void VisitCXXThisExpr(const CXXThisExpr *E) {
    Captures.insert(ParentThis);
  }

  void VisitCallExpr(const CallExpr *E) {
    unsigned ID = E->getBuiltinCallee();
    switch (ID) {
    case Builtin::BI__exception_code:
    case Builtin::BI_exception_code:
      // Filter helpers save their own exception code via
      // EmitSEHExceptionCodeSave, and calls inside a nested __except belong to
      // that inner __except rather than ParentCGF.
      if (!IsFilter && NestedExceptDepth == 0 && !SEHCodeSlot.isValid() &&
          !ParentCGF.SEHCodeSlotStack.empty())
        SEHCodeSlot = ParentCGF.SEHCodeSlotStack.back();
      break;
    case Builtin::BI__abnormal_termination:
    case Builtin::BI_abnormal_termination:
      // An __except filter nested inside a __finally block does not receive
      // abnormal_termination as an argument; capture it from ParentCGF's frame
      // unless this call belongs to a nested __finally inside the filter.
      if (IsFilter && NestedFinallyDepth == 0 &&
          (ParentCGF.IsOutlinedSEHFinally ||
           ParentCGF.SEHAbnormalTerminationSlot.isValid()))
        NeedsAbnormalTermination = true;
      break;
    case Builtin::BI__builtin_stdarg_start:
    case Builtin::BI__builtin_va_start:
    case Builtin::BI__va_start:
    case Builtin::BI__builtin_c23_va_start:
    case Builtin::BI__builtin_ms_va_start:
      NeedsVAList = true;
      break;
    }
  }
};
} // end anonymous namespace

Address CodeGenFunction::getOrCreateSEHReturnValuePtrSlot() {
  assert(!IsOutlinedSEHHelper &&
         "SEH return value spill slot must be created on root host");
  assert(ReturnValue.isValid() &&
         !isa<llvm::AllocaInst>(ReturnValue.getBasePointer()));
  if (SEHFinallyReturnValuePtrSlot.isValid())
    return SEHFinallyReturnValuePtrSlot;
  if (ReturnValuePointer.isValid() &&
      isa<llvm::AllocaInst>(ReturnValuePointer.getBasePointer())) {
    SEHFinallyReturnValuePtrSlot = ReturnValuePointer;
    return SEHFinallyReturnValuePtrSlot;
  }
  RawAddress Spill = CreateDefaultAlignTempAlloca(ReturnValue.getType(),
                                                  "retval.ptr.spill");
  llvm::Value *RetPtr = ReturnValue.getBasePointer();
  llvm::Instruction *InsertAfter = dyn_cast<llvm::Instruction>(RetPtr);
  if (!InsertAfter)
    InsertAfter = AllocaInsertPt;
  llvm::IRBuilder<> EntryBuilder(std::next(InsertAfter->getIterator()));
  EntryBuilder.CreateAlignedStore(RetPtr, Spill.getPointer(),
                                  Spill.getAlignment().getAsAlign());
  SEHFinallyReturnValuePtrSlot = Spill;
  return SEHFinallyReturnValuePtrSlot;
}

Address CodeGenFunction::getOrCreateSEHVAListSlot() {
  assert(!IsOutlinedSEHHelper &&
         "SEH va_list slot must be created on root host");
  assert(CurFn->isVarArg() && "SEH va_list capture requires variadic host");
  if (SEHRootVAListSlot.isValid())
    return SEHRootVAListSlot;
  QualType VAListTy = getContext().getBuiltinVaListType();
  Address Slot = CreateMemTemp(VAListTy, "seh.valist");
  // Emit llvm.va_start right after AllocaInsertPt in the host entry block so
  // variadic argument registers are homed and the slot is initialized before
  // any __try body can fault or invoke an outlined SEH helper.
  llvm::IRBuilder<> EntryBuilder(std::next(AllocaInsertPt->getIterator()));
  llvm::Value *SlotPtr = Slot.getBasePointer();
  EntryBuilder.CreateCall(
      CGM.getIntrinsic(llvm::Intrinsic::vastart, {SlotPtr->getType()}),
      SlotPtr);
  SEHRootVAListSlot = Slot;
  return SEHRootVAListSlot;
}

/// Spill a non-alloca value owned by \p OwnerCGF into a static entry-block
/// alloca in \p OwnerCGF so it can be escaped via llvm.localescape.
static llvm::AllocaInst *spillValueToSEHEntrySlot(CodeGenFunction &OwnerCGF,
                                                  llvm::Value *Val,
                                                  const Twine &Name) {
  llvm::AllocaInst *&SpillSlot = OwnerCGF.SEHSpilledPointerLocals[Val];
  if (SpillSlot)
    return SpillSlot;
  llvm::IRBuilder<> AllocaBuilder(OwnerCGF.AllocaInsertPt);
  SpillSlot = AllocaBuilder.CreateAlloca(Val->getType(), nullptr, Name);
  if (auto *Inst = dyn_cast<llvm::Instruction>(Val)) {
    assert(!Inst->isTerminator() && "unexpected terminator in SEH spill");
    llvm::BasicBlock::iterator StoreIP =
        isa<llvm::PHINode>(Inst) ? Inst->getParent()->getFirstInsertionPt()
                                 : std::next(Inst->getIterator());
    llvm::IRBuilder<> StoreBuilder(StoreIP);
    StoreBuilder.CreateStore(Val, SpillSlot);
  } else {
    llvm::IRBuilder<> StoreBuilder(
        std::next(OwnerCGF.AllocaInsertPt->getIterator()));
    StoreBuilder.CreateStore(Val, SpillSlot);
  }
  return SpillSlot;
}

/// Escape \p Alloca in \p OwnerCGF and emit an llvm.localrecover call in the
/// current outlined SEH helper using \p OwnerFP.
static llvm::Value *
emitSEHLocalRecover(llvm::Function *OwnerFn,
                    llvm::DenseMap<llvm::AllocaInst *, int> &EscapedLocals,
                    llvm::AllocaInst *Alloca, llvm::Value *OwnerFP,
                    CGBuilderTy &Builder, CodeGenModule &CGM,
                    llvm::Type *Int32Ty) {
  auto InsertPair =
      EscapedLocals.insert(std::make_pair(Alloca, EscapedLocals.size()));
  int FrameEscapeIdx = InsertPair.first->second;
  llvm::Function *FrameRecoverFn = llvm::Intrinsic::getOrInsertDeclaration(
      &CGM.getModule(), llvm::Intrinsic::localrecover);
  return Builder.CreateCall(
      FrameRecoverFn,
      {OwnerFn, OwnerFP, llvm::ConstantInt::get(Int32Ty, FrameEscapeIdx)});
}

/// If \p Ptr is a nested SEH local recovery (either an `llvm.localrecover`
/// call directly, or a load of a spilled pointer from an `llvm.localrecover`
/// slot), return `{RecoverCall, OptionalLoad}`. Otherwise return `{nullptr,
/// nullptr}` (indicating a pointer owned directly by the immediate parent).
static std::pair<llvm::IntrinsicInst *, llvm::LoadInst *>
findSEHLocalRecover(llvm::Value *Ptr) {
  Ptr = Ptr->stripPointerCasts();
  auto *Load = dyn_cast<llvm::LoadInst>(Ptr);
  llvm::Value *Inner =
      Load ? Load->getPointerOperand()->stripPointerCasts() : Ptr;
  if (auto *II = dyn_cast<llvm::IntrinsicInst>(Inner);
      II && II->getIntrinsicID() == llvm::Intrinsic::localrecover)
    return {II, Load};
  return {nullptr, nullptr};
}

Address CodeGenFunction::recoverAddrOfEscapedLocal(CodeGenFunction &ParentCGF,
                                                   Address ParentVar,
                                                   llvm::Value *ParentFP) {
  llvm::Value *RecoverCall = nullptr;
  CGBuilderTy Builder(CGM, AllocaInsertPt);
  // Handle:
  // 1. ParentAlloca: An alloca for a local variable/direct argument in
  //    ParentCGF.
  // 2. ParentRecover: A call to llvm.localrecover (or a load of a spilled
  //    pointer from one), if this is a nested SEH helper.
  // 3. Other parent-owned pointer value (an indirect Argument, an x86-32
  //    inalloca GEP, or an inalloca indirect Load): spill it into a static
  //    entry-block alloca in ParentCGF, escape that spill slot, and reload it
  //    here.
  llvm::Value *BasePtr = ParentVar.getBasePointer();
  if (!BasePtr)
    BasePtr = ParentVar.emitRawPointer(*this);
  BasePtr = BasePtr->stripPointerCasts();
  auto *ParentAlloca = dyn_cast<llvm::AllocaInst>(BasePtr);
  if (ParentAlloca && !ParentAlloca->isStaticAlloca())
    ParentAlloca = nullptr;
  auto [ParentRecover, ParentLoad] =
      ParentAlloca ? std::pair<llvm::IntrinsicInst *, llvm::LoadInst *>(nullptr,
                                                                        nullptr)
                   : findSEHLocalRecover(BasePtr);
  bool ReloadSpilledPtr = false;
  if (!ParentAlloca && !ParentRecover) {
    ReloadSpilledPtr = true;
    ParentAlloca = spillValueToSEHEntrySlot(ParentCGF, BasePtr,
                                            BasePtr->getName() + ".spill");
  }

  if (ParentAlloca) {
    RecoverCall =
        emitSEHLocalRecover(ParentCGF.CurFn, ParentCGF.EscapedLocals,
                            ParentAlloca, ParentFP, Builder, CGM, Int32Ty);
    if (ReloadSpilledPtr)
      RecoverCall = Builder.CreateLoad(
          Address(RecoverCall, BasePtr->getType(), getPointerAlign()));
  } else {
    // If the parent didn't have an alloca, we're doing some nested outlining.
    // Just clone the existing localrecover call, but tweak the FP argument to
    // use our FP value. All other arguments are constants. If the parent loaded
    // an indirect argument pointer from a localrecover slot, clone the
    // underlying localrecover and reload it here.
    assert(ParentRecover &&
           "expected alloca, parent pointer, or localrecover in parent "
           "LocalDeclMap");
    RecoverCall = ParentRecover->clone();
    cast<llvm::CallInst>(RecoverCall)->setArgOperand(1, ParentFP);
    cast<llvm::CallInst>(RecoverCall)
        ->insertBefore(AllocaInsertPt->getIterator());
    if (ParentLoad)
      RecoverCall = Builder.CreateLoad(Address(
          RecoverCall, ParentLoad->getType(),
          CharUnits::fromQuantity(ParentLoad->getAlign().value())));
  }

  // Bitcast the variable, rename it, and insert it in the local decl map.
  llvm::Value *ChildVar =
      Builder.CreateBitCast(RecoverCall, ParentVar.getType());
  ChildVar->setName(ParentVar.getName());
  return ParentVar.withPointer(ChildVar, KnownNonNull);
}

/// Windows NT Alpha and MIPS enter an SEH filter via a runtime helper whose
/// registers hold (ExceptionPointers, FilterAddress, EstablisherFrame) in the
/// first three argument registers.
static bool sehFilterFrameIsThirdArg(const llvm::Triple &T) {
  return T.isOSWindows() && (T.isAlpha() || T.isMIPS32());
}

llvm::Value *
CodeGenFunction::emitSEHFilterEntryFP(CGBuilderTy &EntryBuilder) {
  const llvm::Triple &Triple = CGM.getTarget().getTriple();
  if (Triple.getArch() == llvm::Triple::x86) {
    // 32-bit SEH filters need to be careful about FP recovery.  The end of the
    // EH registration is passed in as the EBP physical register.  We can
    // recover that with llvm.frameaddress(1).
    return EntryBuilder.CreateCall(
        CGM.getIntrinsic(llvm::Intrinsic::frameaddress, AllocaInt8PtrTy),
        {EntryBuilder.getInt32(1)});
  }
  if (Triple.isOSWindows() && Triple.isIA64()) {
    // Windows IA-64 __C_specific_handler passes EstablisherFrame.MemoryStackFp
    // in r32 (arg 0), BackingStoreFp in r33 (arg 1), ExceptionCode in r34
    // (arg 2), and ExceptionPointers in r35 (arg 3).
    return CurFn->getArg(0);
  }
  if (sehFilterFrameIsThirdArg(Triple))
    return CurFn->getArg(2);
  auto AI = CurFn->arg_begin();
  ++AI;
  return &*AI;
}

llvm::AllocaInst *CodeGenFunction::getOrCreateSEHParentFPSlot() {
  assert(IsOutlinedSEHHelper && "not an outlined SEH helper");
  if (SEHParentFPSlot)
    return SEHParentFPSlot;

  if (IsOutlinedSEHFinally) {
    for (auto &I : LocalDeclMap) {
      const auto *D = cast<VarDecl>(I.first);
      if (isa<ImplicitParamDecl>(D) &&
          D->getType() == getContext().VoidPtrTy &&
          D->getName().starts_with("frame_pointer")) {
        SEHParentFPSlot = cast<llvm::AllocaInst>(I.second.getBasePointer());
        return SEHParentFPSlot;
      }
    }
    llvm_unreachable("expected spilled frame_pointer in parent SEH finally");
  }

  // For an __except filter, spill the recovered ImmediateParentFP (the result
  // of llvm.eh.recoverfp(ParentCGF.CurFn, EntryFP)), NOT the raw
  // EstablisherFrame parameter (which does not exist on x86-32 and differs
  // from the local-escape base on large/realigned x64, ARM64, and ARM32
  // frames).
  CGBuilderTy EntryBuilder(CGM, AllocaInsertPt);
  llvm::Value *ParentFP = SEHParentFP;
  if (!ParentFP) {
    assert(ParentCGF && "expected parent CGF for outlined SEH filter");
    llvm::Value *EntryFP = emitSEHFilterEntryFP(EntryBuilder);
    llvm::Function *RecoverFPIntrin =
        CGM.getIntrinsic(llvm::Intrinsic::eh_recoverfp);
    ParentFP = EntryBuilder.CreateCall(RecoverFPIntrin,
                                       {ParentCGF->CurFn, EntryFP});
    SEHParentFP = ParentFP;
  }
  RawAddress Spill =
      CreateTempAlloca(CGM.VoidPtrTy, getPointerAlign(), "seh.parent.fp");
  // Both ParentFP and Spill precede AllocaInsertPt, so inserting the store at
  // AllocaInsertPt guarantees proper dominance before any nested SEH scope.
  CGBuilderTy StoreBuilder(CGM, AllocaInsertPt);
  StoreBuilder.CreateStore(ParentFP, Spill);
  SEHParentFPSlot = cast<llvm::AllocaInst>(Spill.getPointer());
  return SEHParentFPSlot;
}

void CodeGenFunction::EmitCapturedLocals(CodeGenFunction &ParentCGF,
                                         const Stmt *OutlinedStmt,
                                         bool IsFilter) {
  // Find all captures in the Stmt.
  auto FindVLASizeOwner = [&](const Expr *SizeExpr) -> CodeGenFunction * {
    for (CodeGenFunction *Cur = &ParentCGF; Cur; Cur = Cur->ParentCGF)
      if (Cur->VLASizeMap.contains(SizeExpr))
        return Cur;
    return nullptr;
  };
  auto HasCapturedVLASize = [&](const Expr *SizeExpr) {
    return FindVLASizeOwner(SizeExpr) != nullptr;
  };
  CaptureFinder Finder(ParentCGF, ParentCGF.CXXABIThisDecl, IsFilter,
                       HasCapturedVLASize);
  Finder.Visit(OutlinedStmt);
  bool HasBailoutSlot = SEHFinallyBailoutParentAlloca.isValid();
  CGBuilderTy Builder(CGM, AllocaInsertPt);

  llvm::Value *PPCEntryFP = nullptr;
  const llvm::Triple &Triple = CGM.getTarget().getTriple();
  if (IsFilter && Triple.isOSWindows() && Triple.isPPC32()) {
    llvm::Metadata *RegName = llvm::MDNode::get(
        getLLVMContext(), llvm::MDString::get(getLLVMContext(), "r2"));
    llvm::Value *RegNameValue =
        llvm::MetadataAsValue::get(getLLVMContext(), RegName);
    // Windows NT PowerPC enters the filter directly at its code address with
    // the parent's establisher frame pointer in r2 (not a TOC). Save it and
    // materialize this image's TOC into r2 before evaluating the filter body.
    llvm::Function *ReadRegister =
        CGM.getIntrinsic(llvm::Intrinsic::read_register, Int32Ty);
    llvm::Value *EntryFPInt =
        Builder.CreateCall(ReadRegister, {RegNameValue}, "seh.entryfp");
    PPCEntryFP = Builder.CreateIntToPtr(EntryFPInt, Int8PtrTy);

    llvm::Value *TOC = Builder.CreatePtrToInt(
        CGM.CreateRuntimeVariable(Int8Ty, ".toc"), Int32Ty);
    llvm::Function *WriteRegister =
        CGM.getIntrinsic(llvm::Intrinsic::write_register, Int32Ty);
    Builder.CreateCall(WriteRegister, {RegNameValue, TOC});
  }

  // We can exit early on x86_64 when there are no captures. We just have to
  // save the exception code in filters so that __exception_code() works.
  if (!Finder.foundCaptures() && !HasBailoutSlot &&
      Triple.getArch() != llvm::Triple::x86) {
    if (IsFilter)
      EmitSEHExceptionCodeSave(ParentCGF, nullptr, nullptr);
    return;
  }

  llvm::Value *EntryFP = nullptr;
  if (PPCEntryFP) {
    EntryFP = PPCEntryFP;
  } else if (IsFilter) {
    EntryFP = emitSEHFilterEntryFP(Builder);
  } else {
    // For all SEH finally functions, the immediate parent FP is the second
    // parameter.
    auto AI = CurFn->arg_begin();
    ++AI;
    EntryFP = &*AI;
  }

  llvm::Value *ImmediateParentFP = EntryFP;
  if (IsFilter) {
    // Given whatever FP the runtime provided us in EntryFP, recover the true
    // frame pointer of the immediate parent function. We only need to do this
    // in filters, since finally helpers already receive their immediate parent
    // function's llvm.localaddress().
    llvm::Function *RecoverFPIntrin =
        CGM.getIntrinsic(llvm::Intrinsic::eh_recoverfp);
    ImmediateParentFP =
        Builder.CreateCall(RecoverFPIntrin, {ParentCGF.CurFn, EntryFP});
  }
  SEHParentFP = ImmediateParentFP;

  // Lazily walk the spilled parent FP chain up to any ancestor CGF.
  llvm::DenseMap<CodeGenFunction *, llvm::Value *> AncestorFPs;
  AncestorFPs[&ParentCGF] = ImmediateParentFP;
  auto getFPForAncestor = [&](CodeGenFunction &TargetCGF) -> llvm::Value * {
    if (llvm::Value *Cached = AncestorFPs.lookup(&TargetCGF))
      return Cached;
    CodeGenFunction *Cur = &ParentCGF;
    while (Cur != &TargetCGF) {
      assert(Cur->ParentCGF && "TargetCGF is not an ancestor of ParentCGF");
      CodeGenFunction *Next = Cur->ParentCGF;
      if (!AncestorFPs.contains(Next)) {
        llvm::Value *CurFP = AncestorFPs[Cur];
        llvm::AllocaInst *FramePtrAddrAlloca = Cur->getOrCreateSEHParentFPSlot();
        llvm::Value *RecoveredSlot = emitSEHLocalRecover(
            Cur->CurFn, Cur->EscapedLocals, FramePtrAddrAlloca, CurFP, Builder,
            CGM, Int32Ty);
        AncestorFPs[Next] = Builder.CreateLoad(
            Address(RecoveredSlot, CGM.VoidPtrTy, getPointerAlign()));
      }
      Cur = Next;
    }
    return AncestorFPs[&TargetCGF];
  };

  auto getFPForParentVar = [&](Address ParentVar) -> llvm::Value * {
    llvm::Value *BasePtr = ParentVar.getBasePointer();
    if (!BasePtr)
      BasePtr = ParentVar.emitRawPointer(*this);
    auto [ParentRecover, ParentLoad] = findSEHLocalRecover(BasePtr);
    if (!ParentRecover)
      return ImmediateParentFP;
    auto *OwnerFn = cast<llvm::Function>(
        ParentRecover->getArgOperand(0)->stripPointerCasts());
    CodeGenFunction *OwnerCGF = &ParentCGF;
    while (OwnerCGF && OwnerCGF->CurFn != OwnerFn)
      OwnerCGF = OwnerCGF->ParentCGF;
    assert(OwnerCGF && "expected localrecover owner in ancestor CGF chain");
    return getFPForAncestor(*OwnerCGF);
  };

  // Create llvm.localrecover calls for all captures.
  for (const VarDecl *VD : Finder.Captures) {
    assert((isa<ImplicitParamDecl>(VD) || VD->isLocalVarDeclOrParm()) &&
           "captured non-local variable");

    auto L = ParentCGF.LambdaCaptureFields.find(VD);
    if (L != ParentCGF.LambdaCaptureFields.end()) {
      LambdaCaptureFields[VD] = L->second;
      continue;
    }

    // If this decl hasn't been declared yet, it will be declared in the
    // OutlinedStmt.
    auto I = ParentCGF.LocalDeclMap.find(VD);
    if (I == ParentCGF.LocalDeclMap.end())
      continue;

    Address ParentVar = I->second;
    Address Recovered = Address::invalid();
    CodeGenFunction &RootCGF = getSEHRootCGF();
    if (RootCGF.ReturnValue.isValid() &&
        !isa<llvm::AllocaInst>(RootCGF.ReturnValue.getBasePointer()) &&
        ParentVar.getBasePointer() == RootCGF.ReturnValue.getBasePointer()) {
      Address PtrSlot = RootCGF.getOrCreateSEHReturnValuePtrSlot();
      Address RecoveredSlot = recoverAddrOfEscapedLocal(
          RootCGF, PtrSlot, getFPForAncestor(RootCGF));
      llvm::Value *RetPtr =
          Builder.CreateLoad(RecoveredSlot, ParentVar.getName());
      Recovered = ParentVar.withPointer(RetPtr, KnownNonNull);
    } else {
      Recovered = recoverAddrOfEscapedLocal(ParentCGF, ParentVar,
                                            getFPForParentVar(ParentVar));
    }
    setAddrOfLocalVar(VD, Recovered);

    if (VD == ParentCGF.CXXABIThisDecl) {
      CXXABIThisDecl = ParentCGF.CXXABIThisDecl;
      CXXABIThisAlignment = ParentCGF.CXXABIThisAlignment;
      CXXThisAlignment = ParentCGF.CXXThisAlignment;
      CXXABIThisValue = Builder.CreateLoad(Recovered, "this");
      if (const auto *RootMD = dyn_cast_or_null<CXXMethodDecl>(
              RootCGF.CurGD.getDecl());
          RootCGF.CXXABIThisDecl == VD && RootMD && !RootCGF.CurFuncIsThunk &&
          RootMD->isVirtual()) {
        CharUnits Adjustment =
            CGM.getCXXABI().getVirtualFunctionPrologueThisAdjustment(
                RootCGF.CurGD);
        if (!Adjustment.isZero()) {
          assert(Adjustment.isPositive());
          CXXABIThisValue = Builder.CreateConstInBoundsGEP1_32(
              Int8Ty, CXXABIThisValue, -Adjustment.getQuantity(),
              "this.adjusted");
        }
      }
      if (ParentCGF.LambdaThisCaptureField) {
        LambdaThisCaptureField = ParentCGF.LambdaThisCaptureField;
        // We are in a lambda function where "this" is captured so the
        // CXXThisValue need to be loaded from the lambda capture
        LValue ThisFieldLValue =
            EmitLValueForLambdaField(LambdaThisCaptureField);
        if (!LambdaThisCaptureField->getType()->isPointerType()) {
          CXXThisValue = ThisFieldLValue.getAddress().emitRawPointer(*this);
        } else {
          CXXThisValue = EmitLoadOfLValue(ThisFieldLValue, SourceLocation())
                             .getScalarVal();
        }
      } else {
        CXXThisValue = CXXABIThisValue;
      }
    }
  }

  // Recover any VLA size expressions evaluated in enclosing scopes (e.g., for
  // variably-modified typedefs, pointers to VLAs, or captured VLAs).
  for (const Expr *SizeExpr : Finder.CapturedVLASizeExprs) {
    CodeGenFunction *OwnerCGF = FindVLASizeOwner(SizeExpr);
    if (!OwnerCGF)
      continue;
    llvm::Value *SizeVal = OwnerCGF->VLASizeMap[SizeExpr];
    if (!SizeVal)
      continue;
    if (isa<llvm::Constant>(SizeVal)) {
      VLASizeMap[SizeExpr] = SizeVal;
      continue;
    }
    llvm::AllocaInst *SpillSlot =
        spillValueToSEHEntrySlot(*OwnerCGF, SizeVal, "seh.vlasize");
    llvm::Value *RecoveredSlot = emitSEHLocalRecover(
        OwnerCGF->CurFn, OwnerCGF->EscapedLocals, SpillSlot,
        getFPForAncestor(*OwnerCGF), Builder, CGM, Int32Ty);
    VLASizeMap[SizeExpr] = Builder.CreateLoad(
        Address(RecoveredSlot, SizeVal->getType(), getSizeAlign()),
        "vla.size");
  }

  if (Finder.NeedsVAList) {
    CodeGenFunction &RootCGF = getSEHRootCGF();
    if (RootCGF.CurFn->isVarArg()) {
      Address RootVAList = RootCGF.getOrCreateSEHVAListSlot();
      SEHRootVAListSlot = recoverAddrOfEscapedLocal(
          RootCGF, RootVAList, getFPForAncestor(RootCGF));
    }
  }

  if (Finder.SEHCodeSlot.isValid()) {
    SEHCodeSlotStack.push_back(recoverAddrOfEscapedLocal(
        ParentCGF, Finder.SEHCodeSlot, getFPForParentVar(Finder.SEHCodeSlot)));
  }

  if (Finder.NeedsAbnormalTermination) {
    Address AbnSlot = ParentCGF.SEHAbnormalTerminationSlot;
    if (!AbnSlot.isValid()) {
      for (auto &I : ParentCGF.LocalDeclMap) {
        const auto *D = cast<VarDecl>(I.first);
        if (isa<ImplicitParamDecl>(D) &&
            D->getType() == getContext().UnsignedCharTy &&
            D->getName().starts_with("abnormal_termination")) {
          AbnSlot = I.second;
          break;
        }
      }
    }
    assert(AbnSlot.isValid() &&
           "expected spilled abnormal_termination in parent __finally");
    SEHAbnormalTerminationSlot =
        recoverAddrOfEscapedLocal(ParentCGF, AbnSlot, getFPForParentVar(AbnSlot));
  }

  if (IsFilter)
    EmitSEHExceptionCodeSave(ParentCGF, ImmediateParentFP, EntryFP);

  if (HasBailoutSlot)
    SEHFinallyBailoutParent = recoverAddrOfEscapedLocal(
        ParentCGF, SEHFinallyBailoutParentAlloca, ImmediateParentFP);

  if (SEHFinallyReturnValueParentAlloca.isValid()) {
    CodeGenFunction &RootCGF = getSEHRootCGF();
    Address Recovered = recoverAddrOfEscapedLocal(
        RootCGF, SEHFinallyReturnValueParentAlloca, getFPForAncestor(RootCGF));
    if (SEHFinallyReturnValueIsIndirect) {
      llvm::Value *RetPtr = Builder.CreateLoad(Recovered, "agg.result");
      SEHFinallyReturnValueParent =
          Address(RetPtr, SEHFinallyReturnValueElementType,
                  SEHFinallyReturnValueAlignment, KnownNonNull);
    } else {
      SEHFinallyReturnValueParent = Recovered;
    }
  }

  for (const VarDecl *NRVOCand : SEHFinallyNRVOCandidates) {
    CodeGenFunction &RootCGF = getSEHRootCGF();
    if (llvm::Value *ParentFlag = RootCGF.NRVOFlags.lookup(NRVOCand)) {
      Address FlagAddr(ParentFlag,
                       cast<llvm::AllocaInst>(ParentFlag)->getAllocatedType(),
                       CharUnits::One());
      Address RecoveredFlag = recoverAddrOfEscapedLocal(
          RootCGF, FlagAddr, getFPForAncestor(RootCGF));
      NRVOFlags[NRVOCand] = RecoveredFlag.emitRawPointer(*this);
    }
  }
}

/// Arrange a function prototype that can be called by Windows exception
/// handling personalities. On Win64, the prototype looks like:
/// RetTy func(void *EHPtrs, void *ParentFP);
void CodeGenFunction::startOutlinedSEHHelper(CodeGenFunction &ParentCGF,
                                             bool IsFilter,
                                             const Stmt *OutlinedStmt) {
  SourceLocation StartLoc = OutlinedStmt->getBeginLoc();

  // Get the mangled function name.
  SmallString<128> Name;
  {
    llvm::raw_svector_ostream OS(Name);
    GlobalDecl ParentSEHFn = ParentCGF.CurSEHParent;
    assert(ParentSEHFn && "No CurSEHParent!");
    MangleContext &Mangler = CGM.getCXXABI().getMangleContext();
    if (IsFilter)
      Mangler.mangleSEHFilterExpression(ParentSEHFn, OS);
    else
      Mangler.mangleSEHFinallyBlock(ParentSEHFn, OS);
  }

  FunctionArgList Args;
  const llvm::Triple &Triple = CGM.getTarget().getTriple();
  if (IsFilter && Triple.isOSWindows() && Triple.isIA64()) {
    // Windows IA-64 __C_specific_handler passes:
    //   r32: EstablisherFrame.MemoryStackFp (frame_pointer)
    //   r33: EstablisherFrame.BackingStoreFp (bsp_frame_pointer)
    //   r34: ExceptionCode (exception_code)
    //   r35: ExceptionPointers (exception_pointers)
    Args.push_back(ImplicitParamDecl::Create(
        getContext(), /*DC=*/nullptr, StartLoc,
        &getContext().Idents.get("frame_pointer"), getContext().VoidPtrTy,
        ImplicitParamKind::Other));
    Args.push_back(ImplicitParamDecl::Create(
        getContext(), /*DC=*/nullptr, StartLoc,
        &getContext().Idents.get("bsp_frame_pointer"), getContext().VoidPtrTy,
        ImplicitParamKind::Other));
    Args.push_back(ImplicitParamDecl::Create(
        getContext(), /*DC=*/nullptr, StartLoc,
        &getContext().Idents.get("exception_code"),
        getContext().UnsignedLongTy, ImplicitParamKind::Other));
    Args.push_back(ImplicitParamDecl::Create(
        getContext(), /*DC=*/nullptr, StartLoc,
        &getContext().Idents.get("exception_pointers"), getContext().VoidPtrTy,
        ImplicitParamKind::Other));
  } else if (Triple.getArch() != llvm::Triple::x86 || !IsFilter) {
    // All SEH finally functions take two parameters. Win64 filters take two
    // parameters. Win32 filters take no parameters. NT MIPS filters receive
    // EstablisherFrame in the third argument ($a2).
    if (IsFilter) {
      Args.push_back(ImplicitParamDecl::Create(
          getContext(), /*DC=*/nullptr, StartLoc,
          &getContext().Idents.get("exception_pointers"),
          getContext().VoidPtrTy, ImplicitParamKind::Other));
      if (sehFilterFrameIsThirdArg(Triple))
        Args.push_back(ImplicitParamDecl::Create(
            getContext(), /*DC=*/nullptr, StartLoc,
            &getContext().Idents.get("filter_address"), getContext().VoidPtrTy,
            ImplicitParamKind::Other));
    } else {
      Args.push_back(ImplicitParamDecl::Create(
          getContext(), /*DC=*/nullptr, StartLoc,
          &getContext().Idents.get("abnormal_termination"),
          getContext().UnsignedCharTy, ImplicitParamKind::Other));
    }
    Args.push_back(ImplicitParamDecl::Create(
        getContext(), /*DC=*/nullptr, StartLoc,
        &getContext().Idents.get("frame_pointer"), getContext().VoidPtrTy,
        ImplicitParamKind::Other));
  }

  QualType RetTy = IsFilter ? getContext().LongTy : getContext().VoidTy;

  const CGFunctionInfo &FnInfo =
    CGM.getTypes().arrangeBuiltinFunctionDeclaration(RetTy, Args);

  llvm::FunctionType *FnTy = CGM.getTypes().GetFunctionType(FnInfo);
  llvm::Function *Fn = llvm::Function::Create(
      FnTy, llvm::GlobalValue::InternalLinkage, Name.str(), &CGM.getModule());

  IsOutlinedSEHHelper = true;
  IsOutlinedSEHFinally = !IsFilter;

  StartFunction(GlobalDecl(), RetTy, Fn, FnInfo, Args,
                OutlinedStmt->getBeginLoc(), OutlinedStmt->getBeginLoc());
  CurSEHParent = ParentCGF.CurSEHParent;

  CGM.SetInternalFunctionAttributes(GlobalDecl(), CurFn, FnInfo);
  for (const CodeGenFunction *P = &ParentCGF; P; P = P->ParentCGF) {
    if (P->isSEHTryScope()) {
      CurFn->addFnAttr(llvm::Attribute::NullPointerIsValid);
      break;
    }
  }
  EmitCapturedLocals(ParentCGF, OutlinedStmt, IsFilter);
}

/// Create a stub filter function that will ultimately hold the code of the
/// filter expression. The EH preparation passes in LLVM will outline the code
/// from the main function body into this stub.
llvm::Function *
CodeGenFunction::GenerateSEHFilterFunction(CodeGenFunction &ParentCGF,
                                           const SEHExceptStmt &Except) {
  const Expr *FilterExpr = Except.getFilterExpr();
  startOutlinedSEHHelper(ParentCGF, true, FilterExpr);

  // Emit the original filter expression, convert to i32, and return.
  llvm::Value *R = EmitScalarExpr(FilterExpr);
  R = Builder.CreateIntCast(R, ConvertType(getContext().LongTy),
                            FilterExpr->getType()->isSignedIntegerType());
  Builder.CreateStore(R, ReturnValue);

  FinishFunction(FilterExpr->getEndLoc());

  return CurFn;
}

llvm::Function *
CodeGenFunction::GenerateSEHFinallyFunction(CodeGenFunction &ParentCGF,
                                            const SEHFinallyStmt &Finally) {
  const Stmt *FinallyBlock = Finally.getBlock();
  startOutlinedSEHHelper(ParentCGF, false, FinallyBlock);

  // Emit the original filter expression, convert to i32, and return.
  EmitStmt(FinallyBlock);

  FinishFunction(FinallyBlock->getEndLoc());

  return CurFn;
}

llvm::Function *CodeGenFunction::GenerateSEHLocalUnwindFunction() {
  constexpr llvm::StringLiteral FilterName = "__clang_seh_local_unwind_filter";
  if (llvm::Function *F = CGM.getModule().getFunction(FilterName))
    return F;

  FunctionArgList Args;
  if (CGM.getTarget().getTriple().getArch() != llvm::Triple::x86) {
    Args.push_back(ImplicitParamDecl::Create(
        getContext(), /*DC=*/nullptr, SourceLocation(),
        &getContext().Idents.get("exception_pointers"),
        getContext().VoidPtrTy, ImplicitParamKind::Other));
    Args.push_back(ImplicitParamDecl::Create(
        getContext(), /*DC=*/nullptr, SourceLocation(),
        &getContext().Idents.get("frame_pointer"), getContext().VoidPtrTy,
        ImplicitParamKind::Other));
  }
  const CGFunctionInfo &FnInfo = CGM.getTypes().arrangeBuiltinFunctionDeclaration(
      getContext().LongTy, Args);
  llvm::FunctionType *FTy = CGM.getTypes().GetFunctionType(FnInfo);
  auto *F = llvm::Function::Create(FTy, llvm::GlobalValue::LinkOnceODRLinkage,
                                   FilterName, &CGM.getModule());
  CGM.SetLLVMFunctionAttributes(GlobalDecl(), FnInfo, F, /*IsThunk=*/false);
  CGM.SetLLVMFunctionAttributesForDefinition(GlobalDecl(), F);
  F->setDSOLocal(true);
  F->setDoesNotThrow();
  if (CGM.supportsCOMDAT())
    F->setComdat(CGM.getModule().getOrInsertComdat(F->getName()));

  llvm::BasicBlock *Entry =
      llvm::BasicBlock::Create(getLLVMContext(), "entry", F);
  llvm::IRBuilder<> EntryBuilder(Entry);
  EntryBuilder.CreateRet(llvm::ConstantInt::get(FTy->getReturnType(), 0));
  return F;
}

void CodeGenFunction::EmitSEHLocalUnwind() {
  EmitRuntimeCallOrInvoke(CGM.getIntrinsic(llvm::Intrinsic::seh_localunwind));
}

void CodeGenFunction::EmitSEHExceptionCodeSave(CodeGenFunction &ParentCGF,
                                               llvm::Value *ParentFP,
                                               llvm::Value *EntryFP) {
  // Get the pointer to the EXCEPTION_POINTERS struct. This is returned by the
  // __exception_info intrinsic.
  const llvm::Triple &Triple = CGM.getTarget().getTriple();
  if (Triple.isOSWindows() && Triple.isIA64()) {
    // Windows IA-64 __C_specific_handler passes ExceptionCode directly in arg 2
    // (r34) and ExceptionPointers in arg 3 (r35).
    SEHInfo = CurFn->getArg(3);
    SEHCodeSlotStack.push_back(
        CreateMemTempWithoutCast(getContext().IntTy, "__exception_code"));
    llvm::Value *Code = CurFn->getArg(2);
    if (Code->getType() != Int32Ty)
      Code = Builder.CreateIntCast(Code, Int32Ty, /*isSigned=*/false);
    Builder.CreateStore(Code, SEHCodeSlotStack.back());
    return;
  }
  if (Triple.getArch() != llvm::Triple::x86) {
    // On Win64, the info is passed as the first parameter to the filter.
    SEHInfo = &*CurFn->arg_begin();
    SEHCodeSlotStack.push_back(
        CreateMemTempWithoutCast(getContext().IntTy, "__exception_code"));
  } else {
    // On Win32, the EBP on entry to the filter points to the end of an
    // exception registration object. It contains 6 32-bit fields, and the info
    // pointer is stored in the second field. So, GEP 20 bytes backwards and
    // load the pointer.
    SEHInfo = Builder.CreateConstInBoundsGEP1_32(Int8Ty, EntryFP, -20);
    SEHInfo = Builder.CreateAlignedLoad(Int8PtrTy, SEHInfo, getPointerAlign());
    assert(SEHFilterCodeSlotParentAlloca.isValid() &&
           "missing parent exception code slot for x86 SEH filter");
    SEHCodeSlotStack.push_back(recoverAddrOfEscapedLocal(
        ParentCGF, SEHFilterCodeSlotParentAlloca, ParentFP));
  }

  // Save the exception code in the exception slot to unify exception access in
  // the filter function and the landing pad.
  // struct EXCEPTION_POINTERS {
  //   EXCEPTION_RECORD *ExceptionRecord;
  //   CONTEXT *ContextRecord;
  // };
  // int exceptioncode = exception_pointers->ExceptionRecord->ExceptionCode;
  llvm::Type *RecordTy = llvm::PointerType::getUnqual(getLLVMContext());
  llvm::Type *PtrsTy = llvm::StructType::get(RecordTy, CGM.VoidPtrTy);
  llvm::Value *Rec = Builder.CreateStructGEP(PtrsTy, SEHInfo, 0);
  Rec = Builder.CreateAlignedLoad(RecordTy, Rec, getPointerAlign());
  llvm::Value *Code = Builder.CreateAlignedLoad(Int32Ty, Rec, getIntAlign());
  assert(!SEHCodeSlotStack.empty() && "emitting EH code outside of __except");
  Builder.CreateStore(Code, SEHCodeSlotStack.back());
}

llvm::Value *CodeGenFunction::EmitSEHExceptionInfo() {
  // Sema should diagnose calling this builtin outside of a filter context, but
  // don't crash if we screw up.
  if (!SEHInfo)
    return llvm::PoisonValue::get(Int8PtrTy);
  assert(SEHInfo->getType() == Int8PtrTy);
  return SEHInfo;
}

llvm::Value *CodeGenFunction::EmitSEHExceptionCode() {
  assert(!SEHCodeSlotStack.empty() && "emitting EH code outside of __except");
  return Builder.CreateLoad(SEHCodeSlotStack.back());
}

llvm::Value *CodeGenFunction::EmitSEHAbnormalTermination() {
  if (SEHAbnormalTerminationSlot.isValid()) {
    llvm::Value *Val = Builder.CreateLoad(SEHAbnormalTerminationSlot);
    return Builder.CreateZExt(Val, Int32Ty);
  }
  // Abnormal termination is just the first parameter to the outlined finally
  // helper.
  auto AI = CurFn->arg_begin();
  return Builder.CreateZExt(&*AI, Int32Ty);
}

void CodeGenFunction::pushSEHCleanup(CleanupKind Kind,
                                     llvm::Function *FinallyFunc) {
  EHStack.pushCleanup<PerformSEHFinally>(
      static_cast<CleanupKind>(Kind | SEHFinallyCleanup), FinallyFunc);
}

void CodeGenFunction::EnterSEHTryStmt(const SEHTryStmt &S) {
  CodeGenFunction HelperCGF(CGM, /*suppressNewContext=*/true);
  HelperCGF.ParentCGF = this;
  if (const SEHFinallyStmt *Finally = S.getFinallyHandler()) {
    SEHFinallyLocalFinder Locals;
    Locals.Visit(Finally->getBlock());
    SEHFinallyBailoutFinder Bailouts(Locals);
    Bailouts.Visit(Finally->getBlock());

    Address BailoutSlot = Address::invalid();
    if (!Bailouts.Statements.empty()) {
      BailoutSlot =
          CreateTempAlloca(Int32Ty, getIntAlign(), "seh.finally.bailout");
      HelperCGF.SEHFinallyBailoutParentAlloca = BailoutSlot;
      for (auto [Index, Bailout] : llvm::enumerate(Bailouts.Statements))
        HelperCGF.SEHFinallyBailoutStmtToCode[Bailout] = Index + 1;
    }

    bool HasReturn = llvm::any_of(
        Bailouts.Statements, [](const Stmt *S) { return isa<ReturnStmt>(S); });
    if (HasReturn) {
      CodeGenFunction &RootCGF = getSEHRootCGF();
      HelperCGF.SEHFinallyParentReturnType = RootCGF.FnRetTy;
      HelperCGF.SEHFinallyParentFnInfo = RootCGF.CurFnInfo;
      if (RootCGF.ReturnValue.isValid()) {
        if (isa<llvm::AllocaInst>(RootCGF.ReturnValue.getBasePointer())) {
          HelperCGF.SEHFinallyReturnValueParentAlloca = RootCGF.ReturnValue;
          HelperCGF.SEHFinallyReturnValueIsIndirect = false;
        } else {
          HelperCGF.SEHFinallyReturnValueParentAlloca =
              RootCGF.getOrCreateSEHReturnValuePtrSlot();
          HelperCGF.SEHFinallyReturnValueIsIndirect = true;
          HelperCGF.SEHFinallyReturnValueElementType =
              RootCGF.ReturnValue.getElementType();
          HelperCGF.SEHFinallyReturnValueAlignment =
              RootCGF.ReturnValue.getAlignment();
        }
      }
      HelperCGF.SEHFinallyNonNRVOLocals = SEHFinallyNonNRVOLocals;
      for (const Stmt *Bailout : Bailouts.Statements) {
        if (const auto *R = dyn_cast<ReturnStmt>(Bailout)) {
          if (const VarDecl *NRVOCand = R->getNRVOCandidate()) {
            if (RootCGF.NRVOFlags.contains(NRVOCand) &&
                !llvm::is_contained(HelperCGF.SEHFinallyNRVOCandidates,
                                    NRVOCand))
              HelperCGF.SEHFinallyNRVOCandidates.push_back(NRVOCand);
          }
        }
      }
    }

    // Outline the finally block.
    llvm::Function *FinallyFunc =
        HelperCGF.GenerateSEHFinallyFunction(*this, *Finally);

    if (BailoutSlot.isValid()) {
      SEHFinallyBailoutInfo &Info = SEHFinallyBailouts[FinallyFunc];
      Info.DestinationSlot = BailoutSlot;
      Info.Statements = std::move(Bailouts.Statements);

      EHCatchScope *CatchScope = EHStack.pushCatch(1);
      llvm::Function *Filter = GenerateSEHLocalUnwindFunction();
      CatchScope->setHandler(0, Filter,
                             createBasicBlock("__except.localunwind"));
      SEHFinallyLocalUnwindScopes[&S] = FinallyFunc;
    }

    // Push a cleanup for __finally blocks.
    EHStack.pushCleanup<PerformSEHFinally>(NormalAndEHSEHFinallyCleanup,
                                           FinallyFunc);
    return;
  }

  // Otherwise, we must have an __except block.
  const SEHExceptStmt *Except = S.getExceptHandler();
  assert(Except);
  EHCatchScope *CatchScope = EHStack.pushCatch(1);
  // Allocate the exception code slot now so x86-32 filter helpers can write to
  // it, but defer pushing it onto SEHCodeSlotStack until entering the __except
  // block in ExitSEHTryStmt. That way GetExceptionCode() inside this __try body
  // (or a nested __finally) still reads any enclosing __except block's code.
  Address CodeSlot =
      CreateMemTempWithoutCast(getContext().IntTy, "__exception_code");
  SEHPendingCodeSlots.emplace_back(&S, CodeSlot);

  // If the filter is known to evaluate to 1, then we can use the clause
  // "catch i8* null". We can't do this on x86 because the filter has to save
  // the exception code, nor on Windows NT MIPS/PowerPC because
  // __C_specific_handler calls HandlerAddress unconditionally without checking
  // for literal 1.
  llvm::Constant *C =
    ConstantEmitter(*this).tryEmitAbstract(Except->getFilterExpr(),
                                           getContext().IntTy);
  const llvm::Triple &Triple = CGM.getTarget().getTriple();
  if (Triple.getArch() != llvm::Triple::x86 && !Triple.isMIPS() &&
      !Triple.isPPC32() && !Triple.isAlpha() && C && C->isOneValue()) {
    CatchScope->setCatchAllHandler(0, createBasicBlock("__except"));
  } else {
    // In general, we have to emit an outlined filter function. Use the function
    // in place of the RTTI typeinfo global that C++ EH uses.
    HelperCGF.SEHFilterCodeSlotParentAlloca = CodeSlot;
    llvm::Function *FilterFunc =
        HelperCGF.GenerateSEHFilterFunction(*this, *Except);
    CatchScope->setHandler(0, FilterFunc, createBasicBlock("__except.ret"));
  }

  // Push a lightweight normal-only cleanup so every normal exit edge leaving
  // __try (fallthrough, __leave, goto, break, continue, return) emits
  // llvm.seh.try.end() before transferring control outside the scope.
  EHStack.pushCleanup<EmitSEHTryScopeEnd>(NormalCleanup);
}

void CodeGenFunction::ExitSEHTryStmt(const SEHTryStmt &S) {
  // Just pop the cleanup if it's a __finally block.
  if (S.getFinallyHandler()) {
    PopCleanupBlock();

    auto LocalUnwindIt = SEHFinallyLocalUnwindScopes.find(&S);
    if (LocalUnwindIt == SEHFinallyLocalUnwindScopes.end())
      return;

    EHCatchScope &CatchScope = cast<EHCatchScope>(*EHStack.begin());
    if (!CatchScope.hasEHBranches()) {
      CatchScope.clearHandlerBlocks();
      EHStack.popCatch();
      SEHFinallyLocalUnwindScopes.erase(LocalUnwindIt);
      return;
    }

    auto BailoutIt = SEHFinallyBailouts.find(LocalUnwindIt->second);
    assert(BailoutIt != SEHFinallyBailouts.end());
    bool IsX86 = CGM.getTarget().getTriple().getArch() == llvm::Triple::x86;
    if (IsX86 && !BailoutIt->second.DispatchBlock) {
      EmitBlock(createBasicBlock("seh.finally.bailout.dispatch"));
      BailoutIt->second.DispatchBlock = emitSEHFinallyBailoutDispatch(
          *this, BailoutIt->second, /*CheckForBailout=*/false);
    }

    llvm::BasicBlock *Continue = createBasicBlock("__finally.cont");
    if (HaveInsertPoint())
      Builder.CreateBr(Continue);

    emitCatchDispatchBlock(*this, CatchScope);
    llvm::BasicBlock *CatchPadBB = CatchScope.getHandler(0).Block;
    EHStack.popCatch();

    EmitBlockAfterUses(CatchPadBB);
    llvm::CatchPadInst *CPI =
        cast<llvm::CatchPadInst>(CatchPadBB->getFirstNonPHIIt());
    if (IsX86) {
      Builder.CreateCatchRet(CPI, BailoutIt->second.DispatchBlock);
    } else {
      llvm::BasicBlock *Resume =
          createBasicBlock("seh.finally.localunwind.resume");
      Builder.CreateCatchRet(CPI, Resume);
      EmitBlock(Resume);
      emitSEHFinallyBailoutDispatch(*this, BailoutIt->second,
                                    /*CheckForBailout=*/false);
    }
    EmitBlock(Continue);
    SEHFinallyLocalUnwindScopes.erase(LocalUnwindIt);
    return;
  }

  // Emit llvm.seh.try.end() on every normal exit edge leaving the __try body.
  PopCleanupBlock();

  // Otherwise, we must have an __except block.
  const SEHExceptStmt *Except = S.getExceptHandler();
  assert(Except && "__try must have __finally xor __except");
  EHCatchScope &CatchScope = cast<EHCatchScope>(*EHStack.begin());
  assert(!SEHPendingCodeSlots.empty() &&
         SEHPendingCodeSlots.back().first == &S &&
         "missing pending SEH exception code slot");
  Address CodeSlot = SEHPendingCodeSlots.back().second;
  SEHPendingCodeSlots.pop_back();

  // Don't emit the __except block if the __try block is unreachable.
  if (!CatchScope.hasEHBranches()) {
    // Even though we skip emitting the __except body, diagnose variables
    // with non-trivial destructors that would normally be caught by
    // EmitAutoVarCleanups.
    if (getLangOpts().CXXExceptions && currentFunctionUsesSEHTry())
      for (const Stmt *S : Except->getBlock()->body())
        if (const auto *DS = dyn_cast<DeclStmt>(S))
          for (const Decl *D : DS->decls())
            if (const auto *VD = dyn_cast<VarDecl>(D))
              if (VD->needsDestruction(getContext()))
                getContext().getDiagnostics().Report(
                    VD->getLocation(), diag::err_seh_object_unwinding);
    CatchScope.clearHandlerBlocks();
    EHStack.popCatch();
    return;
  }

  // The fall-through block.
  llvm::BasicBlock *ContBB = createBasicBlock("__try.cont");

  // We just emitted the body of the __try; jump to the continue block.
  if (HaveInsertPoint())
    Builder.CreateBr(ContBB);

  // Check if our filter function returned true.
  emitCatchDispatchBlock(*this, CatchScope);

  // Grab the block before we pop the handler.
  llvm::BasicBlock *CatchPadBB = CatchScope.getHandler(0).Block;
  EHStack.popCatch();

  EmitBlockAfterUses(CatchPadBB);

  // __except blocks don't get outlined into funclets, so immediately do a
  // catchret.
  llvm::CatchPadInst *CPI =
      cast<llvm::CatchPadInst>(CatchPadBB->getFirstNonPHIIt());
  llvm::BasicBlock *ExceptBB = createBasicBlock("__except");
  Builder.CreateCatchRet(CPI, ExceptBB);
  EmitBlock(ExceptBB);

  // Activate this __except block's exception code slot.
  SEHCodeSlotStack.push_back(CodeSlot);

  // On Win64, the exception code is returned in EAX. Copy it into the slot.
  if (CGM.getTarget().getTriple().getArch() != llvm::Triple::x86) {
    llvm::Function *SEHCodeIntrin =
        CGM.getIntrinsic(llvm::Intrinsic::eh_exceptioncode);
    llvm::Value *Code = Builder.CreateCall(SEHCodeIntrin, {CPI});
    Builder.CreateStore(Code, SEHCodeSlotStack.back());
  }

  // Emit the __except body.
  EmitStmt(Except->getBlock());

  // End the lifetime of the exception code.
  SEHCodeSlotStack.pop_back();

  if (HaveInsertPoint())
    Builder.CreateBr(ContBB);

  EmitBlock(ContBB);
}

void CodeGenFunction::EmitSEHLeaveStmt(const SEHLeaveStmt &S) {
  // If this code is reachable then emit a stop point (if generating
  // debug info). We have to do this ourselves because we are on the
  // "simple" statement path.
  if (HaveInsertPoint())
    EmitStopPoint(&S);

  if (EmitSEHFinallyBailout(S))
    return;

  // This must be a __leave from a __finally block that had no bailout
  // dispatch (or otherwise outside any __try scope).
  if (!isSEHTryScope()) {
    Builder.CreateUnreachable();
    Builder.ClearInsertionPoint();
    return;
  }

  EmitBranchThroughCleanup(*SEHTryEpilogueStack.back());
}
