//===- llvm/MC/MCParser/MasmParser.h - MASM Parser Interface ----*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_MC_MCPARSER_MASMPARSER_H
#define LLVM_MC_MCPARSER_MASMPARSER_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/MC/MCParser/MCAsmParser.h"
#include "llvm/Support/Casting.h"
#include "llvm/Support/Compiler.h"
#include "llvm/Support/SMLoc.h"
#include <ctime>
#include <optional>
#include <string>

namespace llvm {

class MCSymbol;

/// CodeView debug information level emitted by the MASM parser.
enum class MasmDebugInfoKind { Disabled, None, LineTablesOnly, Full };

/// MASM identifier case mapping mode (OPTION CASEMAP / /Cp / /Cu / /Cx).
enum class MasmCaseMap { NotPublic, None, All };

/// MASM calling convention / language type (.MODEL, PUBLIC, EXTERN, PROC).
enum class MasmCallingConv {
  None,
  C,
  Syscall,
  Stdcall,
  Pascal,
  Fortran,
  Basic,
  Fastcall,
};

/// Frame-relative procedure parameter or LOCAL variable descriptor.
struct MasmFrameVar {
  std::string Name;
  int64_t FrameOffset = 0;
  AsmTypeInfo Type;
};

/// Procedure prototype metadata (PROTO / PROC) used by INVOKE.
struct MasmProtoInfo {
  std::string Name;
  MasmCallingConv CallingConv = MasmCallingConv::None;
  unsigned ParamBytes = 0;
  bool IsVararg = false;
  SmallVector<unsigned, 8> ParamSizes;
};

/// Options controlling MASM parser behavior.
struct MasmParserOptions {
  MasmCaseMap CaseMap = MasmCaseMap::NotPublic;
  MasmCallingConv DefaultCallingConv = MasmCallingConv::None;
  unsigned StructPacking = 1;
  MasmDebugInfoKind DebugInfo = MasmDebugInfoKind::Disabled;
  StringRef ObjectFilename;
  StringRef ToolName;
  bool UseMD5 = false;
};

/// MASM-specific assembly parser interface extending MCAsmParser.
class MCMasmParser : public MCAsmParser {
protected:
  using MCAsmParser::MCAsmParser;

public:
  bool isParsingMasm() const override { return true; }

  static bool classof(const MCAsmParser *P) { return P->isParsingMasm(); }

  /// Enable or disable leading '.' in MASM identifiers (OPTION DOTNAME).
  virtual void setDotName(bool Enable) = 0;

  /// Return whether OPTION DOTNAME is enabled.
  virtual bool isDotName() const = 0;

  /// Return whether identifiers are case-sensitive (/Cp).
  virtual bool isCaseSensitiveIdentifiers() const = 0;

  /// Enter a MASM PROC scope.
  virtual void enterProcedure(MCSymbol *Symbol, StringRef DisplayName,
                              SMLoc Loc) = 0;

  /// Exit the current MASM PROC scope.
  virtual void exitProcedure() = 0;

  /// Record the active x86 processor feature bitmask for @Cpu.
  virtual void setCpuFlags(unsigned Flags) = 0;

  /// Record the active memory model (@Model) and language interface
  /// (@Interface) from .MODEL.
  virtual void setMemoryModel(unsigned Model, unsigned Interface) = 0;

  /// Return the active default calling convention from .MODEL / CLI.
  virtual MasmCallingConv getDefaultCallingConv() const = 0;

  /// Set the active default calling convention.
  virtual void setDefaultCallingConv(MasmCallingConv CC) = 0;

  /// Decorate a MASM symbol name according to calling convention rules.
  virtual std::string
  decorateSymbolName(StringRef Name, MasmCallingConv CC,
                     std::optional<unsigned> ParamBytes = std::nullopt)
      const = 0;

  /// Create or retrieve the decorated MCSymbol for a MASM identifier and
  /// register it for subsequent identifier lookups.
  virtual MCSymbol *
  getOrCreateDecoratedSymbol(StringRef Name, MasmCallingConv CC,
                             std::optional<unsigned> ParamBytes = std::nullopt) = 0;

  /// Resolve a MASM identifier to its decorated MCSymbol if one exists.
  virtual MCSymbol *resolveIdentifierSymbol(StringRef Name) = 0;

  /// Defer .SAFESEH symbol validation and emission until end of parse so
  /// forward-referenced PROCs pick up their calling-convention decoration.
  virtual void addPendingSafeSEHSymbol(StringRef Name, SMLoc Loc) = 0;

  /// Consume a pending PUBLIC declaration for Name, returning true if present.
  virtual bool consumePendingPublic(StringRef Name,
                                    MasmCallingConv *OutCC = nullptr,
                                    bool *HasExplicitCC = nullptr) = 0;

  /// Set / get OPTION CASEMAP mode.
  virtual void setCaseMap(MasmCaseMap Map) = 0;
  virtual MasmCaseMap getCaseMap() const = 0;

  /// Set / get OPTION SCOPED / NOSCOPED label visibility inside PROC.
  virtual void setScopedLabels(bool Scoped) = 0;
  virtual bool isScopedLabels() const = 0;

  /// Set / get OPTION PROC:PUBLIC|PRIVATE default procedure visibility.
  virtual void setDefaultProcPublic(bool Public) = 0;
  virtual bool isDefaultProcPublic() const = 0;

  /// Set / get OPTION PROLOGUE / EPILOGUE enable state.
  virtual void setPrologueEnabled(bool Enable) = 0;
  virtual bool isPrologueEnabled() const = 0;
  virtual void setEpilogueEnabled(bool Enable) = 0;
  virtual bool isEpilogueEnabled() const = 0;

  /// Record / query keywords disabled via OPTION NOKEYWORD:<...>.
  virtual void disableKeyword(StringRef Keyword) = 0;
  virtual bool isKeywordDisabled(StringRef Keyword) const = 0;

  /// Parse a MASM calling convention keyword (respecting OPTION NOKEYWORD).
  virtual std::optional<MasmCallingConv>
  parseCallingConvKeyword(StringRef Word) const = 0;

  /// Parse a MASM type specifier (scalar, SIMD, PTR, struct, NEAR/FAR/PROC).
  virtual bool parseTypeSpecifier(AsmTypeInfo &Type, bool &HasDataType,
                                  bool AllowAbs = false) = 0;

  /// Configure stack frame metadata for the active PROC.
  virtual void setProcedureFrame(MasmCallingConv CC, unsigned ParamBytes,
                                 bool HasParams, ArrayRef<MCRegister> UsesRegs,
                                 bool IsFramed = false) = 0;

  /// Register a parameter on the active PROC frame.
  virtual void addProcedureParam(StringRef Name, const AsmTypeInfo &Type,
                                 int64_t FrameOffset) = 0;

  /// Look up a frame-relative parameter or LOCAL variable in the active PROC.
  virtual bool lookupFrameVar(StringRef Name, MasmFrameVar &Out) const = 0;

  /// If the active PROC has an unemitted prologue, mark it emitted and
  /// populate prologue details (returns true if prologue instructions should
  /// be emitted).
  virtual bool takePendingPrologue(bool &HasFrame, unsigned &LocalBytes,
                                   SmallVectorImpl<MCRegister> &UsesRegs) = 0;

  /// Query epilogue details for the active PROC (returns true if epilogue
  /// instructions or stdcall RET adjustment should be emitted).
  virtual bool getEpilogueInfo(bool &HasFrame,
                               SmallVectorImpl<MCRegister> &UsesRegs,
                               unsigned &StdcallRetBytes) const = 0;

  /// Track ASSUME reg:PTR StructName register type assumptions.
  virtual void setAssumedRegType(MCRegister Reg, StringRef TypeName) = 0;
  virtual void clearAssumedRegTypes() = 0;
  virtual StringRef getAssumedRegType(MCRegister Reg) const = 0;

  /// Track ASSUME segment register bindings (keyed by lowercase segment
  /// register name: "cs", "ds", "es", "ss", "fs", "gs"; value is lowercase
  /// segment name, "flat", or "" for NOTHING).
  virtual void setAssumedSegment(StringRef SegRegName, StringRef SegName) = 0;
  virtual void setFlatModelAssumptions() = 0;
  virtual void clearAssumedSegments() = 0;
  virtual StringRef getAssumedSegment(StringRef SegRegName) const = 0;
  virtual bool hasExplicitSegmentAssumptions() const = 0;

  /// Track active MASM SEGMENT nesting and per-symbol segment membership.
  virtual void pushSegment(StringRef SegName, bool IsCode) = 0;
  virtual void popSegment() = 0;
  virtual StringRef getCurrentSegmentName() const = 0;
  virtual std::string getSymbolSegment(const MCSymbol *Sym) const = 0;
  virtual bool isExternalSymbolOutsideSegment(const MCSymbol *Sym) const = 0;

  /// Return true if Name/Sym refers to an untyped code label (colon-defined
  /// label, PROC, EXTERN :PROC/:NEAR/:FAR, or LABEL NEAR/FAR), including
  /// forward references, rather than a typed data variable.
  virtual bool isCodeLabel(StringRef Name, const MCSymbol *Sym) const = 0;

  /// Register / query procedure prototypes (PROTO / PROC) for INVOKE.
  virtual void registerPrototype(const MasmProtoInfo &Proto,
                                 bool RegisterExternDef) = 0;
  virtual bool lookupPrototype(StringRef Name, MasmProtoInfo &Out) const = 0;

  /// Inject synthetic MASM source text to be parsed immediately, resuming at
  /// ResumeLoc when the injected buffer reaches EOF.
  virtual void injectGeneratedSource(StringRef Text, SMLoc ResumeLoc,
                                     StringRef BufName = "<masm>") = 0;
};

/// Create an MCMasmParser instance for parsing Microsoft MASM-style assembly.
LLVM_ABI MCMasmParser *createMCMasmParser(SourceMgr &, MCContext &,
                                          MCStreamer &, const MCAsmInfo &,
                                          struct tm,
                                          const MasmParserOptions &Options,
                                          unsigned CB = 0);

} // end namespace llvm

#endif // LLVM_MC_MCPARSER_MASMPARSER_H
