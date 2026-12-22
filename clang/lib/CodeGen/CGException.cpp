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
#include "CGOpenMPRuntime.h"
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
    const llvm::Triple &T = getTarget().getTriple();
    bool HasVCRuntime140 =
        T.isX86() || T.isAArch64() || T.isARM() || T.isThumb();
    if (HasVCRuntime140 &&
        getLangOpts().isCompatibleWithMSVC(LangOptions::MSVC2015))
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
  return CodeGenUtils::useMSVCNoexceptEHMetadata(
      CGF.getTarget(), CGF.getLangOpts(), getEHPersonality(CGF));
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
      CodeGenUtils::getCXXEHPersonality(getTarget(), CodeGenOpts, LangOpts);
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

    // Volatilize all blocks in Try, till current insert point.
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

// Recursively walk through blocks in a __try and make all memory instructions
// volatile.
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
static bool isOutlinedStmtBody(const Stmt *S) {
  return isa<LambdaExpr, BlockExpr, CapturedStmt>(S);
}

static bool stmtContainsReturn(const Stmt *S) {
  if (!S || isOutlinedStmtBody(S))
    return false;
  if (isa<ReturnStmt>(S))
    return true;
  for (const Stmt *Child : S->children())
    if (stmtContainsReturn(Child))
      return true;
  return false;
}

static bool hasNonTrivialReturnDestructor(CodeGenFunction &RootCGF) {
  QualType RetTy = RootCGF.FnRetTy;
  return RootCGF.ReturnValue.isValid() && !RetTy.isNull() &&
         !RetTy->isVoidType() && !RetTy->isReferenceType() &&
         !RetTy.isTriviallyCopyableType(RootCGF.getContext()) &&
         RetTy.isDestructedType() != QualType::DK_none;
}

/// Return the move or copy constructor to use when committing a staged return
/// value inside an outlined SEH __finally helper, or nullptr if the transfer is
/// bitwise/trivial (or no usable constructor exists).
static const CXXConstructorDecl *
findSEHStagingTransferCtor(ASTContext &Ctx, QualType Ty) {
  if (Ty.isNull() || Ty->isVoidType() || Ty->isReferenceType() ||
      Ty.isTriviallyCopyableType(Ctx))
    return nullptr;
  const CXXRecordDecl *RD = Ty->getAsCXXRecordDecl();
  if (!RD || !RD->hasDefinition())
    return nullptr;

  const CXXConstructorDecl *BestMove = nullptr;
  const CXXConstructorDecl *BestCopy = nullptr;
  for (const CXXConstructorDecl *Ctor : RD->ctors()) {
    if (Ctor->isDeleted() || Ctor->isInvalidDecl() || Ctor->isConsteval() ||
        Ctor->isVariadic() || Ctor->getNumParams() != 1)
      continue;
    QualType ParamTy = Ctor->getParamDecl(0)->getType();
    if (!ParamTy->isReferenceType() ||
        ParamTy.getNonReferenceType().isVolatileQualified())
      continue;
    // Avoid synthesizing a call to an undefined defaulted non-trivial
    // constructor or an undefined private non-copyable declaration.
    if (!Ctor->isTrivial()) {
      if (Ctor->isDefaulted() && !Ctor->isDefined())
        continue;
      if (Ctor->getAccess() != AS_public && !Ctor->isDefined())
        continue;
    }
    if (Ctor->isMoveConstructor()) {
      if (!BestMove || Ctor->isTrivial())
        BestMove = Ctor;
    } else if (Ctor->isCopyConstructor()) {
      if (!BestCopy || Ctor->isTrivial())
        BestCopy = Ctor;
    }
  }
  return BestMove ? BestMove : BestCopy;
}

static bool canStageSEHFinallyReturnValue(ASTContext &Ctx, QualType Ty) {
  if (Ty.isNull() || Ty->isVoidType())
    return false;
  if (Ty->isReferenceType() || Ty.isTriviallyCopyableType(Ctx))
    return true;
  const CXXRecordDecl *RD = Ty->getAsCXXRecordDecl();
  if (!RD || !RD->hasDefinition())
    return false;
  if (findSEHStagingTransferCtor(Ctx, Ty) != nullptr)
    return true;
  if (RD->hasSimpleMoveConstructor() &&
      !RD->needsOverloadResolutionForMoveConstructor() &&
      RD->hasTrivialMoveConstructor())
    return true;
  if (RD->hasSimpleCopyConstructor() &&
      !RD->needsOverloadResolutionForCopyConstructor() &&
      RD->hasTrivialCopyConstructor())
    return true;
  return false;
}

static Address getActiveSEHReturnValueFlag(CodeGenFunction &CGF) {
  if (CGF.isOutlinedSEHFinally())
    return CGF.SEHHelper->FinallyExit->ReturnValueActiveSlot;
  if (CGF.SEHHost)
    return CGF.SEHHost->ReturnValueActiveSlot;
  return Address::invalid();
}

static void emitDestroyIfActiveSEHFinallyReturnValue(CodeGenFunction &CGF) {
  Address ActiveSlot = getActiveSEHReturnValueFlag(CGF);
  Address RetValAddr =
      CGF.isOutlinedSEHFinally()
          ? CGF.SEHHelper->FinallyExit->ReturnValueSlot
          : CGF.ReturnValue;
  QualType RetTy =
      CGF.isOutlinedSEHFinally()
          ? CGF.SEHHelper->FinallyExit->ParentReturnType
          : CGF.FnRetTy;
  if (!ActiveSlot.isValid() || !RetValAddr.isValid() || RetTy.isNull())
    return;
  QualType::DestructionKind DtorKind = RetTy.isDestructedType();
  if (DtorKind == QualType::DK_none)
    return;

  llvm::Value *IsActive = CGF.Builder.CreateLoad(ActiveSlot, "seh.retval.active");
  llvm::BasicBlock *DestroyBB = CGF.createBasicBlock("seh.retval.destroy");
  llvm::BasicBlock *DoneBB = CGF.createBasicBlock("seh.retval.done");
  CGF.Builder.CreateCondBr(IsActive, DestroyBB, DoneBB);
  CGF.EmitBlock(DestroyBB);
  CGF.Builder.CreateStore(CGF.Builder.getFalse(), ActiveSlot);
  CGF.emitDestroy(RetValAddr, RetTy, CGF.getDestroyer(DtorKind),
                  /*useEHCleanupForArray=*/false);
  CGF.EmitBranch(DoneBB);
  CGF.EmitBlock(DoneBB);
}

struct DestroyActiveSEHFinallyReturnValue final : EHScopeStack::Cleanup {
  void Emit(CodeGenFunction &CGF, Flags F) override {
    emitDestroyIfActiveSEHFinallyReturnValue(CGF);
  }
};

static void emitDestroyIfActiveSEHFinallyStaging(CodeGenFunction &CGF) {
  if (!CGF.isOutlinedSEHFinally() || !CGF.HaveInsertPoint())
    return;
  auto &Exit = *CGF.SEHHelper->FinallyExit;
  Address ActiveSlot = Exit.ReturnValueStagingActiveSlot;
  Address StagingAddr = Exit.ReturnValueStaging;
  QualType RetTy = Exit.ParentReturnType;
  if (!ActiveSlot.isValid() || !StagingAddr.isValid() || RetTy.isNull())
    return;
  QualType::DestructionKind DtorKind = RetTy.isDestructedType();
  if (DtorKind == QualType::DK_none)
    return;

  llvm::Value *IsActive =
      CGF.Builder.CreateLoad(ActiveSlot, "seh.retval.staging.active");
  llvm::BasicBlock *DestroyBB =
      CGF.createBasicBlock("seh.retval.staging.destroy");
  llvm::BasicBlock *DoneBB = CGF.createBasicBlock("seh.retval.staging.done");
  CGF.Builder.CreateCondBr(IsActive, DestroyBB, DoneBB);
  CGF.EmitBlock(DestroyBB);
  CGF.Builder.CreateStore(CGF.Builder.getFalse(), ActiveSlot);
  CGF.emitDestroy(StagingAddr, RetTy, CGF.getDestroyer(DtorKind),
                  /*useEHCleanupForArray=*/false);
  CGF.EmitBranch(DoneBB);
  CGF.EmitBlock(DoneBB);
}

struct DestroyActiveSEHFinallyStaging final : EHScopeStack::Cleanup {
  void Emit(CodeGenFunction &CGF, Flags F) override {
    emitDestroyIfActiveSEHFinallyStaging(CGF);
  }
};

static llvm::BasicBlock *emitSEHFinallyBailoutDispatch(
    CodeGenFunction &CGF, CodeGenFunction::SEHHostState::BailoutInfo &Info,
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

    if (const auto *R = dyn_cast<ReturnStmt>(S)) {
      if (!Info.ChildWritesToStaging && CGF.isOutlinedSEHFinally() &&
          CGF.SEHHelper->FinallyExit->ReturnValueStagingActiveSlot.isValid())
        emitDestroyIfActiveSEHFinallyStaging(CGF);
      if (!CGF.EmitSEHFinallyBailout(*R, Info.ChildWritesToStaging)) {
        if (CGF.isOutlinedSEHFilter()) {
          CGF.Builder.CreateUnreachable();
          CGF.Builder.ClearInsertionPoint();
        } else {
          CGF.EmitBranchThroughCleanup(CGF.ReturnBlock);
        }
      }
      continue;
    }

    // Any non-return bailout (goto/break/continue/__leave) aborts any staged
    // return object owned by this outlined __finally helper, and if landing
    // locally without staging aborts any pending return object in ReturnValue.
    auto isLocalNonReturnBailout = [&](const Stmt *Bailout) -> bool {
      if (!CGF.IsOutlinedSEHHelper)
        return true;
      if (const auto *G = dyn_cast<GotoStmt>(Bailout))
        return !CGF.isOutlinedSEHFinally() ||
               !CGF.SEHHelper->FinallyExit->StmtToCode.contains(G);
      if (const auto *LC = dyn_cast<LoopControlStmt>(Bailout))
        return CGF.TryGetDestForLoopControlStmt(*LC) != nullptr;
      if (isa<SEHLeaveStmt>(Bailout))
        return CGF.isSEHTryScope();
      return false;
    };
    if (CGF.isOutlinedSEHFinally() &&
        CGF.SEHHelper->FinallyExit->ReturnValueStagingActiveSlot.isValid()) {
      emitDestroyIfActiveSEHFinallyStaging(CGF);
    } else if (isLocalNonReturnBailout(S)) {
      emitDestroyIfActiveSEHFinallyReturnValue(CGF);
    }

    if (const auto *G = dyn_cast<GotoStmt>(S)) {
      if (!CGF.EmitSEHFinallyBailout(*G)) {
        if (CGF.isOutlinedSEHFilter() &&
            !CGF.SEHHelper->FilterLocalLabels.contains(G->getLabel())) {
          CGF.Builder.CreateUnreachable();
          CGF.Builder.ClearInsertionPoint();
        } else {
          CGF.EmitBranchThroughCleanup(CGF.getJumpDestForLabel(G->getLabel()));
        }
      }
    } else if (const auto *LC = dyn_cast<LoopControlStmt>(S)) {
      if (const auto *Dest = CGF.TryGetDestForLoopControlStmt(*LC)) {
        CGF.EmitBranchThroughCleanup(isa<BreakStmt>(LC) ? Dest->BreakBlock
                                                        : Dest->ContinueBlock);
      } else if (!CGF.EmitSEHFinallyBailout(*LC)) {
        CGF.Builder.CreateUnreachable();
        CGF.Builder.ClearInsertionPoint();
      }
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

    // Always pass the immediate enclosing function's frame pointer so nested
    // SEH helpers can recover both immediate-parent locals and, via the
    // spilled frame_pointer chain, locals from any outer ancestor.
    QualType ArgTys[2] = {Context.UnsignedCharTy, Context.VoidPtrTy};
    llvm::Function *LocalAddrFn =
        CGM.getIntrinsic(llvm::Intrinsic::localaddress);
    llvm::Value *FP = CGF.Builder.CreateCall(LocalAddrFn);

    llvm::Value *IsForEH =
        llvm::ConstantInt::get(CGF.ConvertType(ArgTys[0]), F.isForEHCleanup());

    // Except __leave and fall-through at the end (destination index 0), all
    // other exits in a __try (return/goto/continue/break) are abnormal
    // terminations.
    if (!F.isForEHCleanup() && F.hasNormalCleanupDest()) {
      Address Addr = CGF.getNormalCleanupDestSlot();
      llvm::Value *Load = CGF.Builder.CreateLoad(Addr, "cleanup.dest");
      llvm::Value *Zero = llvm::Constant::getNullValue(CGM.Int32Ty);
      IsForEH = CGF.Builder.CreateICmpNE(Load, Zero);
    }

    Args.add(RValue::get(IsForEH), ArgTys[0]);
    Args.add(RValue::get(FP), ArgTys[1]);

    const CGFunctionInfo &FnInfo =
        CGM.getTypes().arrangeBuiltinFunctionCall(Context.VoidTy, Args);
    auto Callee = CGCallee::forDirect(OutlinedFinally);

    CodeGenFunction::SEHHostState::BailoutInfo *BailoutInfo = nullptr;
    if (CGF.SEHHost) {
      auto It = CGF.SEHHost->FinallyBailouts.find(OutlinedFinally);
      if (It != CGF.SEHHost->FinallyBailouts.end() &&
          It->second.DestinationSlot.isValid())
        BailoutInfo = &It->second;
    }
    if (BailoutInfo)
      CGF.Builder.CreateStore(CGF.Builder.getInt32(0),
                              BailoutInfo->DestinationSlot);

    CGF.EmitCall(FnInfo, Callee, ReturnValueSlot(), Args);

    // A jump out of an outlined finally cannot directly target a block in the
    // parent function. Dispatch it after the helper returns instead.
    if (BailoutInfo && !F.isForEHCleanup() && CGF.HaveInsertPoint())
      emitSEHFinallyBailoutDispatch(CGF, *BailoutInfo,
                                    /*CheckForBailout=*/true);

    if (BailoutInfo && F.isForEHCleanup() && CGF.HaveInsertPoint()) {
      llvm::Value *Destination = CGF.Builder.CreateLoad(
          BailoutInfo->DestinationSlot, "seh.finally.bailout");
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

struct SEHFinallyLocalFinder : ConstStmtVisitor<SEHFinallyLocalFinder> {
  llvm::DenseSet<const LabelDecl *> Labels;
  llvm::DenseSet<const Stmt *> BreakContinueTargets;

  void Visit(const Stmt *S) {
    if (!S || isOutlinedStmtBody(S))
      return;
    if (const auto *ES = dyn_cast<SEHExceptStmt>(S)) {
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

struct SEHFinallyExitPlan {
  llvm::SmallVector<const Stmt *, 4> Statements;
  llvm::SmallVector<const Stmt *, 2> UnreachableEscapes;
  bool HasReturn = false;
  bool HasDirectReturn = false;
  bool HasReturnInNestedTry = false;
  bool HasNestedSEHTry = false;
};

static bool isBailoutDispatchable(const CodeGenFunction &ParentCGF,
                                  const Stmt &S) {
  if (ParentCGF.isOutlinedSEHFinally()) {
    auto It = ParentCGF.SEHHelper->FinallyExit->StmtToCode.find(&S);
    if (It != ParentCGF.SEHHelper->FinallyExit->StmtToCode.end())
      return It->second != 0;
    return true;
  }
  if (!ParentCGF.isOutlinedSEHFilter())
    return true;
  if (const auto *G = dyn_cast<GotoStmt>(&S))
    return ParentCGF.SEHHelper->FilterLocalLabels.contains(G->getLabel());
  if (const auto *LC = dyn_cast<LoopControlStmt>(&S))
    return ParentCGF.TryGetDestForLoopControlStmt(*LC) != nullptr;
  if (isa<SEHLeaveStmt>(&S))
    return ParentCGF.isSEHTryScope();
  return false; // ReturnStmt cannot escape an __except filter.
}

struct SEHFinallyExitAnalyzer : ConstStmtVisitor<SEHFinallyExitAnalyzer> {
  const CodeGenFunction &ParentCGF;
  const SEHFinallyLocalFinder &Locals;
  SEHFinallyExitPlan Plan;
  unsigned LoopDepth = 0;
  unsigned BreakDepth = 0;
  unsigned SEHTryDepth = 0;
  unsigned NestedFinallyDepth = 0;

  SEHFinallyExitAnalyzer(const CodeGenFunction &ParentCGF,
                         const SEHFinallyLocalFinder &Locals)
      : ParentCGF(ParentCGF), Locals(Locals) {}

  void recordEscape(const Stmt *S) {
    if (!isBailoutDispatchable(ParentCGF, *S)) {
      Plan.UnreachableEscapes.push_back(S);
      return;
    }
    Plan.Statements.push_back(S);
  }

  void Visit(const Stmt *S) {
    if (!S || isOutlinedStmtBody(S))
      return;

    if (const auto *TS = dyn_cast<SEHTryStmt>(S)) {
      Plan.HasNestedSEHTry = true;
      ++SEHTryDepth;
      Visit(TS->getTryBlock());
      --SEHTryDepth;
      if (const auto *FS = TS->getFinallyHandler()) {
        ++NestedFinallyDepth;
        Visit(FS->getBlock());
        --NestedFinallyDepth;
      } else if (const auto *ES = TS->getExceptHandler()) {
        Visit(ES->getBlock());
      }
      return;
    }

    bool IsLoop =
        isa<WhileStmt, DoStmt, ForStmt, CXXForRangeStmt, ObjCForCollectionStmt>(
            S);
    bool IsBreakTarget = IsLoop || isa<SwitchStmt>(S);
    LoopDepth += IsLoop;
    BreakDepth += IsBreakTarget;
    ConstStmtVisitor<SEHFinallyExitAnalyzer>::Visit(S);
    for (const Stmt *Child : S->children())
      Visit(Child);
    BreakDepth -= IsBreakTarget;
    LoopDepth -= IsLoop;
  }

  void VisitGotoStmt(const GotoStmt *S) {
    if (!Locals.Labels.contains(S->getLabel()))
      recordEscape(S);
  }

  void VisitBreakStmt(const BreakStmt *S) {
    bool IsLocal =
        S->isNamed()
            ? Locals.BreakContinueTargets.contains(S->getNamedLoopOrSwitch())
            : BreakDepth != 0;
    if (!IsLocal)
      recordEscape(S);
  }

  void VisitContinueStmt(const ContinueStmt *S) {
    bool IsLocal =
        S->isNamed()
            ? Locals.BreakContinueTargets.contains(S->getNamedLoopOrSwitch())
            : LoopDepth != 0;
    if (!IsLocal)
      recordEscape(S);
  }

  void VisitReturnStmt(const ReturnStmt *S) {
    if (!isBailoutDispatchable(ParentCGF, *S)) {
      Plan.UnreachableEscapes.push_back(S);
      return;
    }
    Plan.Statements.push_back(S);
    Plan.HasReturn = true;
    if (NestedFinallyDepth == 0)
      Plan.HasDirectReturn = true;
    if (SEHTryDepth > 0)
      Plan.HasReturnInNestedTry = true;
  }

  void VisitSEHLeaveStmt(const SEHLeaveStmt *S) {
    if (SEHTryDepth == 0)
      recordEscape(S);
  }
};

static SEHFinallyExitPlan analyzeSEHFinallyExits(const CodeGenFunction &Parent,
                                                 const Stmt *FinallyBlock) {
  SEHFinallyLocalFinder Locals;
  Locals.Visit(FinallyBlock);
  SEHFinallyExitAnalyzer Analyzer(Parent, Locals);
  Analyzer.Visit(FinallyBlock);
  return std::move(Analyzer.Plan);
}

/// Walk up the lexical ParentCGF chain to find the outermost ancestor owning
/// \p VD directly in its LocalDeclMap.
static std::pair<CodeGenFunction *, Address>
findOwningSEHLocal(CodeGenFunction &StartParent, const VarDecl *VD) {
  CodeGenFunction *Owner = nullptr;
  Address OwnerAddr = Address::invalid();
  for (CodeGenFunction *Cur = &StartParent; Cur; Cur = Cur->ParentCGF) {
    auto It = Cur->findLocalDecl(VD);
    if (It != Cur->localDeclMapEnd()) {
      Owner = Cur;
      OwnerAddr = It->second;
    } else if (Owner) {
      break;
    }
  }
  return {Owner, OwnerAddr};
}

/// Find the outermost ancestor owning VLA size expression \p SizeExpr.
static CodeGenFunction *findOwningVLASizeCGF(CodeGenFunction &StartParent,
                                             const Expr *SizeExpr) {
  CodeGenFunction *Owner = nullptr;
  for (CodeGenFunction *Cur = &StartParent; Cur; Cur = Cur->ParentCGF)
    if (Cur->hasVLASize(SizeExpr))
      Owner = Cur;
  return Owner;
}

/// Find the active SEH exception code slot and its owning ancestor CGF.
static std::pair<CodeGenFunction *, Address>
findOwningSEHCodeSlot(CodeGenFunction &ParentCGF) {
  if (ParentCGF.SEHCodeSlotStack.empty())
    return {nullptr, Address::invalid()};
  if (ParentCGF.SEHHelper && ParentCGF.SEHHelper->InheritedCodeSlot.first &&
      ParentCGF.SEHCodeSlotStack.size() == 1)
    return ParentCGF.SEHHelper->InheritedCodeSlot;
  return {&ParentCGF, ParentCGF.SEHCodeSlotStack.back()};
}

/// Find the active SEH abnormal_termination slot and its owning ancestor CGF.
static std::pair<CodeGenFunction *, Address>
findOwningSEHAbnTermSlot(CodeGenFunction &ParentCGF) {
  if (ParentCGF.isOutlinedSEHFinally() &&
      ParentCGF.SEHHelper->AbnormalTerminationSlot.isValid())
    return {&ParentCGF, ParentCGF.SEHHelper->AbnormalTerminationSlot};
  if (ParentCGF.SEHHelper && ParentCGF.SEHHelper->InheritedAbnTermSlot.first)
    return ParentCGF.SEHHelper->InheritedAbnTermSlot;
  return {nullptr, Address::invalid()};
}

/// Find the nearest enclosing outlined SEH filter CGF that owns SEHInfo.
static CodeGenFunction *findOwningSEHInfoCGF(CodeGenFunction &ParentCGF) {
  for (CodeGenFunction *Cur = &ParentCGF; Cur; Cur = Cur->ParentCGF)
    if (Cur->isOutlinedSEHFilter() && Cur->SEHInfo)
      return Cur;
  return nullptr;
}

/// Find the enclosing lambda capture field for \p D across lexical ancestors.
static FieldDecl *findEnclosingLambdaCaptureField(
    const CodeGenFunction &StartParent, const ValueDecl *D) {
  for (const CodeGenFunction *Cur = &StartParent; Cur; Cur = Cur->ParentCGF)
    if (auto It = Cur->LambdaCaptureFields.find(D);
        It != Cur->LambdaCaptureFields.end())
      return It->second;
  return nullptr;
}

/// Find all local variables, lambda captures, VLA dimensions, and SEH
/// intrinsics captured by an outlined SEH filter or __finally block.
struct SEHCaptureCollector : ConstStmtVisitor<SEHCaptureCollector> {
  CodeGenFunction &ParentCGF;
  const VarDecl *ParentThis;
  bool IsFilter;
  unsigned NestedExceptDepth = 0;
  unsigned NestedFilterDepth = 0;
  unsigned NestedFinallyDepth = 0;
  llvm::SmallSetVector<const VarDecl *, 4> Captures;
  llvm::SmallSetVector<const ValueDecl *, 4> LambdaCaptureDecls;
  llvm::SmallSetVector<const Expr *, 4> CapturedVLASizeExprs;
  std::pair<CodeGenFunction *, Address> SEHCodeSlot = {nullptr,
                                                       Address::invalid()};
  CodeGenFunction *SEHInfoOwner = nullptr;
  bool NeedsAbnormalTermination = false;
  bool NeedsVAList = false;

  SEHCaptureCollector(CodeGenFunction &ParentCGF, const VarDecl *ParentThis,
                      bool IsFilter)
      : ParentCGF(ParentCGF), ParentThis(ParentThis), IsFilter(IsFilter) {}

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
            if (findOwningVLASizeCGF(ParentCGF, Size))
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

  /// Unified capture recorder shared by DeclRefExpr, BlockExpr, and
  /// CapturedStmt so lambda-captured variables, C++20 structured bindings, and
  /// VLA types are always handled consistently.
  void recordDeclCapture(const ValueDecl *D, bool RefersToEnclosing) {
    if (!D)
      return;
    bool IsLambdaCapture = findEnclosingLambdaCaptureField(ParentCGF, D) != nullptr;
    if (RefersToEnclosing || IsLambdaCapture) {
      if (ParentThis)
        Captures.insert(ParentThis);
      if (IsLambdaCapture) {
        LambdaCaptureDecls.insert(D);
        visitType(D->getType());
        return;
      }
    }
    if (const auto *BD = dyn_cast<BindingDecl>(D)) {
      if (const auto *DD = dyn_cast_or_null<VarDecl>(BD->getDecomposedDecl()))
        recordDeclCapture(DD, /*RefersToEnclosing=*/false);
      if (const VarDecl *HV = BD->getHoldingVar())
        recordDeclCapture(HV, /*RefersToEnclosing=*/false);
      if (const Expr *Binding = BD->getBinding())
        Visit(Binding);
      return;
    }
    if (const auto *VD = dyn_cast<VarDecl>(D)) {
      if (VD->isLocalVarDeclOrParm() && VD->hasLocalStorage()) {
        Captures.insert(VD);
        visitType(VD->getType());
      }
    }
  }

  bool foundCaptures() const {
    return !Captures.empty() || !LambdaCaptureDecls.empty() ||
           !CapturedVLASizeExprs.empty() || SEHCodeSlot.first != nullptr ||
           SEHInfoOwner != nullptr || NeedsAbnormalTermination || NeedsVAList;
  }

  void Visit(const Stmt *S) {
    if (const auto *LE = dyn_cast<LambdaExpr>(S)) {
      // Only visit capture initializers and captured VLA types, which execute
      // in this outlined SEH helper; do not recurse into the lambda body.
      for (const FieldDecl *FD : LE->getLambdaClass()->fields())
        if (FD->hasCapturedVLAType())
          visitType(QualType(FD->getCapturedVLAType(), 0));
      for (const Expr *Init : LE->capture_inits())
        if (Init)
          Visit(Init);
      return;
    }
    if (const auto *BE = dyn_cast<BlockExpr>(S)) {
      const BlockDecl *BD = BE->getBlockDecl();
      for (const BlockDecl::Capture &C : BD->captures()) {
        recordDeclCapture(C.getVariable(), /*RefersToEnclosing=*/false);
        if (const Expr *CopyExpr = C.getCopyExpr())
          Visit(CopyExpr);
      }
      if (BD->capturesCXXThis() && ParentThis)
        Captures.insert(ParentThis);
      return;
    }
    if (const auto *CS = dyn_cast<CapturedStmt>(S)) {
      for (const CapturedStmt::Capture &C : CS->captures()) {
        if (C.capturesVariable() || C.capturesVariableByCopy())
          recordDeclCapture(C.getCapturedVar(), /*RefersToEnclosing=*/false);
        else if (C.capturesThis() && ParentThis)
          Captures.insert(ParentThis);
      }
      for (const Expr *Init : CS->capture_inits())
        if (Init)
          Visit(Init);
      return;
    }
    if (const auto *E = dyn_cast<Expr>(S))
      visitType(E->getType());

    ConstStmtVisitor<SEHCaptureCollector>::Visit(S);
    if (const auto *ES = dyn_cast<SEHExceptStmt>(S)) {
      ++NestedExceptDepth;
      ++NestedFilterDepth;
      if (const Expr *FE = ES->getFilterExpr())
        Visit(FE);
      --NestedFilterDepth;
      if (const Stmt *B = ES->getBlock())
        Visit(B);
      --NestedExceptDepth;
      return;
    }
    if (isa<SEHFinallyStmt>(S))
      ++NestedFinallyDepth;
    for (const Stmt *Child : S->children())
      if (Child)
        Visit(Child);
    if (isa<SEHFinallyStmt>(S))
      --NestedFinallyDepth;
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
    recordDeclCapture(E->getDecl(), E->refersToEnclosingVariableOrCapture());
  }

  void VisitCXXThisExpr(const CXXThisExpr *E) {
    if (ParentThis)
      Captures.insert(ParentThis);
  }

  void VisitCallExpr(const CallExpr *E) {
    switch (E->getBuiltinCallee()) {
    case Builtin::BI__exception_code:
    case Builtin::BI_exception_code:
      if (!IsFilter && NestedExceptDepth == 0 && !SEHCodeSlot.first)
        SEHCodeSlot = findOwningSEHCodeSlot(ParentCGF);
      break;
    case Builtin::BI__exception_info:
    case Builtin::BI_exception_info:
      if (!IsFilter && NestedFilterDepth == 0 && !SEHInfoOwner)
        SEHInfoOwner = findOwningSEHInfoCGF(ParentCGF);
      break;
    case Builtin::BI__abnormal_termination:
    case Builtin::BI_abnormal_termination:
      if (IsFilter && NestedFinallyDepth == 0 &&
          findOwningSEHAbnTermSlot(ParentCGF).first)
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

/// Spill a non-alloca value owned by \p OwnerCGF into a memoized static
/// entry-block alloca in \p OwnerCGF (Zone 1) and store it at its dominating
/// post-alloca point (Zone 2 or immediately after its defining instruction).
static llvm::AllocaInst *spillValueToSEHEntrySlot(CodeGenFunction &OwnerCGF,
                                                  llvm::Value *Val,
                                                  const Twine &Name) {
  auto &Host = OwnerCGF.getOrCreateSEHHostState();
  llvm::AllocaInst *&SpillSlot = Host.SpilledValues[Val];
  if (SpillSlot)
    return SpillSlot;

  // Reuse an existing static ReturnValuePointer alloca when spilling an
  // indirect ReturnValue pointer (sret / inalloca) on the root host.
  if (OwnerCGF.ReturnValue.isValid() && OwnerCGF.ReturnValuePointer.isValid() &&
      Val == OwnerCGF.ReturnValue.getBasePointer()->stripPointerCasts()) {
    if (auto *RetPtrAlloca = dyn_cast<llvm::AllocaInst>(
            OwnerCGF.ReturnValuePointer.getBasePointer());
        RetPtrAlloca && RetPtrAlloca->isStaticAlloca()) {
      SpillSlot = RetPtrAlloca;
      return SpillSlot;
    }
  }

  llvm::IRBuilder<> AllocaBuilder(OwnerCGF.AllocaInsertPt);
  SpillSlot = AllocaBuilder.CreateAlloca(Val->getType(), nullptr, Name);
  if (auto *II = dyn_cast<llvm::InvokeInst>(Val)) {
    llvm::IRBuilder<> StoreBuilder(II->getNormalDest()->getFirstInsertionPt());
    StoreBuilder.CreateStore(Val, SpillSlot);
  } else if (auto *Inst = dyn_cast<llvm::Instruction>(Val)) {
    assert(!Inst->isTerminator() && "unexpected terminator in SEH spill");
    llvm::BasicBlock::iterator StoreIP;
    if (Inst->getParent() == OwnerCGF.AllocaInsertPt->getParent() &&
        Inst->comesBefore(OwnerCGF.AllocaInsertPt)) {
      StoreIP = OwnerCGF.getPostAllocaInsertPoint()->getIterator();
    } else if (isa<llvm::PHINode>(Inst)) {
      StoreIP = Inst->getParent()->getFirstInsertionPt();
    } else {
      StoreIP = std::next(Inst->getIterator());
    }
    llvm::IRBuilder<> StoreBuilder(StoreIP);
    StoreBuilder.CreateStore(Val, SpillSlot);
  } else {
    llvm::IRBuilder<> StoreBuilder(OwnerCGF.getPostAllocaInsertPoint());
    StoreBuilder.CreateStore(Val, SpillSlot);
  }
  return SpillSlot;
}

/// Direct lexical-chain frame pointer & local recovery for outlined SEH
/// helpers. Emits all recovery instructions strictly at PostAllocaInsertPt
/// (Zone 2), preserving contiguous static allocas before AllocaInsertPt.
struct SEHFrameChain {
  CodeGenFunction &ChildCGF;
  CodeGenFunction &ImmediateParent;
  CGBuilderTy &PostBuilder;
  llvm::DenseMap<CodeGenFunction *, llvm::Value *> AncestorFPs;

  SEHFrameChain(CodeGenFunction &Child, CodeGenFunction &Parent,
                llvm::Value *ImmediateParentFP, CGBuilderTy &PostBuilder)
      : ChildCGF(Child), ImmediateParent(Parent), PostBuilder(PostBuilder) {
    AncestorFPs[&Parent] = ImmediateParentFP;
  }

  llvm::Value *emitLocalRecover(CodeGenFunction &OwnerCGF,
                                llvm::AllocaInst *Alloca,
                                llvm::Value *OwnerFP) {
    int FrameEscapeIdx = OwnerCGF.getOrCreateEscapedLocalIndex(Alloca);
    llvm::Function *RecoverFn = llvm::Intrinsic::getOrInsertDeclaration(
        &ChildCGF.CGM.getModule(), llvm::Intrinsic::localrecover);
    return PostBuilder.CreateCall(
        RecoverFn,
        {OwnerCGF.CurFn, OwnerFP,
         llvm::ConstantInt::get(ChildCGF.Int32Ty, FrameEscapeIdx)});
  }

  llvm::Value *getFP(CodeGenFunction &TargetCGF) {
    if (llvm::Value *Cached = AncestorFPs.lookup(&TargetCGF))
      return Cached;
    CodeGenFunction *Cur = &ImmediateParent;
    while (Cur != &TargetCGF) {
      assert(Cur->ParentCGF && "TargetCGF is not an ancestor of ParentCGF");
      CodeGenFunction *Next = Cur->ParentCGF;
      if (!AncestorFPs.contains(Next)) {
        llvm::AllocaInst *FPSlot = Cur->getOrCreateSEHParentFPSlot();
        llvm::Value *RecoveredSlot =
            emitLocalRecover(*Cur, FPSlot, AncestorFPs[Cur]);
        AncestorFPs[Next] = PostBuilder.CreateLoad(
            Address(RecoveredSlot, ChildCGF.CGM.VoidPtrTy,
                    ChildCGF.getPointerAlign()));
      }
      Cur = Next;
    }
    return AncestorFPs[&TargetCGF];
  }

  Address recoverAddress(CodeGenFunction &OwnerCGF, Address OwnerAddr,
                         const Twine &NameOverride = Twine()) {
    llvm::Value *BasePtr = OwnerAddr.getBasePointer();
    if (!BasePtr)
      BasePtr = OwnerAddr.emitRawPointer(OwnerCGF);
    BasePtr = BasePtr->stripPointerCasts();

    auto *StaticAlloca = dyn_cast<llvm::AllocaInst>(BasePtr);
    if (StaticAlloca && !StaticAlloca->isStaticAlloca())
      StaticAlloca = nullptr;

    llvm::AllocaInst *EscapedSlot = StaticAlloca;
    bool NeedsReload = false;
    if (!EscapedSlot) {
      NeedsReload = true;
      EscapedSlot = spillValueToSEHEntrySlot(OwnerCGF, BasePtr,
                                             BasePtr->getName() + ".spill");
    }

    llvm::Value *Val =
        emitLocalRecover(OwnerCGF, EscapedSlot, getFP(OwnerCGF));
    if (NeedsReload)
      Val = PostBuilder.CreateLoad(
          Address(Val, BasePtr->getType(), ChildCGF.getPointerAlign()));
    Val = PostBuilder.CreateBitCast(Val, OwnerAddr.getType());
    if (!NameOverride.isTriviallyEmpty())
      Val->setName(NameOverride);
    else if (OwnerAddr.getBasePointer() &&
             OwnerAddr.getBasePointer()->hasName())
      Val->setName(OwnerAddr.getName());
    return OwnerAddr.withPointer(Val, KnownNonNull);
  }
};

static void emitSEHExceptionCodeSave(CodeGenFunction &CGF,
                                     CodeGenFunction &ParentCGF,
                                     SEHFrameChain *Chain,
                                     llvm::Value *EntryFP) {
  const llvm::Triple &Triple = CGF.CGM.getTarget().getTriple();
  if (Triple.isOSWindows() && Triple.isIA64()) {
    // Windows IA-64 __C_specific_handler passes ExceptionCode directly in arg 2
    // (r34) and ExceptionPointers in arg 3 (r35).
    CGF.SEHInfo = CGF.CurFn->getArg(3);
    CGF.SEHCodeSlotStack.push_back(
        CGF.CreateMemTempWithoutCast(CGF.getContext().IntTy, "__exception_code"));
    llvm::Value *Code = CGF.CurFn->getArg(2);
    if (Code->getType() != CGF.Int32Ty)
      Code = CGF.Builder.CreateIntCast(Code, CGF.Int32Ty, /*isSigned=*/false);
    CGF.Builder.CreateStore(Code, CGF.SEHCodeSlotStack.back());
    return;
  }
  if (Triple.getArch() != llvm::Triple::x86) {
    // On Win64, the info is passed as the first parameter to the filter.
    CGF.SEHInfo = &*CGF.CurFn->arg_begin();
    CGF.SEHCodeSlotStack.push_back(
        CGF.CreateMemTempWithoutCast(CGF.getContext().IntTy, "__exception_code"));
  } else {
    // On Win32, the EBP on entry to the filter points to the end of an
    // exception registration object. It contains 6 32-bit fields, and the info
    // pointer is stored in the second field. So, GEP 20 bytes backwards and
    // load the pointer.
    assert(Chain && CGF.SEHHelper &&
           CGF.SEHHelper->FilterCodeSlotParent.isValid() &&
           "missing parent exception code slot for x86 SEH filter");
    CGF.SEHInfo = CGF.Builder.CreateConstInBoundsGEP1_32(CGF.Int8Ty, EntryFP,
                                                         -20);
    CGF.SEHInfo = CGF.Builder.CreateAlignedLoad(CGF.Int8PtrTy, CGF.SEHInfo,
                                                CGF.getPointerAlign());
    CGF.SEHCodeSlotStack.push_back(
        Chain->recoverAddress(ParentCGF, CGF.SEHHelper->FilterCodeSlotParent));
  }

  // struct EXCEPTION_POINTERS {
  //   EXCEPTION_RECORD *ExceptionRecord;
  //   CONTEXT *ContextRecord;
  // };
  // int exceptioncode = exception_pointers->ExceptionRecord->ExceptionCode;
  llvm::Type *RecordTy = llvm::PointerType::getUnqual(CGF.getLLVMContext());
  llvm::Type *PtrsTy = llvm::StructType::get(RecordTy, CGF.CGM.VoidPtrTy);
  llvm::Value *Rec = CGF.Builder.CreateStructGEP(PtrsTy, CGF.SEHInfo, 0);
  Rec = CGF.Builder.CreateAlignedLoad(RecordTy, Rec, CGF.getPointerAlign());
  llvm::Value *Code =
      CGF.Builder.CreateAlignedLoad(CGF.Int32Ty, Rec, CGF.getIntAlign());
  assert(!CGF.SEHCodeSlotStack.empty() && "emitting EH code outside of __except");
  CGF.Builder.CreateStore(Code, CGF.SEHCodeSlotStack.back());
}
} // end anonymous namespace

Address CodeGenFunction::getOrCreateSEHReturnValueActiveSlot() {
  assert(!IsOutlinedSEHHelper &&
         "SEH return value active flag must be created on root host");
  auto &Host = getOrCreateSEHHostState();
  if (Host.ReturnValueActiveSlot.isValid())
    return Host.ReturnValueActiveSlot;
  Address Slot = CreateTempAlloca(Builder.getInt1Ty(), CharUnits::One(),
                                  "seh.finally.retval.active");
  llvm::IRBuilder<> PostBuilder(getPostAllocaInsertPoint());
  PostBuilder.CreateStore(PostBuilder.getFalse(), Slot.getBasePointer());
  Host.ReturnValueActiveSlot = Slot;
  return Slot;
}

Address CodeGenFunction::getOrCreateSEHVAListSlot() {
  assert(!IsOutlinedSEHHelper &&
         "SEH va_list slot must be created on root host");
  assert(CurFn->isVarArg() && "SEH va_list capture requires variadic host");
  auto &Host = getOrCreateSEHHostState();
  if (Host.RootVAListSlot.isValid())
    return Host.RootVAListSlot;
  QualType VAListTy = getContext().getBuiltinVaListType();
  Address Slot = CreateMemTemp(VAListTy, "seh.valist");
  llvm::IRBuilder<> PostBuilder(getPostAllocaInsertPoint());
  llvm::Value *SlotPtr = Slot.getBasePointer();
  PostBuilder.CreateCall(
      CGM.getIntrinsic(llvm::Intrinsic::vastart, {SlotPtr->getType()}),
      SlotPtr);
  Host.RootVAListSlot = Slot;
  return Slot;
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
    // 32-bit SEH filters receive the end of the EH registration in EBP.
    return EntryBuilder.CreateCall(
        CGM.getIntrinsic(llvm::Intrinsic::frameaddress, AllocaInt8PtrTy),
        {EntryBuilder.getInt32(1)});
  }
  if (Triple.isOSWindows() && Triple.isIA64())
    return CurFn->getArg(0);
  if (Triple.isOSWindows() && Triple.isPPC32()) {
    assert(SEHHelper && SEHHelper->PPCFilterEntryFP &&
           "expected saved r2 entry FP in PPC32 SEH filter");
    return SEHHelper->PPCFilterEntryFP;
  }
  if (sehFilterFrameIsThirdArg(Triple))
    return CurFn->getArg(2);
  auto AI = CurFn->arg_begin();
  ++AI;
  return &*AI;
}

llvm::AllocaInst *CodeGenFunction::getOrCreateSEHParentFPSlot() {
  assert(SEHHelper && "not an outlined SEH helper");
  if (SEHHelper->ParentFPSlot)
    return SEHHelper->ParentFPSlot;

  if (SEHHelper->isFinally()) {
    assert(SEHHelper->FramePtrParamAlloca &&
           "expected frame_pointer param alloca in SEH finally");
    SEHHelper->ParentFPSlot = SEHHelper->FramePtrParamAlloca;
    return SEHHelper->ParentFPSlot;
  }

  // For an __except filter, allocate the static spill slot at AllocaInsertPt
  // (Zone 1) and emit eh.recoverfp + store at PostAllocaInsertPt (Zone 2).
  RawAddress Spill =
      CreateTempAlloca(CGM.VoidPtrTy, getPointerAlign(), "seh.parent.fp");
  CGBuilderTy PostBuilder(CGM, getPostAllocaInsertPoint());
  llvm::Value *ParentFP = SEHHelper->ParentFP;
  if (!ParentFP) {
    assert(ParentCGF && "expected parent CGF for outlined SEH filter");
    llvm::Value *EntryFP = emitSEHFilterEntryFP(PostBuilder);
    llvm::Function *RecoverFPIntrin =
        CGM.getIntrinsic(llvm::Intrinsic::eh_recoverfp);
    ParentFP = PostBuilder.CreateCall(RecoverFPIntrin,
                                      {ParentCGF->CurFn, EntryFP});
    SEHHelper->ParentFP = ParentFP;
  }
  PostBuilder.CreateStore(ParentFP, Spill);
  SEHHelper->ParentFPSlot = cast<llvm::AllocaInst>(Spill.getPointer());
  return SEHHelper->ParentFPSlot;
}

void CodeGenFunction::EmitCapturedLocals(CodeGenFunction &ParentCGF,
                                         const Stmt *OutlinedStmt,
                                         bool IsFilter) {
  // Find the nearest ancestor owning CXXABIThisDecl (may be beyond ParentCGF).
  ImplicitParamDecl *ParentThis = nullptr;
  for (const CodeGenFunction *Cur = &ParentCGF; Cur; Cur = Cur->ParentCGF) {
    if (Cur->CXXABIThisDecl) {
      ParentThis = Cur->CXXABIThisDecl;
      break;
    }
  }
  SEHCaptureCollector Collector(ParentCGF, ParentThis, IsFilter);
  Collector.Visit(OutlinedStmt);

  CodeGenFunction &RootCGF = getSEHRootCGF();
  auto *FinallyExit = isOutlinedSEHFinally() ? &*SEHHelper->FinallyExit : nullptr;
  bool HasBailoutSlot = FinallyExit && FinallyExit->BailoutParentAlloca.isValid();
  bool NeedsActiveFlag = FinallyExit && FinallyExit->ParentFnInfo &&
                         FinallyExit->ReturnValueActiveParentAddr.isValid();
  bool HasReturnRecovery =
      FinallyExit && (FinallyExit->ReturnValueParentAddr.isValid() ||
                      NeedsActiveFlag || !FinallyExit->NRVOCandidates.empty());

  CGBuilderTy PostBuilder(CGM, getPostAllocaInsertPoint());
  llvm::Value *PPCEntryFP = nullptr;
  const llvm::Triple &Triple = CGM.getTarget().getTriple();
  if (IsFilter && Triple.isOSWindows() && Triple.isPPC32()) {
    llvm::Metadata *RegName = llvm::MDNode::get(
        getLLVMContext(), llvm::MDString::get(getLLVMContext(), "r2"));
    llvm::Value *RegNameValue =
        llvm::MetadataAsValue::get(getLLVMContext(), RegName);
    llvm::Function *ReadRegister =
        CGM.getIntrinsic(llvm::Intrinsic::read_register, Int32Ty);
    llvm::Value *EntryFPInt =
        PostBuilder.CreateCall(ReadRegister, {RegNameValue}, "seh.entryfp");
    PPCEntryFP = PostBuilder.CreateIntToPtr(EntryFPInt, Int8PtrTy);
    if (SEHHelper)
      SEHHelper->PPCFilterEntryFP = PPCEntryFP;

    llvm::Value *TOC = PostBuilder.CreatePtrToInt(
        CGM.CreateRuntimeVariable(Int8Ty, ".toc"), Int32Ty);
    llvm::Function *WriteRegister =
        CGM.getIntrinsic(llvm::Intrinsic::write_register, Int32Ty);
    PostBuilder.CreateCall(WriteRegister, {RegNameValue, TOC});
  }

  // We can exit early off x86-32 when there are no captures or bailout slots.
  if (!Collector.foundCaptures() && !HasBailoutSlot && !HasReturnRecovery &&
      Triple.getArch() != llvm::Triple::x86) {
    if (IsFilter)
      emitSEHExceptionCodeSave(*this, ParentCGF, nullptr, nullptr);
    return;
  }

  llvm::Value *EntryFP = nullptr;
  if (PPCEntryFP) {
    EntryFP = PPCEntryFP;
  } else if (IsFilter) {
    EntryFP = emitSEHFilterEntryFP(PostBuilder);
  } else {
    auto AI = CurFn->arg_begin();
    ++AI;
    EntryFP = &*AI;
  }

  llvm::Value *ImmediateParentFP = EntryFP;
  if (IsFilter) {
    llvm::Function *RecoverFPIntrin =
        CGM.getIntrinsic(llvm::Intrinsic::eh_recoverfp);
    ImmediateParentFP =
        PostBuilder.CreateCall(RecoverFPIntrin, {ParentCGF.CurFn, EntryFP});
  }
  SEHHelper->ParentFP = ImmediateParentFP;

  SEHFrameChain Chain(*this, ParentCGF, ImmediateParentFP, PostBuilder);

  for (const ValueDecl *D : Collector.LambdaCaptureDecls) {
    if (FieldDecl *FD = findEnclosingLambdaCaptureField(ParentCGF, D))
      LambdaCaptureFields[D] = FD;
  }

  // Recover captured locals directly from their owning ancestor CGF.
  for (const VarDecl *VD : Collector.Captures) {
    assert((isa<ImplicitParamDecl>(VD) || VD->isLocalVarDeclOrParm()) &&
           "captured non-local variable");
    auto [OwnerCGF, OwnerAddr] = findOwningSEHLocal(ParentCGF, VD);
    if (!OwnerCGF)
      continue;

    Address Recovered = Chain.recoverAddress(*OwnerCGF, OwnerAddr);
    setAddrOfLocalVar(VD, Recovered);

    if (VD == ParentThis) {
      CXXABIThisDecl = ParentThis;
      CXXABIThisAlignment = OwnerCGF->CXXABIThisAlignment;
      CXXThisAlignment = OwnerCGF->CXXThisAlignment;
      CXXABIThisValue = PostBuilder.CreateLoad(Recovered, "this");
      if (const auto *RootMD =
              dyn_cast_or_null<CXXMethodDecl>(RootCGF.CurGD.getDecl());
          RootCGF.CXXABIThisDecl == VD && RootMD && !RootCGF.CurFuncIsThunk &&
          RootMD->isVirtual()) {
        CharUnits Adjustment =
            CGM.getCXXABI().getVirtualFunctionPrologueThisAdjustment(
                RootCGF.CurGD);
        if (!Adjustment.isZero()) {
          assert(Adjustment.isPositive());
          CXXABIThisValue = PostBuilder.CreateConstInBoundsGEP1_32(
              Int8Ty, CXXABIThisValue, -Adjustment.getQuantity(),
              "this.adjusted");
        }
      }
      if (OwnerCGF->LambdaThisCaptureField) {
        LambdaThisCaptureField = OwnerCGF->LambdaThisCaptureField;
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
      if (CGDebugInfo *DI = getDebugInfo();
          DI && CGM.getCodeGenOpts().hasReducedDebugInfo()) {
        // Spill the recovered (and possibly virtual/MI-adjusted) 'this' pointer
        // to a helper-local static alloca so #dbg_declare is anchored to a
        // frame slot across calls at -O0 and promoted cleanly by SROA at -O2.
        Address ThisSlot = CreateTempAlloca(
            CXXABIThisValue->getType(), CXXABIThisAlignment, "seh.this.addr");
        PostBuilder.CreateStore(CXXABIThisValue, ThisSlot);
        DI->EmitDeclareOfAutoVariable(VD, ThisSlot.emitRawPointer(*this),
                                      PostBuilder);
      }
    } else if (CGDebugInfo *DI = getDebugInfo();
               DI && CGM.getCodeGenOpts().hasReducedDebugInfo() &&
               !VD->getType()->isVariablyModifiedType()) {
      DI->EmitDeclareOfAutoVariable(VD, Recovered.emitRawPointer(*this),
                                    PostBuilder);
    }
  }

  // Recover VLA size expressions evaluated in enclosing scopes.
  for (const Expr *SizeExpr : Collector.CapturedVLASizeExprs) {
    CodeGenFunction *OwnerCGF = findOwningVLASizeCGF(ParentCGF, SizeExpr);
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
    llvm::Value *RecoveredSlot =
        Chain.emitLocalRecover(*OwnerCGF, SpillSlot, Chain.getFP(*OwnerCGF));
    VLASizeMap[SizeExpr] = PostBuilder.CreateLoad(
        Address(RecoveredSlot, SizeVal->getType(), getSizeAlign()), "vla.size");
  }

  if (Collector.NeedsVAList && RootCGF.CurFn->isVarArg()) {
    Address RootVAList = RootCGF.getOrCreateSEHVAListSlot();
    SEHHelper->RootVAListSlot = Chain.recoverAddress(RootCGF, RootVAList);
  }

  if (Collector.SEHCodeSlot.first) {
    SEHHelper->InheritedCodeSlot = Collector.SEHCodeSlot;
    SEHCodeSlotStack.push_back(Chain.recoverAddress(
        *Collector.SEHCodeSlot.first, Collector.SEHCodeSlot.second));
  }

  if (Collector.SEHInfoOwner) {
    llvm::AllocaInst *SpillSlot = spillValueToSEHEntrySlot(
        *Collector.SEHInfoOwner, Collector.SEHInfoOwner->SEHInfo,
        "seh.excinfo");
    llvm::Value *RecoveredSlot = Chain.emitLocalRecover(
        *Collector.SEHInfoOwner, SpillSlot,
        Chain.getFP(*Collector.SEHInfoOwner));
    SEHInfo = PostBuilder.CreateLoad(
        Address(RecoveredSlot, Int8PtrTy, getPointerAlign()), "seh.excinfo");
  }

  if (Collector.NeedsAbnormalTermination) {
    auto [OwnerCGF, OwnerSlot] = findOwningSEHAbnTermSlot(ParentCGF);
    assert(OwnerCGF && OwnerSlot.isValid() &&
           "expected abnormal_termination slot in enclosing __finally");
    SEHHelper->InheritedAbnTermSlot = {OwnerCGF, OwnerSlot};
    SEHHelper->AbnormalTerminationSlot =
        Chain.recoverAddress(*OwnerCGF, OwnerSlot);
  }

  if (IsFilter)
    emitSEHExceptionCodeSave(*this, ParentCGF, &Chain, EntryFP);

  if (HasBailoutSlot)
    FinallyExit->BailoutSlot =
        Chain.recoverAddress(ParentCGF, FinallyExit->BailoutParentAlloca);

  if (FinallyExit && FinallyExit->ReturnValueParentAddr.isValid()) {
    CodeGenFunction &OwnerCGF = FinallyExit->ReturnValueOwner
                                    ? *FinallyExit->ReturnValueOwner
                                    : RootCGF;
    bool IsIndirect = !isa<llvm::AllocaInst>(
        FinallyExit->ReturnValueParentAddr.getBasePointer());
    FinallyExit->ReturnValueSlot = Chain.recoverAddress(
        OwnerCGF, FinallyExit->ReturnValueParentAddr,
        IsIndirect ? Twine("agg.result") : Twine());
  }

  if (NeedsActiveFlag) {
    CodeGenFunction &ActiveOwner = FinallyExit->ReturnValueActiveOwner
                                       ? *FinallyExit->ReturnValueActiveOwner
                                       : RootCGF;
    FinallyExit->ReturnValueActiveSlot = Chain.recoverAddress(
        ActiveOwner, FinallyExit->ReturnValueActiveParentAddr);
  }

  if (FinallyExit) {
    for (const VarDecl *NRVOCand : FinallyExit->NRVOCandidates) {
      if (llvm::Value *ParentFlag = RootCGF.NRVOFlags.lookup(NRVOCand)) {
        Address FlagAddr(ParentFlag,
                         cast<llvm::AllocaInst>(ParentFlag)->getAllocatedType(),
                         CharUnits::One());
        Address RecoveredFlag = Chain.recoverAddress(RootCGF, FlagAddr);
        NRVOFlags[NRVOCand] = RecoveredFlag.emitRawPointer(*this);
      }
    }
  }
}

bool CodeGenFunction::hasActiveSEHInterceptingCleanup() const {
  for (auto I = EHStack.begin(), E = EHStack.end(); I != E; ++I) {
    if (I->getKind() == EHScope::Catch)
      return true;
    if (const auto *CS = dyn_cast<EHCleanupScope>(&*I))
      if (CS->isSEHFinallyCleanup())
        return true;
  }
  return false;
}

Address CodeGenFunction::getOrCreateSEHFinallyReturnValueStaging() {
  if (!isOutlinedSEHFinally())
    return Address::invalid();
  auto &Exit = *SEHHelper->FinallyExit;
  if (Exit.ReturnValueStaging.isValid())
    return Exit.ReturnValueStaging;
  if (!Exit.ReturnValueSlot.isValid() ||
      !canStageSEHFinallyReturnValue(getContext(), Exit.ParentReturnType))
    return Address::invalid();
  Exit.ReturnValueStaging = CreateTempAlloca(
      Exit.ReturnValueSlot.getElementType(),
      Exit.ReturnValueSlot.getAlignment(), "seh.finally.retval.tmp");
  return Exit.ReturnValueStaging;
}

Address CodeGenFunction::getOrCreateSEHFinallyReturnValueStagingActiveSlot() {
  if (!isOutlinedSEHFinally())
    return Address::invalid();
  auto &Exit = *SEHHelper->FinallyExit;
  if (Exit.ReturnValueStagingActiveSlot.isValid())
    return Exit.ReturnValueStagingActiveSlot;
  if (!Exit.ReturnValueStaging.isValid() || Exit.ParentReturnType.isNull() ||
      Exit.ParentReturnType.isDestructedType() == QualType::DK_none)
    return Address::invalid();
  Address Slot = CreateTempAlloca(Builder.getInt1Ty(), CharUnits::One(),
                                  "seh.finally.retval.tmp.active");
  llvm::IRBuilder<> PostBuilder(getPostAllocaInsertPoint());
  PostBuilder.CreateStore(PostBuilder.getFalse(), Slot.getBasePointer());
  Exit.ReturnValueStagingActiveSlot = Slot;
  return Slot;
}

CodeGenFunction::JumpDest
CodeGenFunction::getSEHFinallyBailoutDest(unsigned Code,
                                          bool CopiesReturnValue) {
  assert(isOutlinedSEHFinally() && Code > 0 &&
         "SEH finally bailout code must be non-zero");
  auto &Exit = *SEHHelper->FinallyExit;
  if (Exit.ExitDests.size() < Code) {
    Exit.ExitDests.resize(Code);
    Exit.ExitCopiesReturnValue.resize(Code, false);
  }
  if (!Exit.ExitDests[Code - 1].isValid())
    Exit.ExitDests[Code - 1] =
        JumpDest(createBasicBlock("seh.finally.bailout.exit"),
                 EHStack.stable_end(), NextCleanupDestIndex++);
  if (CopiesReturnValue)
    Exit.ExitCopiesReturnValue[Code - 1] = true;
  return Exit.ExitDests[Code - 1];
}

bool CodeGenFunction::EmitSEHFinallyBailout(const Stmt &S,
                                            bool CopiesReturnValue) {
  if (!isOutlinedSEHFinally())
    return false;
  auto &Exit = *SEHHelper->FinallyExit;
  auto It = Exit.StmtToCode.find(&S);
  if (It == Exit.StmtToCode.end())
    return false;
  if (It->second == 0) {
    Builder.CreateUnreachable();
    Builder.ClearInsertionPoint();
    return true;
  }
  assert(Exit.BailoutSlot.isValid() && "missing bailout slot for dispatchable jump");

  if (!hasActiveSEHInterceptingCleanup() && !CopiesReturnValue) {
    Builder.CreateStore(Builder.getInt32(It->second), Exit.BailoutSlot);
    EmitBranchThroughCleanup(ReturnBlock);
    return true;
  }

  EmitBranchThroughCleanup(
      getSEHFinallyBailoutDest(It->second, CopiesReturnValue));
  return true;
}

CodeGenFunction::SEHHelperState::SEHHelperState(Kind K) : HelperKind(K) {
  if (K == Kind::Finally)
    FinallyExit.emplace();
}

CodeGenFunction::SEHFinallyReturnScope::SEHFinallyReturnScope(
    CodeGenFunction &CGF, const ReturnStmt &S)
    : CGF(CGF), S(S) {
  const Expr *RV = S.getRetValue();
  bool IsNRVORet =
      CGF.getLangOpts().ElideConstructors && S.getNRVOCandidate() &&
      S.getNRVOCandidate()->isNRVOVariable() &&
      !CGF.isSEHFinallyNonNRVOLocal(S.getNRVOCandidate()) &&
      (!CGF.getLangOpts().OpenMP ||
       !CGF.CGM.getOpenMPRuntime()
            .getAddressOfLocalVariable(CGF, S.getNRVOCandidate())
            .isValid());

  if (CGF.isOutlinedSEHFinally() && CGF.SEHHelper->FinallyExit->ParentFnInfo) {
    auto &Exit = *CGF.SEHHelper->FinallyExit;
    auto It = Exit.StmtToCode.find(&S);
    if (It != Exit.StmtToCode.end() && It->second != 0) {
      BailoutCode = It->second;
      bool HasValue = !IsNRVORet && RV && !RV->getType()->isVoidType();
      Address Staging =
          (CGF.hasActiveSEHInterceptingCleanup() && HasValue)
              ? CGF.getOrCreateSEHFinallyReturnValueStaging()
              : Address::invalid();
      UseStaging = Staging.isValid();
      SavedReturnValue = CGF.ReturnValue;
      SavedReturnType = CGF.FnRetTy;
      SavedFnInfo = CGF.CurFnInfo;
      CGF.ReturnValue = UseStaging ? Staging : Exit.ReturnValueSlot;
      CGF.FnRetTy = Exit.ParentReturnType;
      CGF.CurFnInfo = Exit.ParentFnInfo;
      if (UseStaging) {
        if (Exit.ParentReturnType.isDestructedType() != QualType::DK_none) {
          CGF.getOrCreateSEHFinallyReturnValueStagingActiveSlot();
          TrackStagingActive = true;
        }
      } else if (Exit.ReturnValueActiveSlot.isValid()) {
        // Destroy any previously constructed but aborted return object before
        // constructing a new non-NRVO return object into the parent's return
        // slot. For NRVO returns, the object is already in ReturnValue; still
        // mark it active so a subsequent aborting bailout or unwind destroys it.
        if (HasValue && CGF.HaveInsertPoint())
          emitDestroyIfActiveSEHFinallyReturnValue(CGF);
        if (HasValue || IsNRVORet)
          TrackNonTrivialActive = true;
      }
      return;
    }
  }

  // Root host returning a non-trivially destructible object (including NRVO
  // returns) when an SEH __finally in this function may intercept control flow
  // or throw after return value construction.
  if (!CGF.IsOutlinedSEHHelper && RV && !RV->getType()->isVoidType() &&
      CGF.SEHHost && CGF.SEHHost->ReturnValueActiveSlot.isValid() &&
      hasNonTrivialReturnDestructor(CGF)) {
    if (!IsNRVORet && CGF.HaveInsertPoint())
      emitDestroyIfActiveSEHFinallyReturnValue(CGF);
    if (CGF.hasActiveSEHInterceptingCleanup())
      TrackNonTrivialActive = true;
  }
}

CodeGenFunction::SEHFinallyReturnScope::~SEHFinallyReturnScope() {
  if (isBailout()) {
    CGF.ReturnValue = SavedReturnValue;
    CGF.FnRetTy = SavedReturnType;
    CGF.CurFnInfo = SavedFnInfo;
  }
}

bool CodeGenFunction::SEHFinallyReturnScope::finish() {
  if (TrackStagingActive && CGF.HaveInsertPoint()) {
    Address StagingActive =
        CGF.SEHHelper->FinallyExit->ReturnValueStagingActiveSlot;
    if (StagingActive.isValid())
      CGF.Builder.CreateStore(CGF.Builder.getTrue(), StagingActive);
  } else if (TrackNonTrivialActive && CGF.HaveInsertPoint()) {
    Address ActiveSlot = getActiveSEHReturnValueFlag(CGF);
    if (ActiveSlot.isValid())
      CGF.Builder.CreateStore(CGF.Builder.getTrue(), ActiveSlot);
  }
  if (!isBailout())
    return false;
  if (!CGF.HaveInsertPoint())
    return true;
  auto &Exit = *CGF.SEHHelper->FinallyExit;
  if (!CGF.hasActiveSEHInterceptingCleanup()) {
    CGF.Builder.CreateStore(CGF.Builder.getInt32(BailoutCode), Exit.BailoutSlot);
    CGF.EmitBranchThroughCleanup(CGF.ReturnBlock);
  } else {
    CGF.EmitBranchThroughCleanup(
        CGF.getSEHFinallyBailoutDest(BailoutCode, UseStaging));
  }
  return true;
}

/// Arrange a function prototype that can be called by Windows exception
/// handling personalities. On Win64, the prototype looks like:
/// RetTy func(void *EHPtrs, void *ParentFP);
void CodeGenFunction::startOutlinedSEHHelper(CodeGenFunction &ParentCGF,
                                             bool IsFilter,
                                             const Stmt *OutlinedStmt) {
  SourceLocation StartLoc = OutlinedStmt->getBeginLoc();
  if (!SEHHelper)
    SEHHelper = std::make_unique<SEHHelperState>(
        IsFilter ? SEHHelperState::Kind::Filter
                 : SEHHelperState::Kind::Finally);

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
  const ImplicitParamDecl *AbnTermDecl = nullptr;
  const ImplicitParamDecl *FramePtrDecl = nullptr;
  const llvm::Triple &Triple = CGM.getTarget().getTriple();
  if (IsFilter && Triple.isOSWindows() && Triple.isIA64()) {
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
      auto *AT = ImplicitParamDecl::Create(
          getContext(), /*DC=*/nullptr, StartLoc,
          &getContext().Idents.get("abnormal_termination"),
          getContext().UnsignedCharTy, ImplicitParamKind::Other);
      AbnTermDecl = AT;
      Args.push_back(AT);
    }
    auto *FP = ImplicitParamDecl::Create(
        getContext(), /*DC=*/nullptr, StartLoc,
        &getContext().Idents.get("frame_pointer"), getContext().VoidPtrTy,
        ImplicitParamKind::Other);
    FramePtrDecl = FP;
    Args.push_back(FP);
  }

  QualType RetTy = IsFilter ? getContext().LongTy : getContext().VoidTy;
  const CGFunctionInfo &FnInfo =
      CGM.getTypes().arrangeBuiltinFunctionDeclaration(RetTy, Args);
  llvm::FunctionType *FnTy = CGM.getTypes().GetFunctionType(FnInfo);
  llvm::Function *Fn = llvm::Function::Create(
      FnTy, llvm::GlobalValue::InternalLinkage, Name.str(), &CGM.getModule());

  // Compute a human-readable display name for CodeView debug info matching
  // MSVC's convention ("<parent>$filt$<N>" for unmangled C/extern "C"/main
  // functions, "`<parent>'::`1'::filt$<N>" for mangled C++ functions) so
  // CodeView/PDB consumers like dbghelp.dll can enumerate and resolve SEH
  // funclets without leaking MSVC syntax into DWARF.
  if (CGM.getTarget().getCXXABI().isMicrosoft() &&
      CGM.getCodeGenOpts().EmitCodeView && getDebugInfo()) {
    StringRef RawSuffix = Name.str();
    StringRef KindAndNum;
    if (RawSuffix.consume_front("?"))
      KindAndNum = RawSuffix.split('@').first;
    if (KindAndNum.starts_with("filt$") || KindAndNum.starts_with("fin$")) {
      const CodeGenFunction *Root = &ParentCGF;
      while (Root->ParentCGF)
        Root = Root->ParentCGF;
      const auto *ParentND =
          dyn_cast_or_null<NamedDecl>(ParentCGF.CurSEHParent.getDecl());
      MangleContext &Mangler = CGM.getCXXABI().getMangleContext();
      bool IsMangledCXX = getLangOpts().CPlusPlus && ParentND &&
                          Mangler.shouldMangleCXXName(ParentND);
      std::string ParentName;
      if (Root->CurFn) {
        if (const llvm::DISubprogram *RootSP = Root->CurFn->getSubprogram()) {
          if (IsMangledCXX) {
            SmallVector<StringRef, 4> Scopes;
            for (const llvm::DIScope *S = RootSP->getScope(); S;
                 S = S->getScope()) {
              if (isa<llvm::DIFile>(S) || isa<llvm::DICompileUnit>(S))
                break;
              StringRef SN = S->getName();
              if (!SN.empty())
                Scopes.push_back(SN);
              else if (S->getTag() == llvm::dwarf::DW_TAG_namespace)
                Scopes.push_back("`anonymous namespace'");
              else if (S->getTag() == llvm::dwarf::DW_TAG_class_type ||
                       S->getTag() == llvm::dwarf::DW_TAG_structure_type ||
                       S->getTag() == llvm::dwarf::DW_TAG_union_type ||
                       S->getTag() == llvm::dwarf::DW_TAG_enumeration_type)
                Scopes.push_back("<unnamed-tag>");
            }
            for (StringRef Comp : llvm::reverse(Scopes)) {
              ParentName += Comp;
              ParentName += "::";
            }
          }
          ParentName += RootSP->getName();
        }
      }
      if (ParentName.empty() && ParentND)
        ParentName = IsMangledCXX ? ParentND->getQualifiedNameAsString()
                                  : ParentND->getNameAsString();
      if (!ParentName.empty()) {
        if (IsMangledCXX)
          SEHHelper->DisplayName =
              ("`" + ParentName + "'::`1'::" + KindAndNum).str();
        else
          SEHHelper->DisplayName = (ParentName + "$" + KindAndNum).str();
      }
    }
  }

  IsOutlinedSEHHelper = true;

  StartFunction(GlobalDecl(), RetTy, Fn, FnInfo, Args,
                OutlinedStmt->getBeginLoc(), OutlinedStmt->getBeginLoc());
  CurSEHParent = ParentCGF.CurSEHParent;

  // Record direct handles to implicit parameter allocas (no string scans).
  if (!IsFilter) {
    if (FramePtrDecl) {
      auto It = LocalDeclMap.find(FramePtrDecl);
      assert(It != LocalDeclMap.end() && "missing frame_pointer alloca");
      SEHHelper->FramePtrParamAlloca =
          cast<llvm::AllocaInst>(It->second.getBasePointer());
    }
    if (AbnTermDecl) {
      auto It = LocalDeclMap.find(AbnTermDecl);
      assert(It != LocalDeclMap.end() && "missing abnormal_termination alloca");
      SEHHelper->AbnormalTerminationSlot = It->second;
    }
  }

  CGM.SetInternalFunctionAttributes(GlobalDecl(), CurFn, FnInfo);
  StringRef ParentSec;
  // Check the parent declaration's section attributes before ParentCGF.CurFn's
  // section: EmitGlobalFunctionDefinition runs GenerateCode before
  // setNonAliasAttributes/setSectionAndTargetAttributes, so when a forward
  // declaration was referenced earlier with a different (or missing) section,
  // CurFn still carries the stale forward-declaration section during outlining.
  if (const Decl *ParentD = ParentCGF.CurGD.getDecl()
                                ? ParentCGF.CurGD.getDecl()
                                : ParentCGF.CurFuncDecl)
    ParentSec = CGM.getFunctionSection(ParentD);
  if (ParentSec.empty() && ParentCGF.CurFn && ParentCGF.CurFn->hasSection())
    ParentSec = ParentCGF.CurFn->getSection();
  if (!ParentSec.empty()) {
    if (Triple.isOSBinFormatCOFF()) {
      StringRef BaseSec = ParentSec.split('$').first;
      if (!BaseSec.empty()) {
        SmallString<64> HelperSec(BaseSec);
        HelperSec += "$x";
        CurFn->setSection(HelperSec);
      } else {
        CurFn->setSection(ParentSec);
      }
    } else {
      CurFn->setSection(ParentSec);
    }
  }
  for (const CodeGenFunction *P = &ParentCGF; P; P = P->ParentCGF) {
    if (P->isSEHTryScope()) {
      CurFn->addFnAttr(llvm::Attribute::NullPointerIsValid);
      CurFn->addFnAttr("async-exceptions");
      break;
    }
  }
  EmitCapturedLocals(ParentCGF, OutlinedStmt, IsFilter);
}

llvm::Function *
CodeGenFunction::GenerateSEHFilterFunction(CodeGenFunction &ParentCGF,
                                           const SEHExceptStmt &Except) {
  const Expr *FilterExpr = Except.getFilterExpr();
  startOutlinedSEHHelper(ParentCGF, true, FilterExpr);

  SEHFinallyLocalFinder FilterLocals;
  FilterLocals.Visit(FilterExpr);
  SEHHelper->FilterLocalLabels = std::move(FilterLocals.Labels);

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

  auto &Exit = *SEHHelper->FinallyExit;
  EmitStmt(FinallyBlock);

  // Normal fallthrough out of the __finally body aborts any staged return
  // value that was not committed via a bailout exit stub.
  if (HaveInsertPoint() && Exit.ReturnValueStagingActiveSlot.isValid())
    emitDestroyIfActiveSEHFinallyStaging(*this);

  // Emit deferred bailout exit stubs outside all inner cleanups so an inner
  // __finally or __except that intercepts control flow never leaves a stale
  // bailout code or overwrites the parent's return slot.
  if (!Exit.ExitDests.empty()) {
    if (HaveInsertPoint())
      EmitBranchThroughCleanup(ReturnBlock);
    for (auto [Idx, Dest] : llvm::enumerate(Exit.ExitDests)) {
      if (!Dest.isValid())
        continue;
      EmitBlock(Dest.getBlock());
      if (Idx < Exit.ExitCopiesReturnValue.size() &&
          Exit.ExitCopiesReturnValue[Idx] &&
          Exit.ReturnValueStaging.isValid() &&
          Exit.ReturnValueSlot.isValid()) {
        // Destroy any previously active outer return value only now that the
        // staged return is actually committing.
        if (Exit.ReturnValueActiveSlot.isValid())
          emitDestroyIfActiveSEHFinallyReturnValue(*this);

        const CXXConstructorDecl *TransferCtor =
            findSEHStagingTransferCtor(getContext(), Exit.ParentReturnType);
        if (TransferCtor && !TransferCtor->isTrivial()) {
          {
            RunCleanupsScope TransferCleanup(*this);
            if (Exit.ReturnValueStagingActiveSlot.isValid())
              EHStack.pushCleanup<DestroyActiveSEHFinallyStaging>(EHCleanup);

            const FunctionProtoType *FPT =
                TransferCtor->getType()->castAs<FunctionProtoType>();
            CallArgList Args;
            QualType ThisPointeeTy =
                TransferCtor->getThisType()->getPointeeType();
            Args.add(RValue::get(getAsNaturalPointerTo(Exit.ReturnValueSlot,
                                                       ThisPointeeTy)),
                     TransferCtor->getThisType());
            QualType ParamTy = *FPT->param_type_begin();
            llvm::Value *SrcPtr = getAsNaturalPointerTo(
                Exit.ReturnValueStaging, ParamTy.getNonReferenceType());
            Args.add(RValue::get(SrcPtr), ParamTy);
            EmitCXXConstructorCall(TransferCtor, Ctor_Complete,
                                   /*ForVirtualBase=*/false,
                                   /*Delegating=*/false, Exit.ReturnValueSlot,
                                   Args, AggValueSlot::DoesNotOverlap,
                                   SourceLocation(),
                                   /*NewPointerIsChecked=*/true);
          }
          if (Exit.ReturnValueActiveSlot.isValid())
            Builder.CreateStore(Builder.getTrue(), Exit.ReturnValueActiveSlot);
          if (Exit.ReturnValueStagingActiveSlot.isValid())
            emitDestroyIfActiveSEHFinallyStaging(*this);
        } else {
          llvm::Type *ElemTy = Exit.ReturnValueSlot.getElementType();
          if (ElemTy->isAggregateType()) {
            Builder.CreateMemCpy(Exit.ReturnValueSlot, Exit.ReturnValueStaging,
                                 CGM.getDataLayout().getTypeAllocSize(ElemTy));
          } else {
            llvm::Value *V = Builder.CreateLoad(Exit.ReturnValueStaging);
            Builder.CreateStore(V, Exit.ReturnValueSlot);
          }
          // Bitwise relocation transferred ownership out of Staging.
          if (Exit.ReturnValueStagingActiveSlot.isValid())
            Builder.CreateStore(Builder.getFalse(),
                                Exit.ReturnValueStagingActiveSlot);
          if (Exit.ReturnValueActiveSlot.isValid())
            Builder.CreateStore(Builder.getTrue(), Exit.ReturnValueActiveSlot);
        }
      }
      Builder.CreateStore(Builder.getInt32(Idx + 1), Exit.BailoutSlot);
      EmitBranch(ReturnBlock.getBlock());
    }
  }

  FinishFunction(FinallyBlock->getEndLoc());
  return CurFn;
}

llvm::Function *CodeGenFunction::GenerateSEHLocalUnwindFunction() {
  constexpr llvm::StringLiteral FilterName = "__clang_seh_local_unwind_filter";
  if (llvm::Function *F = CGM.getModule().getFunction(FilterName))
    return F;

  FunctionArgList Args;
  const llvm::Triple &Triple = CGM.getTarget().getTriple();
  if (Triple.getArch() != llvm::Triple::x86) {
    Args.push_back(ImplicitParamDecl::Create(
        getContext(), /*DC=*/nullptr, SourceLocation(),
        &getContext().Idents.get("exception_pointers"),
        getContext().VoidPtrTy, ImplicitParamKind::Other));
    if (sehFilterFrameIsThirdArg(Triple))
      Args.push_back(ImplicitParamDecl::Create(
          getContext(), /*DC=*/nullptr, SourceLocation(),
          &getContext().Idents.get("filter_address"), getContext().VoidPtrTy,
          ImplicitParamKind::Other));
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

llvm::Value *CodeGenFunction::EmitSEHExceptionInfo() {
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
  if (isOutlinedSEHFilter() && SEHHelper->AbnormalTerminationSlot.isValid()) {
    llvm::Value *Val = Builder.CreateLoad(SEHHelper->AbnormalTerminationSlot);
    return Builder.CreateZExt(Val, Int32Ty);
  }
  // Abnormal termination is the first parameter to the outlined finally helper.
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
  auto &Host = getOrCreateSEHHostState();

  if (const SEHFinallyStmt *Finally = S.getFinallyHandler()) {
    SEHFinallyExitPlan Plan = analyzeSEHFinallyExits(*this, Finally->getBlock());
    HelperCGF.SEHHelper =
        std::make_unique<SEHHelperState>(SEHHelperState::Kind::Finally);
    auto &Exit = *HelperCGF.SEHHelper->FinallyExit;

    Address BailoutSlot = Address::invalid();
    if (!Plan.Statements.empty()) {
      BailoutSlot =
          CreateTempAlloca(Int32Ty, getIntAlign(), "seh.finally.bailout");
      Exit.BailoutParentAlloca = BailoutSlot;
      for (auto [Index, Bailout] : llvm::enumerate(Plan.Statements))
        Exit.StmtToCode[Bailout] = Index + 1;
    }
    for (const Stmt *Unreach : Plan.UnreachableEscapes)
      Exit.StmtToCode[Unreach] = 0;

    CodeGenFunction &RootCGF = getSEHRootCGF();
    if (!isOutlinedSEHFilter() && hasNonTrivialReturnDestructor(RootCGF) &&
        (stmtContainsReturn(S.getTryBlock()) ||
         (Plan.HasReturn && Plan.HasNestedSEHTry))) {
      RootCGF.getOrCreateSEHReturnValueActiveSlot();
    }
    if (isOutlinedSEHFinally() && hasNonTrivialReturnDestructor(RootCGF) &&
        (stmtContainsReturn(S.getTryBlock()) || Plan.HasReturn) &&
        getOrCreateSEHFinallyReturnValueStaging().isValid()) {
      getOrCreateSEHFinallyReturnValueStagingActiveSlot();
    }

    bool ChildWritesToStaging = false;
    if (Plan.HasReturn && !isOutlinedSEHFilter()) {
      Exit.ParentReturnType = RootCGF.FnRetTy;
      Exit.ParentFnInfo = RootCGF.CurFnInfo;
      if (isOutlinedSEHFinally())
        Exit.NonNRVOLocals = SEHHelper->FinallyExit->NonNRVOLocals;

      // Only recover the return value slot when this finally directly executes
      // a return or contains a nested __try around a return (needing a staging
      // copy-back or abort cleanup).
      bool NeedsReturnValueRecovery =
          Plan.HasDirectReturn || Plan.HasReturnInNestedTry ||
          (RootCGF.SEHHost && RootCGF.SEHHost->ReturnValueActiveSlot.isValid());
      if (NeedsReturnValueRecovery) {
        Address Staging =
            (isOutlinedSEHFinally() && hasActiveSEHInterceptingCleanup())
                ? getOrCreateSEHFinallyReturnValueStaging()
                : Address::invalid();
        if (Staging.isValid()) {
          Exit.ReturnValueOwner = this;
          Exit.ReturnValueParentAddr = Staging;
          ChildWritesToStaging = true;
          if (hasNonTrivialReturnDestructor(RootCGF)) {
            Exit.ReturnValueActiveOwner = this;
            Exit.ReturnValueActiveParentAddr =
                getOrCreateSEHFinallyReturnValueStagingActiveSlot();
          }
        } else if (isOutlinedSEHFinally() &&
                   SEHHelper->FinallyExit->ReturnValueParentAddr.isValid()) {
          Exit.ReturnValueOwner = SEHHelper->FinallyExit->ReturnValueOwner;
          Exit.ReturnValueParentAddr =
              SEHHelper->FinallyExit->ReturnValueParentAddr;
          Exit.ReturnValueActiveOwner =
              SEHHelper->FinallyExit->ReturnValueActiveOwner;
          Exit.ReturnValueActiveParentAddr =
              SEHHelper->FinallyExit->ReturnValueActiveParentAddr;
        } else if (RootCGF.ReturnValue.isValid()) {
          Exit.ReturnValueOwner = &RootCGF;
          Exit.ReturnValueParentAddr = RootCGF.ReturnValue;
          if (RootCGF.SEHHost &&
              RootCGF.SEHHost->ReturnValueActiveSlot.isValid()) {
            Exit.ReturnValueActiveOwner = &RootCGF;
            Exit.ReturnValueActiveParentAddr =
                RootCGF.SEHHost->ReturnValueActiveSlot;
          }
        }
        for (const Stmt *Bailout : Plan.Statements) {
          if (const auto *R = dyn_cast<ReturnStmt>(Bailout)) {
            if (const VarDecl *NRVOCand = R->getNRVOCandidate()) {
              if (RootCGF.NRVOFlags.contains(NRVOCand) &&
                  !llvm::is_contained(Exit.NRVOCandidates, NRVOCand))
                Exit.NRVOCandidates.push_back(NRVOCand);
            }
          }
        }
      }
    }

    // Outline the finally block.
    llvm::Function *FinallyFunc =
        HelperCGF.GenerateSEHFinallyFunction(*this, *Finally);

    // If the root host tracks an active non-trivially destructible return
    // object, or this helper tracks a staged return object, ensure exception
    // unwind out of this __try/__finally destroys it.
    if (!IsOutlinedSEHHelper && RootCGF.SEHHost &&
        RootCGF.SEHHost->ReturnValueActiveSlot.isValid()) {
      EHStack.pushCleanup<DestroyActiveSEHFinallyReturnValue>(EHCleanup);
      Host.ReturnValueCleanupScopes.insert(&S);
    } else if (isOutlinedSEHFinally() &&
               SEHHelper->FinallyExit->ReturnValueStagingActiveSlot.isValid()) {
      EHStack.pushCleanup<DestroyActiveSEHFinallyStaging>(EHCleanup);
      Host.ReturnValueCleanupScopes.insert(&S);
    }

    if (BailoutSlot.isValid()) {
      auto &Info = Host.FinallyBailouts[FinallyFunc];
      Info.DestinationSlot = BailoutSlot;
      Info.Statements = std::move(Plan.Statements);
      Info.ChildWritesToStaging = ChildWritesToStaging;

      EHCatchScope *CatchScope = EHStack.pushCatch(1);
      llvm::Function *Filter = GenerateSEHLocalUnwindFunction();
      CatchScope->setHandler(0, Filter,
                             createBasicBlock("__except.localunwind"));
      Host.LocalUnwindScopes[&S] = FinallyFunc;
    }

    // Push a cleanup for __finally blocks.
    EHStack.pushCleanup<PerformSEHFinally>(NormalAndEHSEHFinallyCleanup,
                                           FinallyFunc);
    return;
  }

  // Otherwise, we must have an __except block.
  const SEHExceptStmt *Except = S.getExceptHandler();
  assert(Except);
  CodeGenFunction &RootCGF = getSEHRootCGF();
  if (isOutlinedSEHFinally() && hasNonTrivialReturnDestructor(RootCGF) &&
      stmtContainsReturn(S.getTryBlock()) &&
      getOrCreateSEHFinallyReturnValueStaging().isValid()) {
    getOrCreateSEHFinallyReturnValueStagingActiveSlot();
    EHStack.pushCleanup<DestroyActiveSEHFinallyStaging>(EHCleanup);
    Host.ReturnValueCleanupScopes.insert(&S);
  }
  EHCatchScope *CatchScope = EHStack.pushCatch(1);
  // Allocate the exception code slot now so x86-32 filter helpers can write to
  // it, but defer pushing it onto SEHCodeSlotStack until entering the __except
  // block in ExitSEHTryStmt. That way GetExceptionCode() inside this __try body
  // (or a nested __finally) still reads any enclosing __except block's code.
  Address CodeSlot =
      CreateMemTempWithoutCast(getContext().IntTy, "__exception_code");
  Host.PendingCodeSlots.emplace_back(&S, CodeSlot);

  llvm::Constant *C = ConstantEmitter(*this).tryEmitAbstract(
      Except->getFilterExpr(), getContext().IntTy);
  const llvm::Triple &Triple = CGM.getTarget().getTriple();
  if (Triple.getArch() != llvm::Triple::x86 && !Triple.isMIPS() &&
      !Triple.isPPC32() && !Triple.isAlpha() && C && C->isOneValue()) {
    CatchScope->setCatchAllHandler(0, createBasicBlock("__except"));
  } else {
    HelperCGF.SEHHelper =
        std::make_unique<SEHHelperState>(SEHHelperState::Kind::Filter);
    HelperCGF.SEHHelper->FilterCodeSlotParent = CodeSlot;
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
  auto &Host = getOrCreateSEHHostState();
  // Just pop the cleanup if it's a __finally block.
  if (S.getFinallyHandler()) {
    PopCleanupBlock();

    auto LocalUnwindIt = Host.LocalUnwindScopes.find(&S);
    if (LocalUnwindIt != Host.LocalUnwindScopes.end()) {
      EHCatchScope &CatchScope = cast<EHCatchScope>(*EHStack.begin());
      if (!CatchScope.hasEHBranches()) {
        CatchScope.clearHandlerBlocks();
        EHStack.popCatch();
      } else {
        auto BailoutIt = Host.FinallyBailouts.find(LocalUnwindIt->second);
        assert(BailoutIt != Host.FinallyBailouts.end());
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
      }
      Host.LocalUnwindScopes.erase(LocalUnwindIt);
    }

    if (Host.ReturnValueCleanupScopes.erase(&S))
      PopCleanupBlock();
    return;
  }

  // Emit llvm.seh.try.end() on every normal exit edge leaving the __try body.
  PopCleanupBlock();

  // Otherwise, we must have an __except block.
  const SEHExceptStmt *Except = S.getExceptHandler();
  assert(Except && "__try must have __finally xor __except");
  EHCatchScope &CatchScope = cast<EHCatchScope>(*EHStack.begin());
  assert(!Host.PendingCodeSlots.empty() &&
         Host.PendingCodeSlots.back().first == &S &&
         "missing pending SEH exception code slot");
  Address CodeSlot = Host.PendingCodeSlots.back().second;
  Host.PendingCodeSlots.pop_back();

  // Don't emit the __except block if the __try block is unreachable.
  if (!CatchScope.hasEHBranches()) {
    if (getLangOpts().CXXExceptions && currentFunctionUsesSEHTry())
      for (const Stmt *StmtInBlock : Except->getBlock()->body())
        if (const auto *DS = dyn_cast<DeclStmt>(StmtInBlock))
          for (const Decl *D : DS->decls())
            if (const auto *VD = dyn_cast<VarDecl>(D))
              if (VD->needsDestruction(getContext()))
                getContext().getDiagnostics().Report(
                    VD->getLocation(), diag::err_seh_object_unwinding);
    CatchScope.clearHandlerBlocks();
    EHStack.popCatch();
    if (Host.ReturnValueCleanupScopes.erase(&S))
      PopCleanupBlock();
    return;
  }

  // The fall-through block.
  llvm::BasicBlock *ContBB = createBasicBlock("__try.cont");
  if (HaveInsertPoint())
    Builder.CreateBr(ContBB);

  emitCatchDispatchBlock(*this, CatchScope);
  llvm::BasicBlock *CatchPadBB = CatchScope.getHandler(0).Block;
  EHStack.popCatch();

  EmitBlockAfterUses(CatchPadBB);

  llvm::CatchPadInst *CPI =
      cast<llvm::CatchPadInst>(CatchPadBB->getFirstNonPHIIt());
  llvm::BasicBlock *ExceptBB = createBasicBlock("__except");
  Builder.CreateCatchRet(CPI, ExceptBB);
  EmitBlock(ExceptBB);

  if (isOutlinedSEHFinally() &&
      SEHHelper->FinallyExit->ReturnValueStagingActiveSlot.isValid())
    emitDestroyIfActiveSEHFinallyStaging(*this);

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
  if (Host.ReturnValueCleanupScopes.erase(&S))
    PopCleanupBlock();
}

void CodeGenFunction::EmitSEHLeaveStmt(const SEHLeaveStmt &S) {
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
