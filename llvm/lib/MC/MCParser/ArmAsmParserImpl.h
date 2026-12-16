//===- ArmAsmParserImpl.h - Internal ARMASM Parser State --------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_LIB_MC_MCPARSER_ARMASMPARSERIMPL_H
#define LLVM_LIB_MC_MCPARSER_ARMASMPARSERIMPL_H

#include "ArmAsmExpr.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/MC/MCParser/ArmAsmParser.h"
#include "llvm/Support/raw_ostream.h"
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace llvm {

class ArmAsmDebugInfo;
class MCSection;
class MCSectionCOFF;
class MCSymbol;

/// Source location metadata for a logical ARMASM source line (including #line
/// overrides and macro expansion call stacks).
struct ArmAsmSourceLoc {
  std::string Filename;
  unsigned LineNo = 1;
  SMLoc Loc;
  std::string RawLine;
};

/// Macro call-site frame for MSBuild-compatible diagnostic stack traces.
struct ArmAsmMacroFrame {
  std::string Filename;
  unsigned LineNo = 1;
  std::string InvocationText;
};

/// Concrete implementation of MCArmAsmParser.
/// Directive handling and control flow are split across ArmAsmDirectives.cpp
/// and ArmAsmControl.cpp to keep each translation unit focused and modular.
class ArmAsmParserImpl : public MCArmAsmParser {
public:
  ArmAsmParserOptions Opts;
  ArmAsmVarTable Vars;

  // Diagnostic state.
  DenseSet<unsigned> IgnoredWarningSet;
  std::unique_ptr<raw_fd_ostream> ErrorFileOS;
  SmallVector<ArmAsmMacroFrame, 8> MacroCallStack;
  unsigned ErrorCount = 0;
  unsigned WarningCount = 0;
  bool ReachedEnd = false;
  bool IsPass1 = false;
  bool SuppressDiagnostics = false;
  bool ParsingMSInlineAsm = false;
  const MCInstrInfo *MCII = nullptr;

  // Current logical source position (updated per line & #line directive).
  ArmAsmSourceLoc CurLoc;

  // Current section / mode state.
  MCSection *CurSection = nullptr;
  std::string CurAreaName;
  std::string CurAreaCanonicalKey;
  bool CurAreaIsCode = true;
  bool CurAreaNoInit = false;
  unsigned CurAreaAlignLog2 = 2;
  bool CurSectionSwitched = false;
  bool CurThumbMode = false;
  unsigned NextAreaUniqueID = 1;

  struct AreaRecord {
    MCSectionCOFF *Section = nullptr;
    std::string ComdatKey;
    unsigned AlignLog2 = 2;
    bool IsCode = true;
    bool NoInit = false;
  };
  StringMap<AreaRecord> Areas;
  StringMap<uint64_t> AreaOffsets;
  bool InProc = false;
  std::string CurProcName;

  // Exported / imported / defined-label symbol tracking.
  StringMap<bool> ExportedSymbols;
  StringMap<bool> Pass1ExportedSymbols;
  StringMap<bool> ImportedSymbols;
  StringMap<bool> DefinedLabels;

  // Pass-1 label offset tracking for accurate Thumb-2 branch relaxation sizing.
  struct Pass1LabelLoc {
    std::string AreaKey;
    uint64_t Offset = 0;
  };
  StringMap<Pass1LabelLoc> Pass1LabelLocations;
  struct Pass1BranchInfo {
    std::string LabelName;
    std::string TargetName;
    std::string AreaKey;
    uint64_t Offset = 0;
    bool IsCond = false;
  };
  std::vector<Pass1BranchInfo> Pass1PendingBranches;

  // Storage map (MAP/^ and FIELD/#) state.
  int64_t StorageMapCounter = 0;
  std::string StorageMapBaseReg;
  int64_t StorageMapBaseRegNum = -1;

  // Numeric local labels (0-99) and ROUT scope state.
  unsigned CurLocalScopeID = 1;
  std::string CurRoutineName;
  unsigned CurMacroDepth = 0;
  unsigned CurEventSeq = 0;
  struct LocalLabelDef {
    unsigned ScopeID = 0;
    unsigned MacroDepth = 0;
    unsigned EventSeq = 0;
    unsigned Number = 0;
    std::string RoutineName;
    std::string InternalSymName;
  };
  std::vector<LocalLabelDef> LocalLabelDefs;
  DenseMap<unsigned, std::string> LocalLabelByEvent;

  // Symbol tables for constants, register aliases, and based MAP/FIELD symbols.
  StringMap<ArmAsmValue> Symbols;
  StringMap<ArmAsmValue> Pass1Symbols;
  StringMap<ArmAsmRegisterAlias> RegisterAliases;
  StringMap<ArmAsmRegisterAlias> Pass1RegisterAliases;
  struct OwnedBasedField {
    std::string BaseRegister;
    int64_t Offset = 0;
  };
  StringMap<OwnedBasedField> BasedFields;
  StringMap<int64_t> SymbolSizes;

  // Pending symbolic data item (held briefly so an immediately following RELOC
  // directive can override its relocation type) and last emitted item anchor.
  struct PendingSymbolicData {
    unsigned Width = 0;
    const MCExpr *Expr = nullptr;
    MCSymbol *BaseSym = nullptr;
    int64_t Addend = 0;
    MCSymbol *AtSym = nullptr;
    SMLoc Loc;
  };
  std::optional<PendingSymbolicData> PendingData;
  MCSymbol *LastEmitSym = nullptr;
  unsigned LastEmitSize = 0;
  MCSymbol *CurLinePCSym = nullptr;

  // Optional CodeView debug info emitter (-g).
  std::unique_ptr<ArmAsmDebugInfo> DebugInfo;

  // Currently lexed instruction/expression buffer (ActiveLexerBuf points to
  // either a SourceMgr-owned buffer or ActiveLexerStorage).
  std::string ActiveLexerStorage;
  StringRef ActiveLexerBuf;

  ArmAsmParserImpl(SourceMgr &SM, MCContext &Ctx, MCStreamer &Out,
                   const MCAsmInfo &MAI, const ArmAsmParserOptions &Options,
                   const MCInstrInfo *MCII = nullptr);
  ~ArmAsmParserImpl() override;

  // MCArmAsmParser overrides.
  const ArmAsmParserOptions &getOptions() const override { return Opts; }
  std::optional<ArmAsmRegisterAlias>
  lookUpRegisterAlias(StringRef Name) const override;
  std::optional<ArmAsmBasedField>
  lookUpBasedField(StringRef Name) const override;

  // MCAsmParser overrides.
  void addDirectiveHandler(StringRef Directive,
                           ExtensionDirectiveHandler Handler) override {}
  void addAliasForDirective(StringRef Directive, StringRef Alias) override {}
  bool Run(bool NoInitialTextSection, bool NoFinalize = false) override;
  void setParsingMSInlineAsm(bool V) override { ParsingMSInlineAsm = V; }
  bool isParsingMSInlineAsm() override { return ParsingMSInlineAsm; }
  bool parseMSInlineAsm(std::string &AsmString, unsigned &NumOutputs,
                        unsigned &NumInputs,
                        SmallVectorImpl<std::pair<void *, bool>> &OpDecls,
                        SmallVectorImpl<std::string> &Constraints,
                        SmallVectorImpl<std::string> &Clobbers,
                        const MCInstrInfo *MII, MCInstPrinter *IP,
                        MCAsmParserSemaCallback &SI) override {
    return true;
  }

  void Note(SMLoc L, const Twine &Msg, SMRange Range = {}) override;
  bool Warning(SMLoc L, const Twine &Msg, SMRange Range = {}) override;
  bool printError(SMLoc L, const Twine &Msg, SMRange Range = {}) override;

  const AsmToken &Lex() override;
  bool parseIdentifier(StringRef &Res) override;
  StringRef parseStringToEndOfStatement() override;
  bool parseEscapedString(std::string &Data) override;
  bool parseAngleBracketString(std::string &Data) override;
  void eatToEndOfStatement() override;
  bool parseExpression(const MCExpr *&Res, SMLoc &EndLoc) override;
  bool parsePrimaryExpr(const MCExpr *&Res, SMLoc &EndLoc,
                        AsmTypeInfo *TypeInfo = nullptr) override;
  bool parseParenExpression(const MCExpr *&Res, SMLoc &EndLoc) override;
  bool parseAbsoluteExpression(int64_t &Res) override;
  bool checkForValidSection() override;

  bool hadError() const { return HadError; }

  // MSBuild-compatible diagnostics: file(line) : error/warning Axxxx: msg
  bool emitArmError(unsigned Code, const Twine &Msg);
  bool emitArmWarning(unsigned Code, const Twine &Msg) override;
  void emitArmInfo(unsigned Level, const Twine &Msg);

  // Build an ArmAsmExprContext bound to current parser state.
  ArmAsmExprContext makeExprContext(bool AllowSymbolic = false);

  // Process a single pre-expanded line (label, opcode, args) in current pass.
  bool processExpandedLine(StringRef Label, StringRef Op, StringRef Args);

  // Dispatch a recognized ARMASM directive. Returns std::nullopt if Op is not
  // a directive (so caller should treat it as a target machine instruction);
  // otherwise returns true on error, false on success.
  std::optional<bool> tryParseDirective(StringRef Label, StringRef Op,
                                        StringRef Args);

  // Numeric local label helpers.
  static bool parseNumericLocalLabelDef(StringRef Label, unsigned &NumOut,
                                        StringRef &RoutNameOut);
  std::optional<std::string>
  resolveNumericLocalLabel(StringRef Ref, std::string *ErrOut = nullptr) const;
  std::string rewriteLocalLabelRefsInOperands(StringRef Operands,
                                              bool &HadErr);

  // Ensure an active section exists and has been switched into MCStreamer.
  void ensureSectionEmitted();

  // Emit a label (or numeric local label) in the current section.
  MCSymbol *emitLabelIfPresent(StringRef Label);

  // Resolve a file path relative to current file, CWD, and -I include dirs.
  std::optional<std::string> resolveIncludePath(StringRef Filename) const;

  // Parse and emit a target machine instruction line.
  bool parseTargetInstruction(StringRef Label, StringRef Mnemonic,
                              StringRef Operands);

  // Measure encoded byte width of an instruction for `?label` queries.
  int64_t measureInstructionSize(StringRef Mnemonic, StringRef Operands,
                                 StringRef LabelForPass1 = "");

  // Emit CLI-driven COFF metadata (@feat.00, -funcOverride:).
  void emitCommandLineMetadata();

  // Flush any pending symbolic data item not overridden by a RELOC directive.
  void flushPendingData();

private:
  raw_ostream &diagStream();
  void printCallStack(raw_ostream &OS);
};

} // end namespace llvm

#endif // LLVM_LIB_MC_MCPARSER_ARMASMPARSERIMPL_H
