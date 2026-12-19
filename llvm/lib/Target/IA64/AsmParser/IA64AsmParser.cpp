//===-- IA64AsmParser.cpp - Parse IA-64 (Itanium) assembly to MCInst ------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Full IAS and GAS compatible assembly parser for the Intel Itanium (IA-64)
// architecture, supporting explicit bundling ({ .mmi ... }), auto-bundling
// with IA64MCChecker stop-bit insertion, prefix qualifying predicates (pN),
// `#` symbol disambiguation, `@` relocation operators, `.regstk`/`.rot*`,
// `.pred.rel`, IAS data directives, and all Itanium unwind directives.
//
//===----------------------------------------------------------------------===//

#include "MCTargetDesc/IA64BaseInfo.h"
#include "MCTargetDesc/IA64MCChecker.h"
#include "MCTargetDesc/IA64MCTargetDesc.h"
#include "MCTargetDesc/IA64TargetStreamer.h"
#include "TargetInfo/IA64TargetInfo.h"
#include "llvm/ADT/APFloat.h"
#include "llvm/ADT/SmallBitVector.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/ADT/StringSwitch.h"
#include "llvm/ADT/Twine.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/MC/MCAsmInfo.h"
#include "llvm/MC/MCContext.h"
#include "llvm/MC/MCDirectives.h"
#include "llvm/MC/MCExpr.h"
#include "llvm/MC/MCInst.h"
#include "llvm/MC/MCInstrDesc.h"
#include "llvm/MC/MCInstrInfo.h"
#include "llvm/MC/MCParser/AsmLexer.h"
#include "llvm/MC/MCParser/MCAsmParser.h"
#include "llvm/MC/MCParser/MCParsedAsmOperand.h"
#include "llvm/MC/MCParser/MCTargetAsmParser.h"
#include "llvm/MC/MCRegister.h"
#include "llvm/MC/MCRegisterInfo.h"
#include "llvm/MC/MCSectionCOFF.h"
#include "llvm/MC/MCSectionELF.h"
#include "llvm/MC/MCStreamer.h"
#include "llvm/MC/MCSubtargetInfo.h"
#include "llvm/MC/MCSymbol.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Support/Alignment.h"
#include "llvm/Support/Casting.h"
#include "llvm/Support/Compiler.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/SMLoc.h"
#include "llvm/Support/raw_ostream.h"
#include <array>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <utility>

using namespace llvm;

#define DEBUG_TYPE "ia64-asm-parser"

namespace {

/// Extract top-level IA64::Specifier from an expression (S_None if none).
static IA64::Specifier getExprSpecifier(const MCExpr *E) {
  if (const auto *SE = dyn_cast_or_null<MCSpecifierExpr>(E))
    return static_cast<IA64::Specifier>(SE->getSpecifier());
  return IA64::S_None;
}

class IA64Operand : public MCParsedAsmOperand {
  enum class KindTy { Token, Register, Immediate } Kind;

  std::string Tok;
  MCRegister Reg;
  const MCExpr *Imm = nullptr;
  bool UnionSignedUnsigned = false;
  SMLoc StartLoc;
  SMLoc EndLoc;

  IA64Operand(KindTy K, SMLoc S, SMLoc E) : Kind(K), StartLoc(S), EndLoc(E) {}

public:
  static std::unique_ptr<IA64Operand> createToken(StringRef Str, SMLoc Loc) {
    auto Op =
        std::unique_ptr<IA64Operand>(new IA64Operand(KindTy::Token, Loc, Loc));
    Op->Tok = Str.str();
    return Op;
  }

  static std::unique_ptr<IA64Operand> createReg(MCRegister RegNo, SMLoc S,
                                                SMLoc E) {
    auto Op =
        std::unique_ptr<IA64Operand>(new IA64Operand(KindTy::Register, S, E));
    Op->Reg = RegNo;
    return Op;
  }

  static std::unique_ptr<IA64Operand>
  createImm(const MCExpr *Val, SMLoc S, SMLoc E, bool UnionSU = false) {
    auto Op =
        std::unique_ptr<IA64Operand>(new IA64Operand(KindTy::Immediate, S, E));
    Op->Imm = Val;
    Op->UnionSignedUnsigned = UnionSU;
    return Op;
  }

  bool isToken() const override { return Kind == KindTy::Token; }
  bool isReg() const override { return Kind == KindTy::Register; }
  bool isImm() const override { return Kind == KindTy::Immediate; }
  bool isMem() const override { return false; }

  StringRef getToken() const {
    assert(Kind == KindTy::Token && "Invalid type access!");
    return Tok;
  }

  MCRegister getReg() const override {
    assert(Kind == KindTy::Register && "Invalid type access!");
    return Reg;
  }

  const MCExpr *getImm() const {
    assert(Kind == KindTy::Immediate && "Invalid type access!");
    return Imm;
  }

  SMLoc getStartLoc() const override { return StartLoc; }
  SMLoc getEndLoc() const override { return EndLoc; }

  //===--------------------------------------------------------------------===//
  // TableGen Operand Predicates (matching IA64GenAsmMatcher.inc)
  //===--------------------------------------------------------------------===//

  bool isQPred() const {
    return isReg() && getReg() >= IA64::P0 && getReg() <= IA64::P63;
  }

  DiagnosticPredicate isSImm1() const {
    if (!isImm())
      return DiagnosticPredicate::NoMatch;
    int64_t Val;
    if (!Imm->evaluateAsAbsolute(Val))
      return DiagnosticPredicate::NearMatch;
    bool Fits = (Val == 0 || Val == -1) || (UnionSignedUnsigned && Val == 1);
    return Fits ? DiagnosticPredicate::Match : DiagnosticPredicate::NearMatch;
  }

  DiagnosticPredicate isSImm8() const {
    if (!isImm())
      return DiagnosticPredicate::NoMatch;
    int64_t Val;
    if (!Imm->evaluateAsAbsolute(Val))
      return DiagnosticPredicate::NearMatch;
    bool Fits = isInt<8>(Val) || (UnionSignedUnsigned && isUInt<8>(Val));
    return Fits ? DiagnosticPredicate::Match : DiagnosticPredicate::NearMatch;
  }

  DiagnosticPredicate isSImm9() const {
    if (!isImm())
      return DiagnosticPredicate::NoMatch;
    int64_t Val;
    if (!Imm->evaluateAsAbsolute(Val))
      return DiagnosticPredicate::NearMatch;
    bool Fits = isInt<9>(Val) || (UnionSignedUnsigned && isUInt<9>(Val));
    return Fits ? DiagnosticPredicate::Match : DiagnosticPredicate::NearMatch;
  }

  DiagnosticPredicate isSImm14() const {
    if (!isImm())
      return DiagnosticPredicate::NoMatch;
    int64_t Val;
    if (Imm->evaluateAsAbsolute(Val)) {
      bool Fits = isInt<14>(Val) || (UnionSignedUnsigned && isUInt<14>(Val));
      return Fits ? DiagnosticPredicate::Match : DiagnosticPredicate::NearMatch;
    }
    // Allow 14-bit relocatable specifiers; reject 22/64-bit relocations so
    // generic `add r1 = @gprel(s), gp` selects ADDL rather than ADDS.
    switch (getExprSpecifier(Imm)) {
    case IA64::S_None:
    case IA64::S_TPREL:
    case IA64::S_DTPREL:
    case IA64::S_SREL:
      return DiagnosticPredicate::Match;
    default:
      return DiagnosticPredicate::NearMatch;
    }
  }

  DiagnosticPredicate isSImm22() const {
    if (!isImm())
      return DiagnosticPredicate::NoMatch;
    int64_t Val;
    if (Imm->evaluateAsAbsolute(Val)) {
      bool Fits = isInt<22>(Val) || (UnionSignedUnsigned && isUInt<22>(Val));
      return Fits ? DiagnosticPredicate::Match : DiagnosticPredicate::NearMatch;
    }
    return DiagnosticPredicate::Match;
  }

  DiagnosticPredicate isImm64() const {
    return isImm() ? DiagnosticPredicate::Match : DiagnosticPredicate::NoMatch;
  }

  DiagnosticPredicate isImm62() const {
    if (!isImm())
      return DiagnosticPredicate::NoMatch;
    int64_t Val;
    if (Imm->evaluateAsAbsolute(Val))
      return (isUInt<62>(static_cast<uint64_t>(Val)) || isInt<62>(Val))
                 ? DiagnosticPredicate::Match
                 : DiagnosticPredicate::NearMatch;
    return DiagnosticPredicate::Match;
  }

  DiagnosticPredicate isUImm2() const {
    if (!isImm())
      return DiagnosticPredicate::NoMatch;
    int64_t Val;
    if (!Imm->evaluateAsAbsolute(Val))
      return DiagnosticPredicate::NearMatch;
    bool Fits = isUInt<2>(Val) || (UnionSignedUnsigned && isInt<2>(Val));
    return Fits ? DiagnosticPredicate::Match : DiagnosticPredicate::NearMatch;
  }

  DiagnosticPredicate isUImm4() const {
    if (!isImm())
      return DiagnosticPredicate::NoMatch;
    int64_t Val;
    if (!Imm->evaluateAsAbsolute(Val))
      return DiagnosticPredicate::NearMatch;
    bool Fits = isUInt<4>(Val) || (UnionSignedUnsigned && isInt<4>(Val));
    return Fits ? DiagnosticPredicate::Match : DiagnosticPredicate::NearMatch;
  }

  DiagnosticPredicate isUImm5() const {
    if (!isImm())
      return DiagnosticPredicate::NoMatch;
    int64_t Val;
    if (!Imm->evaluateAsAbsolute(Val))
      return DiagnosticPredicate::NearMatch;
    bool Fits = isUInt<5>(Val) || (UnionSignedUnsigned && isInt<5>(Val));
    return Fits ? DiagnosticPredicate::Match : DiagnosticPredicate::NearMatch;
  }

  DiagnosticPredicate isUImm6() const {
    if (!isImm())
      return DiagnosticPredicate::NoMatch;
    int64_t Val;
    if (!Imm->evaluateAsAbsolute(Val))
      return DiagnosticPredicate::NearMatch;
    bool Fits = isUInt<6>(Val) || (UnionSignedUnsigned && isInt<6>(Val));
    return Fits ? DiagnosticPredicate::Match : DiagnosticPredicate::NearMatch;
  }

  DiagnosticPredicate isUImm7() const {
    if (!isImm())
      return DiagnosticPredicate::NoMatch;
    int64_t Val;
    if (!Imm->evaluateAsAbsolute(Val))
      return DiagnosticPredicate::NearMatch;
    bool Fits = isUInt<7>(Val) || (UnionSignedUnsigned && isInt<7>(Val));
    return Fits ? DiagnosticPredicate::Match : DiagnosticPredicate::NearMatch;
  }

  DiagnosticPredicate isUImm8() const {
    if (!isImm())
      return DiagnosticPredicate::NoMatch;
    int64_t Val;
    if (!Imm->evaluateAsAbsolute(Val))
      return DiagnosticPredicate::NearMatch;
    bool Fits = isUInt<8>(Val) || (UnionSignedUnsigned && isInt<8>(Val));
    return Fits ? DiagnosticPredicate::Match : DiagnosticPredicate::NearMatch;
  }

  DiagnosticPredicate isUImm9() const {
    if (!isImm())
      return DiagnosticPredicate::NoMatch;
    int64_t Val;
    if (!Imm->evaluateAsAbsolute(Val))
      return DiagnosticPredicate::NearMatch;
    bool Fits = isUInt<9>(Val) || (UnionSignedUnsigned && isInt<9>(Val));
    return Fits ? DiagnosticPredicate::Match : DiagnosticPredicate::NearMatch;
  }

  DiagnosticPredicate isUImm21() const {
    if (!isImm())
      return DiagnosticPredicate::NoMatch;
    int64_t Val;
    if (!Imm->evaluateAsAbsolute(Val))
      return DiagnosticPredicate::NearMatch;
    bool Fits = isUInt<21>(Val) || (UnionSignedUnsigned && isInt<21>(Val));
    return Fits ? DiagnosticPredicate::Match : DiagnosticPredicate::NearMatch;
  }

  DiagnosticPredicate isUImm24() const {
    if (!isImm())
      return DiagnosticPredicate::NoMatch;
    int64_t Val;
    if (!Imm->evaluateAsAbsolute(Val))
      return DiagnosticPredicate::NearMatch;
    bool Fits = isUInt<24>(Val) || (UnionSignedUnsigned && isInt<24>(Val));
    return Fits ? DiagnosticPredicate::Match : DiagnosticPredicate::NearMatch;
  }

  DiagnosticPredicate isCount2() const {
    if (!isImm())
      return DiagnosticPredicate::NoMatch;
    int64_t Val;
    if (!Imm->evaluateAsAbsolute(Val))
      return DiagnosticPredicate::NearMatch;
    return (Val >= 1 && Val <= 4) ? DiagnosticPredicate::Match
                                  : DiagnosticPredicate::NearMatch;
  }

  DiagnosticPredicate isCount2_3() const {
    if (!isImm())
      return DiagnosticPredicate::NoMatch;
    int64_t Val;
    if (!Imm->evaluateAsAbsolute(Val))
      return DiagnosticPredicate::NearMatch;
    return (Val >= 1 && Val <= 3) ? DiagnosticPredicate::Match
                                  : DiagnosticPredicate::NearMatch;
  }

  DiagnosticPredicate isCCount5() const {
    if (!isImm())
      return DiagnosticPredicate::NoMatch;
    int64_t Val;
    if (!Imm->evaluateAsAbsolute(Val))
      return DiagnosticPredicate::NearMatch;
    return (Val >= 0 && Val <= 31) ? DiagnosticPredicate::Match
                                   : DiagnosticPredicate::NearMatch;
  }

  DiagnosticPredicate isPmpyShrCount() const {
    if (!isImm())
      return DiagnosticPredicate::NoMatch;
    int64_t Val;
    if (!Imm->evaluateAsAbsolute(Val))
      return DiagnosticPredicate::NearMatch;
    return (Val == 0 || Val == 7 || Val == 15 || Val == 16)
               ? DiagnosticPredicate::Match
               : DiagnosticPredicate::NearMatch;
  }

  DiagnosticPredicate isTFImm5() const {
    if (!isImm())
      return DiagnosticPredicate::NoMatch;
    int64_t Val;
    if (!Imm->evaluateAsAbsolute(Val))
      return DiagnosticPredicate::NearMatch;
    return (Val >= 32 && Val <= 63) ? DiagnosticPredicate::Match
                                    : DiagnosticPredicate::NearMatch;
  }

  DiagnosticPredicate isLfetchStride() const {
    if (!isImm())
      return DiagnosticPredicate::NoMatch;
    int64_t Val;
    if (!Imm->evaluateAsAbsolute(Val))
      return DiagnosticPredicate::NearMatch;
    return (Val >= -1024 && Val <= 1023) ? DiagnosticPredicate::Match
                                         : DiagnosticPredicate::NearMatch;
  }

  DiagnosticPredicate isLen4() const {
    if (!isImm())
      return DiagnosticPredicate::NoMatch;
    int64_t Val;
    if (!Imm->evaluateAsAbsolute(Val))
      return DiagnosticPredicate::NearMatch;
    return (Val >= 1 && Val <= 16) ? DiagnosticPredicate::Match
                                   : DiagnosticPredicate::NearMatch;
  }

  DiagnosticPredicate isLen6() const {
    if (!isImm())
      return DiagnosticPredicate::NoMatch;
    int64_t Val;
    if (!Imm->evaluateAsAbsolute(Val))
      return DiagnosticPredicate::NearMatch;
    return (Val >= 1 && Val <= 64) ? DiagnosticPredicate::Match
                                   : DiagnosticPredicate::NearMatch;
  }

  DiagnosticPredicate isInc3() const {
    if (!isImm())
      return DiagnosticPredicate::NoMatch;
    int64_t Val;
    if (!Imm->evaluateAsAbsolute(Val))
      return DiagnosticPredicate::NearMatch;
    switch (Val) {
    case -16:
    case -8:
    case -4:
    case -1:
    case 1:
    case 4:
    case 8:
    case 16:
      return DiagnosticPredicate::Match;
    default:
      return DiagnosticPredicate::NearMatch;
    }
  }

  DiagnosticPredicate isMask17() const {
    if (!isImm())
      return DiagnosticPredicate::NoMatch;
    int64_t Val;
    if (!Imm->evaluateAsAbsolute(Val))
      return DiagnosticPredicate::NearMatch;
    // Accept both signed 17-bit masks (e.g. -1, -65473) and unsigned 0..0x1ffff.
    return (isInt<17>(Val) || isUInt<17>(Val)) ? DiagnosticPredicate::Match
                                               : DiagnosticPredicate::NearMatch;
  }

  DiagnosticPredicate isImm44() const {
    if (!isImm())
      return DiagnosticPredicate::NoMatch;
    int64_t Val;
    if (!Imm->evaluateAsAbsolute(Val))
      return DiagnosticPredicate::NearMatch;
    // mov pr.rot = imm44 encodes signed bits [43:16]; low 16 bits must be 0.
    return (((static_cast<uint64_t>(Val) & 0xFFFFULL) == 0) &&
            (isInt<44>(Val) || isUInt<44>(Val)))
               ? DiagnosticPredicate::Match
               : DiagnosticPredicate::NearMatch;
  }

  DiagnosticPredicate isTag13() const {
    if (!isImm())
      return DiagnosticPredicate::NoMatch;
    int64_t Val;
    if (Imm->evaluateAsAbsolute(Val))
      return (((Val & 0xF) == 0) && isInt<13>(Val))
                 ? DiagnosticPredicate::Match
                 : DiagnosticPredicate::NearMatch;
    return DiagnosticPredicate::Match;
  }

  DiagnosticPredicate isBrTarget25() const {
    return isImm() ? DiagnosticPredicate::Match : DiagnosticPredicate::NoMatch;
  }

  DiagnosticPredicate isBrTarget64() const {
    return isImm() ? DiagnosticPredicate::Match : DiagnosticPredicate::NoMatch;
  }

  //===--------------------------------------------------------------------===//
  // Render Methods
  //===--------------------------------------------------------------------===//

  void addRegOperands(MCInst &Inst, unsigned N) const {
    assert(N == 1 && "Invalid number of operands!");
    Inst.addOperand(MCOperand::createReg(getReg()));
  }

  void addImmOperands(MCInst &Inst, unsigned N) const {
    assert(N == 1 && "Invalid number of operands!");
    if (const auto *CE = dyn_cast<MCConstantExpr>(Imm)) {
      Inst.addOperand(MCOperand::createImm(CE->getValue()));
      return;
    }
    int64_t Val = 0;
    if (Imm->evaluateAsAbsolute(Val)) {
      Inst.addOperand(MCOperand::createImm(Val));
      return;
    }
    Inst.addOperand(MCOperand::createExpr(Imm));
  }

  void print(raw_ostream &OS, const MCAsmInfo &MAI) const override {
    switch (Kind) {
    case KindTy::Token:
      OS << "'" << getToken() << "'";
      break;
    case KindTy::Register:
      OS << "<register " << getReg().id() << ">";
      break;
    case KindTy::Immediate:
      MAI.printExpr(OS, *getImm());
      break;
    }
  }
};

class IA64AsmParser : public MCTargetAsmParser {
  enum class BundleMode { Auto, Explicit };

  struct RotRange {
    unsigned BaseOffset = 0; // Offset from r32 / f32 / p16
    unsigned Count = 0;
  };

  struct PendingInsn {
    MCInst Inst;
    SMLoc Loc;
    bool StopAfter = false;
    bool IsGenericUnit = false; // Bare nop/break/hint/chk.s adaptable to slot
  };

  // Bundling & DV state.
  BundleMode Mode = BundleMode::Auto;
  bool IsBigEndianData = false;
  IA64MCChecker Checker;

  // Explicit bundle (`{ .tpl ... }`) state.
  bool InExplicitBundle = false;
  int ExplicitTemplate = -1; // -1 = unspecified, else 5-bit base (even)
  SMLoc ExplicitBundleLoc;
  SmallVector<PendingInsn, 3> ExplicitSlots;

  // Auto-bundling / standalone lookahead buffer.
  std::deque<PendingInsn> PendingQueue;

  // Per-instruction transient parse state.
  MCRegister ParsedQP = IA64::NoRegister;
  SMLoc ParsedQPLoc;
  bool ParsedHasTrailingStop = false;
  bool ParsedIsGenericUnit = false;
  bool ParsedWasUnqualifiedMov = false;

  // `.radix` state stack (each entry is {Radix, LexMasmIntegers}).
  unsigned CurRadix = 10;
  bool CurLexMasm = false;
  SmallVector<std::pair<unsigned, bool>, 4> RadixStack;

  // `.regstk i, l, o, r` register stack mapping.
  unsigned RegStkIn = 0;
  unsigned RegStkLoc = 0;
  unsigned RegStkOut = 0;
  unsigned RegStkRot = 0;

  // `.rotr` / `.rotf` / `.rotp` rotating register arrays.
  StringMap<RotRange> RotGRs;
  StringMap<RotRange> RotFRs;
  StringMap<RotRange> RotPRs;

  // `.alias sym, "external_name"` symbol aliases.
  StringMap<std::string> SymbolAliases;

  // `.secalias alias, "real_section_name"` section aliases.
  StringMap<std::string> SectionAliases;

  // `llvm-ias` CLI compatibility mode flags (configured via
  // MCTargetOptions::AssemblyLanguage = "ias[:flag1,flag2,...]").
  bool IASMode = false;
  bool StrictExplicitDV = false;   // -X explicit (DV violations are errors)
  bool AutoUnwindMode = false;     // -X unwind
  bool VRALMode = false;           // -X vral
  bool RejectPrivileged = false;   // -N pi
  bool AllowUnionImm = false;      // -N us
  bool SuppressReservedCR = false; // -N rc
  bool CloseFCalls = false;        // -N close_fcalls
  bool SuppressW32 = false;        // -N w32
  bool IsILP32 = false;            // -M ilp32
  bool ErrataRFI = false;          // -f rfi
  bool ErrataLdfCheck = false;     // -f ldf_check
  bool PrintNopStats = false;      // -S nops
  bool PrintNopStatsToErrs = false;
  std::string IndirectBranchMode;  // -a indirect=<exit|labels>
  uint64_t GenuineSyllables = 0;
  uint64_t AddedNops = 0;

  // IAS Windows COFF dual-symbol tracking (`.proc foo` -> `.foo` code entry +
  // `foo` Plabel for global/`@function` procs, `.type ext, @function` -> direct
  // branch/call targets `.ext`).
  StringSet<> COFFFuncSyms;
  StringSet<> COFFGlobalSyms;
  StringMap<std::string> ActiveIASProcNames; // lower(Name) -> OriginalCaseName
  StringSet<> DeferredIASProcNames;

  void initIASOptions(MCAsmParser &Parser);
  bool checkIASInstructionPolicy(const MCInst &Inst, SMLoc Loc);
  bool emitDVDiagnostic(SMLoc Loc, StringRef Msg);
  bool isAutoUnwindIgnoredDirective(StringRef Dir) const;

  IA64TargetStreamer &getTargetStreamer() {
    MCTargetStreamer &TS = *getParser().getStreamer().getTargetStreamer();
    return static_cast<IA64TargetStreamer &>(TS);
  }

  SMLoc getLoc() const { return getParser().getTok().getLoc(); }
  bool isCOFF() { return getContext().getTargetTriple().isOSBinFormatCOFF(); }
  bool isELF() { return getContext().getTargetTriple().isOSBinFormatELF(); }

  std::unique_ptr<IA64Operand> defaultQPredOp() const {
    return IA64Operand::createReg(IA64::P0, SMLoc(), SMLoc());
  }

#define GET_ASSEMBLER_HEADER
#include "IA64GenAsmMatcher.inc"

  // MCTargetAsmParser overrides.
  bool parseRegister(MCRegister &Reg, SMLoc &StartLoc, SMLoc &EndLoc) override;
  ParseStatus tryParseRegister(MCRegister &Reg, SMLoc &StartLoc,
                               SMLoc &EndLoc) override;
  bool parsePrimaryExpr(const MCExpr *&Res, SMLoc &EndLoc) override;
  bool parseDataExpr(const MCExpr *&Res) override;
  ParseStatus parseDirective(AsmToken DirectiveID) override;
  bool parseInstruction(ParseInstructionInfo &Info, StringRef Name,
                        SMLoc NameLoc, OperandVector &Operands) override;
  bool matchAndEmitInstruction(SMLoc IDLoc, unsigned &Opcode,
                               OperandVector &Operands, MCStreamer &Out,
                               uint64_t &ErrorInfo,
                               bool MatchingInlineAsm) override;
  unsigned validateTargetOperandClass(const MCParsedAsmOperand &Op,
                                      unsigned Kind) override;
  bool isLabel(AsmToken &Token) override;
  bool tokenIsStartOfStatement(AsmToken::TokenKind Token) override;
  void doBeforeLabelEmit(MCSymbol *Symbol, SMLoc IDLoc) override;
  void onLabelParsed(MCSymbol *Symbol) override;
  void flushPendingInstructions(MCStreamer &Out) override;
  void onEndOfFile() override;

  // Register & expression parsing helpers.
  MCRegister matchNamedRegister(StringRef Name) const;
  ParseStatus tryParseRotatingReg(MCRegister &Reg, SMLoc &StartLoc,
                                  SMLoc &EndLoc);
  bool parseSpecOrAtPrimary(const MCExpr *&Res, SMLoc &EndLoc);
  bool parseSymbolNameWithHash(StringRef &SymName, SMLoc &EndLoc);
  bool parseOperandList(OperandVector &Operands);
  bool parseAllocOperands(OperandVector &Operands, SMLoc NameLoc);
  bool parseDataValues(StringRef DirName, OperandVector &Operands);
  bool parseRealValueBytes(unsigned ElemSize, std::string &OutBytes);
  bool parseRealValues(unsigned ElemSize, OperandVector &Operands);

  // Stop-bit (`;;`) & statement-end lexing helpers.
  bool isAtDoubleSemicolon();
  bool consumeTrailingStopAndEOL(bool &SawStop, bool StopBeforeRCurly = true);
  void consumeFollowingStandaloneStops(bool &SawStop);
  bool parseDirectiveEOL();

  // Explicit & auto bundling helpers.
  int parseTemplateName(StringRef Name, bool AlreadyConsumedDir,
                        bool &ConsumedSplit);
  MCInst makeCanonicalNop(IA64::UnitKind U) const;
  bool emitStopNopBundle(SMLoc Loc, MCStreamer &Out);
  bool adaptGenericInstToUnit(MCInst &Inst, IA64::UnitKind SlotUnit,
                              bool AllowBHint) const;
  bool instFitsSlot(const PendingInsn &PI, IA64::UnitKind SlotUnit,
                    bool AllowBHint) const;
  bool expandAndFixupInst(MCInst &Inst, SMLoc IDLoc);
  bool emitBundle(uint8_t Template, ArrayRef<MCInst> Slots, SMLoc Loc,
                  MCStreamer &Out, unsigned GenuineCount,
                  unsigned AddedNopCount);
  bool finishExplicitBundle(SMLoc Loc, bool TrailingStop, MCStreamer &Out);
  bool pushStandaloneInsn(PendingInsn &&PI, MCStreamer &Out);
  bool packFrontOfQueue(MCStreamer &Out, bool ForceDrainAll,
                        bool TerminateGroupAtEnd);
  bool tryPackN(unsigned N, MCStreamer &Out, bool ForceEndStop);
  bool emitPendingData(StringRef DirName, OperandVector &Operands,
                       MCStreamer &Out);
  bool emitPendingReal(StringRef DirName, OperandVector &Operands,
                       MCStreamer &Out);

  // Directive handlers.
  bool parseDirectiveMode(BundleMode NewMode);
  bool parseDirectiveTemplate(StringRef DirName, SMLoc Loc);
  bool parseDirectiveRegstk();
  bool parseDirectiveRot(char Bank);
  bool parseDirectivePredRel(StringRef SubMode);
  bool parseDirectivePredSafeAcrossCalls();
  bool parseDirectiveProc();
  bool parseDirectiveEndp();
  bool parseDirectiveSymAttr(MCSymbolAttr Attr);
  bool parseDirectiveData(unsigned ElemSize, bool Unaligned);
  bool parseDirectiveReal(unsigned ElemSize, bool Unaligned);
  bool parseDirectiveXData(unsigned ElemSize, bool Unaligned, bool IsString,
                           bool NullTerm);
  bool parseDirectiveXReal(unsigned ElemSize, bool Unaligned);
  bool parseDirectiveString(bool NullTerm);
  bool parseDirectiveShortSection(StringRef Dir);
  bool parseDirectiveSectionIAS();
  bool parseDirectiveTypeIAS();
  bool parseDirectiveCommon(bool IsLocal);
  bool parseDirectiveAlias();
  bool parseDirectiveRadix();
  bool parseDirectiveSecAlias();

  // Unwind directive handlers.
  bool parseDirectivePrologue();
  bool parseDirectiveBody();
  bool parseDirectiveSave();
  bool parseDirectiveSaveReg();
  bool parseDirectiveSaveMem(bool IsPspRel);
  bool parseDirectiveSaveMask(char Kind);
  bool parseDirectiveSaveGF();
  bool parseDirectiveFframe();
  bool parseDirectiveVframe();
  bool parseDirectiveVframeMem(bool IsPspRel);
  bool parseDirectiveSpill();
  bool parseDirectiveSpillReg(bool Predicated);
  bool parseDirectiveSpillMem(bool IsPspRel, bool GenericMem, bool Predicated);
  bool parseDirectiveRestore();
  bool parseDirectiveRestoreReg(bool Predicated);
  bool parseDirectiveLabelOrCopyState(bool IsLabel);
  bool parseDirectivePersonality();
  bool parseDirectiveHandlerData();
  bool parseDirectiveUnwabi();
  bool parseDirectiveAltrp();
  bool parseUnwindRegName(std::string &RegName);
  bool parseGRNumber(unsigned &RegNum, SMLoc &Loc);
  bool parseBRNumber(unsigned &RegNum, SMLoc &Loc);
  bool parsePredNumber(unsigned &PredNum, SMLoc &Loc);

public:
  enum IA64MatchResultTy {
    Match_Dummy = FIRST_TARGET_MATCH_RESULT_TY,
#define GET_OPERAND_DIAGNOSTIC_TYPES
#include "IA64GenAsmMatcher.inc"
#undef GET_OPERAND_DIAGNOSTIC_TYPES
  };

  IA64AsmParser(const MCSubtargetInfo &STI, MCAsmParser &Parser,
                const MCInstrInfo &MII)
      : MCTargetAsmParser(STI, MII) {
    setAvailableFeatures(ComputeAvailableFeatures(STI.getFeatureBits()));
    StringRef CPU = STI.getCPU();
    Checker.setItanium1(CPU == "itanium" || CPU == "itanium1" ||
                        CPU == "merced");
    initIASOptions(Parser);
  }
};

} // end anonymous namespace

#define GET_REGISTER_MATCHER
#define GET_SUBTARGET_FEATURE_NAME
#define GET_MATCHER_IMPLEMENTATION
#define GET_MNEMONIC_SPELL_CHECKER
#include "IA64GenAsmMatcher.inc"

//===----------------------------------------------------------------------===//
// Static Lookup Helpers
//===----------------------------------------------------------------------===//

static std::optional<int64_t> lookupAtConstant(StringRef LowerName) {
  int64_t Val = StringSwitch<int64_t>(LowerName)
                    // hint immediates (SDM Vol. 3, Table 2-31)
                    .Case("pause", 0x0)
                    .Case("priority", 0x1)
                    // mux1 mbtype4 constants
                    .Case("brcst", 0x0)
                    .Case("mix", 0x8)
                    .Case("shuf", 0x9)
                    .Case("alt", 0xA)
                    .Case("rev", 0xB)
                    // fclass 9-bit bitmask constants
                    .Case("pos", 0x001)
                    .Case("neg", 0x002)
                    .Case("zero", 0x004)
                    .Case("unorm", 0x008)
                    .Case("norm", 0x010)
                    .Case("inf", 0x020)
                    .Case("snan", 0x040)
                    .Case("qnan", 0x080)
                    .Case("nat", 0x100)
                    // unwind ABI identifiers (.unwabi)
                    .Case("svr4", 0)
                    .Case("linux", 0)
                    .Case("hpux", 1)
                    .Case("nt", 2)
                    .Case("vms", 3)
                    .Case("freebsd", 9)
                    .Case("openvms", 13)
                    .Case("nsk", 14)
                    // test feature (tf) bit numbers (Intel SDM Vol. 3 Rev. 2.3)
                    .Case("clz", 32)
                    .Case("mpy", 33)
                    .Case("datahints", 34)
                    .Default(-1);
  if (Val >= 0)
    return Val;
  return std::nullopt;
}

static std::optional<int64_t> lookupPSRBitMask(StringRef LowerName) {
  int64_t Val = StringSwitch<int64_t>(LowerName)
                    .Case("psr.be", 1LL << 1)
                    .Case("psr.up", 1LL << 2)
                    .Case("psr.ac", 1LL << 3)
                    .Case("psr.mfl", 1LL << 4)
                    .Case("psr.mfh", 1LL << 5)
                    .Case("psr.ic", 1LL << 13)
                    .Case("psr.i", 1LL << 14)
                    .Case("psr.pk", 1LL << 15)
                    .Case("psr.dt", 1LL << 17)
                    .Case("psr.dfl", 1LL << 18)
                    .Case("psr.dfh", 1LL << 19)
                    .Case("psr.sp", 1LL << 20)
                    .Case("psr.pp", 1LL << 21)
                    .Case("psr.di", 1LL << 22)
                    .Case("psr.si", 1LL << 23)
                    .Default(-1);
  if (Val >= 0)
    return Val;
  return std::nullopt;
}

static IA64::Specifier lookupRelocSpecifier(StringRef LowerName) {
  return StringSwitch<IA64::Specifier>(LowerName)
      .Case("gprel", IA64::S_GPREL)
      .Case("ltoff", IA64::S_LTOFF)
      .Case("ltoffx", IA64::S_LTOFFX)
      .Case("fptr", IA64::S_FPTR)
      .Cases({"imagerel", "imgrel"}, IA64::S_IMGREL)
      .Case("secrel", IA64::S_SECREL)
      .Case("segrel", IA64::S_SEGREL)
      .Case("tprel", IA64::S_TPREL)
      .Case("dtpmod", IA64::S_DTPMOD)
      .Case("dtprel", IA64::S_DTPREL)
      .Case("pltoff", IA64::S_PLTOFF)
      .Case("iplt", IA64::S_IPLT)
      .Case("pcrel", IA64::S_PCREL)
      .Case("section", IA64::S_SECTION)
      .Case("srel", IA64::S_SREL)
      .Case("ltv", IA64::S_LTV)
      .Default(IA64::S_None);
}

static bool isDotlessDataMnemonic(StringRef LowerName, unsigned &ElemSize,
                                  bool &Unaligned, bool &IsString,
                                  bool &NullTerm) {
  Unaligned = false;
  IsString = false;
  NullTerm = false;
  if (LowerName == "string") {
    ElemSize = 1;
    IsString = true;
    return true;
  }
  if (LowerName == "stringz") {
    ElemSize = 1;
    IsString = true;
    NullTerm = true;
    return true;
  }
  StringRef Base = LowerName;
  if (Base.ends_with(".ua")) {
    Unaligned = true;
    Base = Base.drop_back(3);
  }
  if (Base == "data1") {
    ElemSize = 1;
    return true;
  }
  if (Base == "data2") {
    ElemSize = 2;
    return true;
  }
  if (Base == "data4") {
    ElemSize = 4;
    return true;
  }
  if (Base == "data8") {
    ElemSize = 8;
    return true;
  }
  if (Base == "data16") {
    ElemSize = 16;
    return true;
  }
  return false;
}

static bool isDotlessRealMnemonic(StringRef LowerName, unsigned &ElemSize,
                                  bool &Unaligned) {
  Unaligned = false;
  StringRef Base = LowerName;
  if (Base.ends_with(".ua")) {
    Unaligned = true;
    Base = Base.drop_back(3);
  }
  if (Base == "real4") {
    ElemSize = 4;
    return true;
  }
  if (Base == "real8") {
    ElemSize = 8;
    return true;
  }
  if (Base == "real10") {
    ElemSize = 10;
    return true;
  }
  if (Base == "real16") {
    ElemSize = 16;
    return true;
  }
  return false;
}

static bool isIndirectRegBank(StringRef LowerName) {
  return StringSwitch<bool>(LowerName)
      .Cases({"rr", "dbr", "ibr", "pkr", "pmc", "pmd", "msr", "cpuid", "dtr",
              "itr", "dahr"},
             true)
      .Default(false);
}

static bool isCompareMnemonicWithTwoPreds(StringRef Mnemonic) {
  return Mnemonic.starts_with("cmp.") || Mnemonic.starts_with("cmp4.") ||
         Mnemonic.starts_with("fcmp.") || Mnemonic.starts_with("fclass.") ||
         Mnemonic.starts_with("tbit.") || Mnemonic.starts_with("tnat.") ||
         Mnemonic.starts_with("tf.");
}

//===----------------------------------------------------------------------===//
// `llvm-ias` Compatibility Options & Policy Checks
//===----------------------------------------------------------------------===//

void IA64AsmParser::initIASOptions(MCAsmParser &Parser) {
  // Allow '@' inside compiler-generated identifiers (e.g., `$LN21@test_seh`).
  // Prefix `@gprel(...)`, `@imagerel(...)`, `@function` still lex as
  // AsmToken::At because AllowAtAtStartOfIdentifier remains false.
  Parser.getLexer().setAllowAtInIdentifier(true);

  StringRef AsmLang =
      Parser.getContext().getTargetOptions().getAssemblyLanguage();
  if (AsmLang != "ias" && !AsmLang.starts_with("ias:"))
    return;

  IASMode = true;
  if (!AsmLang.starts_with("ias:"))
    return;

  StringRef Flags = AsmLang.drop_front(4);
  while (!Flags.empty()) {
    auto [Tok, Rest] = Flags.split(',');
    Flags = Rest;
    if (Tok.empty())
      continue;
    if (Tok == "reject_priv")
      RejectPrivileged = true;
    else if (Tok == "strict_explicit") {
      StrictExplicitDV = true;
      Mode = BundleMode::Explicit;
    } else if (Tok == "union_imm")
      AllowUnionImm = true;
    else if (Tok == "no_rc")
      SuppressReservedCR = true;
    else if (Tok == "close_fcalls")
      CloseFCalls = true;
    else if (Tok == "no_w32")
      SuppressW32 = true;
    else if (Tok == "ilp32")
      IsILP32 = true;
    else if (Tok == "auto_unwind")
      AutoUnwindMode = true;
    else if (Tok == "vral")
      VRALMode = true;
    else if (Tok == "errata_rfi")
      ErrataRFI = true;
    else if (Tok == "errata_ldf")
      ErrataLdfCheck = true;
    else if (Tok == "stats_nops")
      PrintNopStats = true;
    else if (Tok == "stats_nops_err") {
      PrintNopStats = true;
      PrintNopStatsToErrs = true;
    } else if (Tok.starts_with("indirect="))
      IndirectBranchMode = Tok.drop_front(9).str();
  }
}

bool IA64AsmParser::checkIASInstructionPolicy(const MCInst &Inst, SMLoc Loc) {
  if (RejectPrivileged && IA64MCChecker::isPrivilegedInstruction(Inst, MII))
    return Error(Loc, "privileged instruction not allowed in '-N pi' mode");

  if (IASMode && !SuppressReservedCR &&
      (Inst.getOpcode() == IA64::MOV_TO_CR ||
       Inst.getOpcode() == IA64::MOV_FROM_CR)) {
    for (const MCOperand &MO : Inst) {
      if (MO.isReg() && MO.getReg() >= IA64::CR0 &&
          MO.getReg() <= IA64::CR127) {
        unsigned CRIdx = static_cast<unsigned>(MO.getReg() - IA64::CR0);
        if (IA64MCChecker::isReservedControlRegister(CRIdx))
          if (Warning(Loc, "access to reserved control register cr" +
                               std::to_string(CRIdx)))
            return true;
      }
    }
  }
  return false;
}

bool IA64AsmParser::emitDVDiagnostic(SMLoc Loc, StringRef Msg) {
  if (StrictExplicitDV)
    return Error(Loc, Msg);
  return Warning(Loc, Msg);
}

bool IA64AsmParser::isAutoUnwindIgnoredDirective(StringRef Dir) const {
  return StringSwitch<bool>(Dir)
      .Cases({".prologue", ".body", ".save", ".savereg", ".savesp", ".savepsp",
              ".save.g", ".save.f", ".save.b", ".save.gf"},
             true)
      .Cases({".fframe", ".vframe", ".vframepsp", ".vframesp", ".spill",
              ".spillreg", ".spillreg.p", ".spillsp", ".spillsp.p",
              ".spillpsp", ".spillpsp.p", ".spillmem", ".spillmem.p"},
             true)
      .Cases({".restore", ".restorereg", ".restorereg.p", ".label_state",
              ".copy_state", ".unwabi", ".altrp"},
             true)
      .Default(false);
}

//===----------------------------------------------------------------------===//
// Register Matching & Parsing
//===----------------------------------------------------------------------===//

MCRegister IA64AsmParser::matchNamedRegister(StringRef Name) const {
  std::string Lower = Name.lower();
  StringRef Key = Lower;

  // `.regstk` stacked register aliases: in0.., loc0.., out0..
  if (Key.starts_with("in") && Key.size() > 2) {
    unsigned Idx = 0;
    if (!Key.drop_front(2).getAsInteger(10, Idx) && Idx < RegStkIn)
      return IA64::R32 + Idx;
  } else if (Key.starts_with("loc") && Key.size() > 3) {
    unsigned Idx = 0;
    if (!Key.drop_front(3).getAsInteger(10, Idx) && Idx < RegStkLoc)
      return IA64::R32 + RegStkIn + Idx;
  } else if (Key.starts_with("out") && Key.size() > 3) {
    unsigned Idx = 0;
    if (!Key.drop_front(3).getAsInteger(10, Idx) && Idx < RegStkOut)
      return IA64::R32 + RegStkIn + RegStkLoc + Idx;
  }

  // Standard TableGen canonical register names (excluding CodeGen-only virtual
  // OUT0..OUT7 and internal UM so symbols/labels named out0..out7/um work).
  if (MCRegister Reg = MatchRegisterName(Key)) {
    if (Reg != IA64::UM && (Reg < IA64::OUT0 || Reg > IA64::OUT7))
      return Reg;
  }

  // ABI / IAS / GAS alternate register names.
  MCRegister Alt = StringSwitch<MCRegister>(Key)
                       .Case("gp", IA64::R1)
                       .Case("sp", IA64::R12)
                       .Case("tp", IA64::R13)
                       .Case("rp", IA64::B0)
                       .Case("ret0", IA64::R8)
                       .Case("ret1", IA64::R9)
                       .Case("ret2", IA64::R10)
                       .Case("ret3", IA64::R11)
                       .Cases({"farg0", "fret0"}, IA64::F8)
                       .Cases({"farg1", "fret1"}, IA64::F9)
                       .Cases({"farg2", "fret2"}, IA64::F10)
                       .Cases({"farg3", "fret3"}, IA64::F11)
                       .Cases({"farg4", "fret4"}, IA64::F12)
                       .Cases({"farg5", "fret5"}, IA64::F13)
                       .Cases({"farg6", "fret6"}, IA64::F14)
                       .Cases({"farg7", "fret7"}, IA64::F15)
                       .Default(IA64::NoRegister);
  if (Alt)
    return Alt;

  // Numeric application and control register aliases: ar0..ar127, cr0..cr127.
  if (Key.starts_with("ar") && Key.size() > 2 && Key[2] != '.') {
    unsigned Num = 0;
    if (!Key.drop_front(2).getAsInteger(10, Num) && Num <= 127)
      return IA64::AR0 + Num;
  }
  if (Key.starts_with("cr") && Key.size() > 2 && Key[2] != '.') {
    unsigned Num = 0;
    if (!Key.drop_front(2).getAsInteger(10, Num) && Num <= 127)
      return IA64::CR0 + Num;
  }

  return IA64::NoRegister;
}

ParseStatus IA64AsmParser::tryParseRotatingReg(MCRegister &Reg, SMLoc &StartLoc,
                                               SMLoc &EndLoc) {
  if (!getLexer().is(AsmToken::Identifier))
    return ParseStatus::NoMatch;
  StringRef Name = getTok().getString();

  // Check whether Name is declared in .rotr, .rotf, or .rotp.
  const RotRange *Range = nullptr;
  MCRegister BaseReg = IA64::NoRegister;
  auto ItGR = RotGRs.find(Name);
  if (ItGR != RotGRs.end()) {
    Range = &ItGR->second;
    BaseReg = IA64::R32;
  } else {
    auto ItFR = RotFRs.find(Name);
    if (ItFR != RotFRs.end()) {
      Range = &ItFR->second;
      BaseReg = IA64::F32;
    } else {
      auto ItPR = RotPRs.find(Name);
      if (ItPR != RotPRs.end()) {
        Range = &ItPR->second;
        BaseReg = IA64::P16;
      }
    }
  }
  if (!Range)
    return ParseStatus::NoMatch;

  // Must be followed by `[index]` or `#[index]`.
  bool HasHash = false;
  if (getLexer().peekTok().is(AsmToken::LBrac)) {
    HasHash = false;
  } else if (getLexer().peekTok().is(AsmToken::Hash)) {
    AsmToken Peek[2];
    if (getLexer().peekTokens(Peek, /*ShouldSkipSpace=*/true) >= 2 &&
        Peek[1].is(AsmToken::LBrac))
      HasHash = true;
    else
      return ParseStatus::NoMatch;
  } else {
    return ParseStatus::NoMatch;
  }

  StartLoc = getLoc();
  getParser().Lex(); // Eat name.
  if (HasHash)
    getParser().Lex(); // Eat '#'.
  getParser().Lex();   // Eat '['.

  int64_t Index = 0;
  SMLoc IdxLoc = getLoc();
  if (getParser().parseAbsoluteExpression(Index))
    return ParseStatus::Failure;
  if (Index < 0 || static_cast<unsigned>(Index) >= Range->Count) {
    Error(IdxLoc, "rotating register index out of range");
    return ParseStatus::Failure;
  }
  if (!getLexer().is(AsmToken::RBrac)) {
    Error(getLoc(), "expected ']' after rotating register index");
    return ParseStatus::Failure;
  }
  EndLoc = getTok().getEndLoc();
  getParser().Lex(); // Eat ']'.

  Reg = BaseReg + Range->BaseOffset + static_cast<unsigned>(Index);
  return ParseStatus::Success;
}

ParseStatus IA64AsmParser::tryParseRegister(MCRegister &Reg, SMLoc &StartLoc,
                                            SMLoc &EndLoc) {
  if (!getLexer().is(AsmToken::Identifier))
    return ParseStatus::NoMatch;

  // Try rotating register array syntax `name[idx]` / `name#[idx]` first.
  ParseStatus RotRes = tryParseRotatingReg(Reg, StartLoc, EndLoc);
  if (!RotRes.isNoMatch())
    return RotRes;

  // Trailing `#` forces symbol interpretation (IAS/GAS symbol disambiguation,
  // e.g. `r1#` is symbol `r1`, never register `r1`).
  if (getLexer().peekTok().is(AsmToken::Hash))
    return ParseStatus::NoMatch;

  StartLoc = getLoc();
  MCRegister Matched = matchNamedRegister(getTok().getString());
  if (!Matched)
    return ParseStatus::NoMatch;

  EndLoc = getTok().getEndLoc();
  getParser().Lex();
  Reg = Matched;
  return ParseStatus::Success;
}

bool IA64AsmParser::parseRegister(MCRegister &Reg, SMLoc &StartLoc,
                                  SMLoc &EndLoc) {
  if (!tryParseRegister(Reg, StartLoc, EndLoc).isSuccess())
    return Error(getLoc(), "expected IA-64 register");
  return false;
}

//===----------------------------------------------------------------------===//
// Expression & `@` Relocation Operator Parsing
//===----------------------------------------------------------------------===//

bool IA64AsmParser::parseSpecOrAtPrimary(const MCExpr *&Res, SMLoc &EndLoc) {
  SMLoc AtLoc = getLoc();
  getParser().Lex(); // Eat '@'.

  if (!getLexer().is(AsmToken::Identifier))
    return Error(getLoc(), "expected identifier after '@'");
  StringRef OpName = getTok().getString();
  std::string Lower = OpName.lower();
  SMLoc OpEnd = getTok().getEndLoc();
  getParser().Lex(); // Eat operator/constant name.

  // Parenthesized `@slotcount(sym1, sym2)` / `@slotcount(expr)` or `@reloc(expr)`.
  if (getLexer().is(AsmToken::LParen)) {
    if (Lower == "slotcount") {
      getParser().Lex(); // Eat '('.
      const MCExpr *First = nullptr;
      if (getParser().parseExpression(First))
        return true;
      const MCExpr *Diff = First;
      if (getLexer().is(AsmToken::Comma)) {
        getParser().Lex(); // Eat ','.
        const MCExpr *Second = nullptr;
        if (getParser().parseExpression(Second))
          return true;
        Diff = MCBinaryExpr::createSub(Second, First, getContext());
      }
      if (!getLexer().is(AsmToken::RParen))
        return Error(getLoc(), "expected ')' after '@slotcount' expression");
      EndLoc = getTok().getEndLoc();
      getParser().Lex(); // Eat ')'.

      int64_t DiffVal = 0;
      if (Diff->evaluateAsAbsolute(DiffVal)) {
        Res = MCConstantExpr::create((DiffVal / 16) * 3, getContext());
        return false;
      }
      const MCExpr *BundleCnt = MCBinaryExpr::createDiv(
          Diff, MCConstantExpr::create(16, getContext()), getContext());
      Res = MCBinaryExpr::createMul(
          BundleCnt, MCConstantExpr::create(3, getContext()), getContext());
      return false;
    }

    IA64::Specifier Spec = lookupRelocSpecifier(Lower);
    if (Spec == IA64::S_None)
      return Error(AtLoc, "unknown relocation operator '@" + OpName + "'");
    getParser().Lex(); // Eat '('.

    const MCExpr *Inner = nullptr;
    if (getParser().parseExpression(Inner))
      return true;
    if (!getLexer().is(AsmToken::RParen))
      return Error(getLoc(), "expected ')' after '@" + OpName + "' expression");
    EndLoc = getTok().getEndLoc();
    getParser().Lex(); // Eat ')'.

    // Combine nested `@ltoff(@fptr(sym))`, `@ltoff(@tprel(sym))`,
    // `@ltoff(@dtpmod(sym))`, and `@ltoff(@dtprel(sym))`.
    if (Spec == IA64::S_LTOFF) {
      if (const auto *InnerSpec = dyn_cast<MCSpecifierExpr>(Inner)) {
        switch (static_cast<IA64::Specifier>(InnerSpec->getSpecifier())) {
        case IA64::S_FPTR:
          Spec = IA64::S_LTOFF_FPTR;
          Inner = InnerSpec->getSubExpr();
          break;
        case IA64::S_TPREL:
          Spec = IA64::S_LTOFF_TPREL;
          Inner = InnerSpec->getSubExpr();
          break;
        case IA64::S_DTPMOD:
          Spec = IA64::S_LTOFF_DTPMOD;
          Inner = InnerSpec->getSubExpr();
          break;
        case IA64::S_DTPREL:
          Spec = IA64::S_LTOFF_DTPREL;
          Inner = InnerSpec->getSubExpr();
          break;
        default:
          return Error(AtLoc, "invalid nested relocation inside '@ltoff'");
        }
      }
    }

    Res = MCSpecifierExpr::create(Inner, Spec, getContext(), AtLoc);
    return false;
  }

  // Non-parenthesized `@constant` (e.g., `@pause`, `@brcst`, `@pos`, `@nat`).
  if (auto Val = lookupAtConstant(Lower)) {
    Res = MCConstantExpr::create(*Val, getContext());
    EndLoc = OpEnd;
    return false;
  }

  return Error(AtLoc, "unknown '@' operator or constant '@" + OpName + "'");
}

bool IA64AsmParser::parsePrimaryExpr(const MCExpr *&Res, SMLoc &EndLoc) {
  // Handle unary operators directly so `-@gprel(sym)`, `~@pos`, `~psr.ic`,
  // `-r1#`, etc. recurse into IA64AsmParser::parsePrimaryExpr rather than
  // generic AsmParser::parsePrimaryExpr.
  switch (getLexer().getKind()) {
  case AsmToken::Minus:
  case AsmToken::Plus:
  case AsmToken::Tilde:
  case AsmToken::Exclaim: {
    SMLoc OpLoc = getLoc();
    MCUnaryExpr::Opcode Op;
    switch (getLexer().getKind()) {
    case AsmToken::Minus:
      Op = MCUnaryExpr::Minus;
      break;
    case AsmToken::Plus:
      Op = MCUnaryExpr::Plus;
      break;
    case AsmToken::Tilde:
      Op = MCUnaryExpr::Not;
      break;
    case AsmToken::Exclaim:
      Op = MCUnaryExpr::LNot;
      break;
    default:
      llvm_unreachable("unexpected unary operator");
    }
    getParser().Lex();
    const MCExpr *Sub = nullptr;
    if (parsePrimaryExpr(Sub, EndLoc))
      return true;
    Res = MCUnaryExpr::create(Op, Sub, getContext(), OpLoc);
    return false;
  }
  default:
    break;
  }

  // Handle `@op(expr)` and `@const` anywhere in expressions.
  if (getLexer().is(AsmToken::At))
    return parseSpecOrAtPrimary(Res, EndLoc);

  // Handle `$`-prefixed MSVC/IAS symbols (`$T80372#`, `$LN21@test_seh#`)
  // directly even when MCAsmInfo::AllowDollarAtStartOfIdentifier is false.
  if (getLexer().is(AsmToken::Dollar)) {
    AsmToken CurDollar = getTok();
    AsmToken Next = getLexer().peekTok(/*ShouldSkipSpace=*/false);
    if ((Next.is(AsmToken::Identifier) || Next.is(AsmToken::Integer)) &&
        CurDollar.getEndLoc().getPointer() == Next.getLoc().getPointer()) {
      SMLoc DollarLoc = CurDollar.getLoc();
      getParser().Lex(); // Eat '$'.
      std::string FullName = ("$" + getTok().getString()).str();
      EndLoc = getTok().getEndLoc();
      getParser().Lex(); // Eat identifier/number suffix.
      bool HasHash = false;
      if (getLexer().is(AsmToken::Hash)) {
        HasHash = true;
        EndLoc = getTok().getEndLoc();
        getParser().Lex(); // Eat '#'.
      }
      // Split known Windows COFF `@Specifier` suffixes (e.g., `$Ltmp4@IMGREL`),
      // using rsplit so internal `@` characters inside labels are preserved.
      // Preserve literal symbol names when explicitly disambiguated with `#`.
      uint16_t Spec = 0;
      StringRef NameRef(FullName);
      if (!HasHash) {
        if (auto [Base, Suffix] = NameRef.rsplit('@'); !Suffix.empty()) {
          if (auto SpecOpt =
                  getContext().getAsmInfo().getSpecifierForName(Suffix)) {
            NameRef = Base;
            Spec = static_cast<uint16_t>(*SpecOpt);
          }
        }
      }
      auto AliasIt = SymbolAliases.find(NameRef);
      StringRef FinalName =
          (AliasIt != SymbolAliases.end()) ? StringRef(AliasIt->second)
                                           : NameRef;
      MCSymbol *Sym = getContext().getOrCreateSymbol(FinalName);
      if (Spec == 0 && Sym->isVariable()) {
        Res = Sym->getVariableValue();
        return false;
      }
      Res = MCSymbolRefExpr::create(Sym, Spec, getContext(), DollarLoc);
      return false;
    }
  }

  if (getLexer().is(AsmToken::Identifier)) {
    StringRef Ident = getTok().getString();
    SMLoc IdentLoc = getLoc();

    // Trailing `#` symbol disambiguation (`sym#`, `r1#`), or identifiers
    // containing `@` (e.g., `foo@bar` or C++ mangled `?foo@@YAXXZ@IMGREL`).
    // Use rsplit('@') so internal `@` characters in mangled names are preserved
    // while trailing known MCAsmInfo specifiers (e.g., `@IMGREL`) are parsed.
    bool HasHash = getLexer().peekTok().is(AsmToken::Hash);
    if (HasHash || Ident.contains('@')) {
      uint16_t Spec = 0;
      StringRef NameRef = Ident;
      if (!HasHash) {
        if (auto [Base, Suffix] = Ident.rsplit('@'); !Suffix.empty()) {
          if (auto SpecOpt =
                  getContext().getAsmInfo().getSpecifierForName(Suffix)) {
            NameRef = Base;
            Spec = static_cast<uint16_t>(*SpecOpt);
          }
        }
      }
      EndLoc = getTok().getEndLoc();
      getParser().Lex(); // Eat identifier.
      if (getLexer().is(AsmToken::Hash)) {
        EndLoc = getTok().getEndLoc();
        getParser().Lex(); // Eat '#'.
      }
      auto It = SymbolAliases.find(NameRef);
      StringRef FinalName = (It != SymbolAliases.end()) ? StringRef(It->second)
                                                        : NameRef;
      MCSymbol *Sym = getContext().getOrCreateSymbol(FinalName);
      if (Spec == 0 && Sym->isVariable()) {
        Res = Sym->getVariableValue();
        return false;
      }
      Res = MCSymbolRefExpr::create(Sym, Spec, getContext(), IdentLoc);
      return false;
    }

    // Symbolic PSR bitmask constants (`psr.ic`, `psr.i`, `psr.be`, etc.).
    if (auto MaskVal = lookupPSRBitMask(Ident.lower())) {
      EndLoc = getTok().getEndLoc();
      getParser().Lex();
      Res = MCConstantExpr::create(*MaskVal, getContext());
      return false;
    }

    // `.alias` symbol substitution.
    auto AliasIt = SymbolAliases.find(Ident);
    if (AliasIt != SymbolAliases.end()) {
      EndLoc = getTok().getEndLoc();
      getParser().Lex();
      MCSymbol *Sym = getContext().getOrCreateSymbol(AliasIt->second);
      Res = MCSymbolRefExpr::create(Sym, getContext(), IdentLoc);
      return false;
    }
  }

  return getParser().parsePrimaryExpr(Res, EndLoc, nullptr);
}

bool IA64AsmParser::parseDataExpr(const MCExpr *&Res) {
  SMLoc EndLoc;
  return getParser().parseExpression(Res, EndLoc);
}

bool IA64AsmParser::parseSymbolNameWithHash(StringRef &SymName, SMLoc &EndLoc) {
  if (getLexer().is(AsmToken::Dollar)) {
    AsmToken CurDollar = getTok();
    AsmToken Next = getLexer().peekTok(/*ShouldSkipSpace=*/false);
    if ((Next.is(AsmToken::Identifier) || Next.is(AsmToken::Integer)) &&
        CurDollar.getEndLoc().getPointer() == Next.getLoc().getPointer()) {
      getParser().Lex(); // Eat '$'.
      std::string Full = ("$" + getTok().getString()).str();
      EndLoc = getTok().getEndLoc();
      getParser().Lex();
      SymName = getContext().allocateString(Full);
    } else if (getParser().parseIdentifier(SymName)) {
      return true;
    }
  } else if (getParser().parseIdentifier(SymName)) {
    return true;
  }
  EndLoc = getLoc();
  if (getLexer().is(AsmToken::Hash)) {
    EndLoc = getTok().getEndLoc();
    getParser().Lex();
  }
  auto It = SymbolAliases.find(SymName);
  if (It != SymbolAliases.end())
    SymName = It->second;
  return false;
}

//===----------------------------------------------------------------------===//
// Statement Boundary, Label & `;;` Stop-Bit Handling
//===----------------------------------------------------------------------===//

bool IA64AsmParser::isLabel(AsmToken &Token) {
  if (Token.is(AsmToken::LCurly) || Token.is(AsmToken::RCurly) ||
      Token.is(AsmToken::LParen) || Token.is(AsmToken::Dollar) ||
      Token.is(AsmToken::LBrac))
    return false;
  if (IASMode && isCOFF() && Token.is(AsmToken::Identifier) &&
      ActiveIASProcNames.contains(Token.getString().lower()))
    return false;
  return true;
}

bool IA64AsmParser::tokenIsStartOfStatement(AsmToken::TokenKind Token) {
  return Token == AsmToken::LCurly || Token == AsmToken::RCurly ||
         Token == AsmToken::LParen || Token == AsmToken::Dollar ||
         Token == AsmToken::LBrac;
}

bool IA64AsmParser::isAtDoubleSemicolon() {
  if (!getLexer().is(AsmToken::EndOfStatement))
    return false;
  const AsmToken &Cur = getTok();
  if (Cur.getString() != ";")
    return false;
  AsmToken Next = getLexer().peekTok(/*ShouldSkipSpace=*/false);
  return Next.is(AsmToken::EndOfStatement) && Next.getString() == ";" &&
         Cur.getEndLoc().getPointer() == Next.getLoc().getPointer();
}

void IA64AsmParser::consumeFollowingStandaloneStops(bool &SawStop) {
  // Skip intervening blank/comment EndOfStatement tokens (at any line count)
  // so standalone `;;` lines are always caught before AsmParser's statement
  // loop discards them.
  while (true) {
    if (isAtDoubleSemicolon()) {
      getParser().Lex(); // First ';'
      getParser().Lex(); // Second ';'
      SawStop = true;
      continue;
    }
    if (getLexer().is(AsmToken::EndOfStatement) && getTok().getString() != ";") {
      getParser().Lex();
      continue;
    }
    break;
  }
}

bool IA64AsmParser::consumeTrailingStopAndEOL(bool &SawStop,
                                              bool StopBeforeRCurly) {
  SawStop = false;

  if (StopBeforeRCurly && getLexer().is(AsmToken::RCurly))
    return false;

  if (!StopBeforeRCurly && getLexer().is(AsmToken::LCurly))
    return false;

  if (getLexer().is(AsmToken::Eof))
    return false;

  // Inline `;;` immediately after the instruction/token.
  if (isAtDoubleSemicolon()) {
    getParser().Lex(); // First ';'
    getParser().Lex(); // Second ';'
    SawStop = true;
    consumeFollowingStandaloneStops(SawStop);
    return false;
  }

  // Single `;` statement separator (e.g., `add r1=r2,r3 ; add r4=r5,r6` or
  // `add r1=r2,r3 ; ;;`).
  if (getLexer().is(AsmToken::EndOfStatement) && getTok().getString() == ";") {
    getParser().Lex();
    consumeFollowingStandaloneStops(SawStop);
    return false;
  }

  // Normal end-of-line (or comment).
  if (getLexer().is(AsmToken::EndOfStatement)) {
    getParser().Lex();
    consumeFollowingStandaloneStops(SawStop);
    return false;
  }

  return Error(getLoc(), "unexpected token at end of instruction");
}

bool IA64AsmParser::parseDirectiveEOL() {
  if (!getLexer().is(AsmToken::Eof)) {
    if (getParser().parseEOL())
      return true;
  }
  bool SawStop = false;
  consumeFollowingStandaloneStops(SawStop);
  if (SawStop) {
    if (InExplicitBundle && !ExplicitSlots.empty()) {
      ExplicitSlots.back().StopAfter = true;
    } else if (!InExplicitBundle && !PendingQueue.empty()) {
      PendingQueue.back().StopAfter = true;
    } else if (!InExplicitBundle && Checker.hasInstructionsInGroup()) {
      if (emitStopNopBundle(getLoc(), getParser().getStreamer()))
        return true;
    }
    Checker.resetGroup();
  }
  return false;
}

void IA64AsmParser::doBeforeLabelEmit(MCSymbol *Symbol, SMLoc IDLoc) {
  // Labels must appear at a 16-byte bundle boundary outside explicit bundles
  // (or at slot 0 before any instructions inside `{ ... }`). In IAS mode,
  // compiler-emitted debug/EH labels inside `{ ... }` are tolerated and placed
  // at the enclosing bundle boundary.
  if (InExplicitBundle && !ExplicitSlots.empty()) {
    if (!IASMode)
      Error(IDLoc, "label cannot appear mid-bundle inside '{ ... }'");
    return;
  }
  if (!InExplicitBundle) {
    bool IsDebugTempLabel =
        Symbol && (Symbol->getName().starts_with(".Ltmp") ||
                   Symbol->getName().starts_with(".Ldebug") ||
                   Symbol->getName().starts_with("$Ltmp") ||
                   Symbol->getName().starts_with("$Ldebug"));
    if (!IsDebugTempLabel) {
      packFrontOfQueue(getParser().getStreamer(), /*ForceDrainAll=*/true,
                       /*TerminateGroupAtEnd=*/true);
      Checker.resetAll();
    }
  }
}

void IA64AsmParser::onLabelParsed(MCSymbol *Symbol) {
  if (getLexer().is(AsmToken::Colon)) {
    getParser().Lex(); // Eat second ':' of `label::` global label.
    getParser().getStreamer().emitSymbolAttribute(Symbol, MCSA_Global);
  }
  bool SawStop = false;
  consumeFollowingStandaloneStops(SawStop);
  if (SawStop) {
    if (InExplicitBundle && !ExplicitSlots.empty()) {
      ExplicitSlots.back().StopAfter = true;
    } else if (!InExplicitBundle && !PendingQueue.empty()) {
      PendingQueue.back().StopAfter = true;
    } else if (!InExplicitBundle && Checker.hasInstructionsInGroup()) {
      emitStopNopBundle(getLoc(), getParser().getStreamer());
    }
    Checker.resetGroup();
  }
}

void IA64AsmParser::flushPendingInstructions(MCStreamer &Out) {
  // Do not prematurely close an open explicit `{ ... }` bundle on directives
  // like `.mmi` or `.save` appearing inside the bundle.
  if (InExplicitBundle)
    return;
  packFrontOfQueue(Out, /*ForceDrainAll=*/true, /*TerminateGroupAtEnd=*/false);
}

void IA64AsmParser::onEndOfFile() {
  if (InExplicitBundle) {
    Error(ExplicitBundleLoc, "unterminated explicit bundle '{'");
    InExplicitBundle = false;
    ExplicitSlots.clear();
  }
  packFrontOfQueue(getParser().getStreamer(), /*ForceDrainAll=*/true,
                   /*TerminateGroupAtEnd=*/true);
  if (PrintNopStats && !getParser().hasPendingError() &&
      !getContext().hadError()) {
    raw_ostream &OS = PrintNopStatsToErrs ? errs() : outs();
    uint64_t Total = GenuineSyllables + AddedNops;
    double Pct = Total > 0 ? (100.0 * static_cast<double>(AddedNops) /
                              static_cast<double>(Total))
                           : 0.0;
    OS << "llvm-ias added " << AddedNops << " nops to " << GenuineSyllables
       << " genuine syllables\n";
    OS << formatv("this constitutes {0:F2}% of total number of syllables\n",
                  Pct);
  }
}

//===----------------------------------------------------------------------===//
// Template Name & Canonical NOP Helpers
//===----------------------------------------------------------------------===//

int IA64AsmParser::parseTemplateName(StringRef Name, bool AlreadyConsumedDir,
                                     bool &ConsumedSplit) {
  ConsumedSplit = false;
  std::string Lower = Name.lower();

  // Handle split tokens caused by SeparatorString = ";":
  // `.mi;i` lexes as `.mi` + `;` + `i`; `.m;mi` lexes as `.m` + `;` + `mi`.
  if (Lower == ".mi" || Lower == ".m") {
    if (AlreadyConsumedDir) {
      if (getLexer().is(AsmToken::EndOfStatement) &&
          getTok().getString() == ";") {
        AsmToken Next = getLexer().peekTok(/*ShouldSkipSpace=*/false);
        if (Next.is(AsmToken::Identifier)) {
          std::string Tail = Next.getString().lower();
          if (Lower == ".mi" && Tail == "i") {
            ConsumedSplit = true;
            return 0x02; // .mi;i
          }
          if (Lower == ".m" && Tail == "mi") {
            ConsumedSplit = true;
            return 0x0A; // .m;mi
          }
        }
      }
    } else {
      AsmToken Peek[2];
      if (getLexer().peekTokens(Peek, /*ShouldSkipSpace=*/false) >= 2 &&
          Peek[0].is(AsmToken::EndOfStatement) && Peek[0].getString() == ";" &&
          Peek[1].is(AsmToken::Identifier)) {
        std::string Tail = Peek[1].getString().lower();
        if (Lower == ".mi" && Tail == "i") {
          ConsumedSplit = true;
          return 0x02; // .mi;i
        }
        if (Lower == ".m" && Tail == "mi") {
          ConsumedSplit = true;
          return 0x0A; // .m;mi
        }
      }
    }
  }

  return StringSwitch<int>(Lower)
      .Case(".mii", 0x00)
      .Case(".mi;i", 0x02)
      .Cases({".mlx", ".mli"}, 0x04)
      .Case(".mmi", 0x08)
      .Case(".m;mi", 0x0A)
      .Case(".mfi", 0x0C)
      .Case(".mmf", 0x0E)
      .Case(".mib", 0x10)
      .Case(".mbb", 0x12)
      .Case(".bbb", 0x16)
      .Case(".mmb", 0x18)
      .Case(".mfb", 0x1C)
      .Default(-1);
}

MCInst IA64AsmParser::makeCanonicalNop(IA64::UnitKind U) const {
  MCInst Nop;
  switch (U) {
  case IA64::UnitM:
  case IA64::UnitA:
  case IA64::UnitNone:
    Nop.setOpcode(IA64::NOP_M);
    break;
  case IA64::UnitI:
    Nop.setOpcode(IA64::NOP_I);
    break;
  case IA64::UnitF:
    Nop.setOpcode(IA64::NOP_F);
    break;
  case IA64::UnitB:
    Nop.setOpcode(IA64::NOP_B);
    break;
  case IA64::UnitX:
  case IA64::UnitL:
    Nop.setOpcode(IA64::NOP_X);
    break;
  }
  Nop.addOperand(MCOperand::createImm(0));
  Nop.addOperand(MCOperand::createReg(IA64::P0));
  return Nop;
}

bool IA64AsmParser::emitStopNopBundle(SMLoc Loc, MCStreamer &Out) {
  MCInst Nops[3] = {makeCanonicalNop(IA64::UnitM),
                    makeCanonicalNop(IA64::UnitM),
                    makeCanonicalNop(IA64::UnitI)};
  return emitBundle(0x09 /* .mmi + ;; */, Nops, Loc, Out, /*GenuineCount=*/0,
                    /*AddedNopCount=*/3);
}

bool IA64AsmParser::adaptGenericInstToUnit(MCInst &Inst,
                                           IA64::UnitKind SlotUnit,
                                           bool AllowBHint) const {
  unsigned Opc = Inst.getOpcode();
  switch (Opc) {
  case IA64::NOP_M:
    switch (SlotUnit) {
    case IA64::UnitM:
      return true;
    case IA64::UnitI:
      Inst.setOpcode(IA64::NOP_I);
      return true;
    case IA64::UnitF:
      Inst.setOpcode(IA64::NOP_F);
      return true;
    case IA64::UnitB:
      Inst.setOpcode(IA64::NOP_B);
      return true;
    case IA64::UnitX:
      Inst.setOpcode(IA64::NOP_X);
      return true;
    default:
      return false;
    }
  case IA64::BREAK_M:
    switch (SlotUnit) {
    case IA64::UnitM:
      return true;
    case IA64::UnitI:
      Inst.setOpcode(IA64::BREAK_I);
      return true;
    case IA64::UnitF:
      Inst.setOpcode(IA64::BREAK_F);
      return true;
    case IA64::UnitB:
      Inst.setOpcode(IA64::BREAK_B);
      return true;
    case IA64::UnitX:
      Inst.setOpcode(IA64::BREAK_X);
      return true;
    default:
      return false;
    }
  case IA64::HINT_M:
    switch (SlotUnit) {
    case IA64::UnitM:
      return true;
    case IA64::UnitI:
      Inst.setOpcode(IA64::HINT_I);
      return true;
    case IA64::UnitF:
      Inst.setOpcode(IA64::HINT_F);
      return true;
    case IA64::UnitB:
      if (!AllowBHint)
        return false;
      Inst.setOpcode(IA64::HINT_B);
      return true;
    case IA64::UnitX:
      Inst.setOpcode(IA64::HINT_X);
      return true;
    default:
      return false;
    }
  case IA64::CHK_S_M:
    if (SlotUnit == IA64::UnitM)
      return true;
    if (SlotUnit == IA64::UnitI) {
      Inst.setOpcode(IA64::CHK_S_I);
      return true;
    }
    return false;
  case IA64::MOV_FROM_AR_M:
    if (SlotUnit == IA64::UnitM)
      return true;
    if (SlotUnit == IA64::UnitI) {
      Inst.setOpcode(IA64::MOV_FROM_AR_I);
      return true;
    }
    return false;
  case IA64::MOV_TO_AR_M:
    if (SlotUnit == IA64::UnitM)
      return true;
    if (SlotUnit == IA64::UnitI) {
      Inst.setOpcode(IA64::MOV_TO_AR_I);
      return true;
    }
    return false;
  case IA64::MOV_IMM_TO_AR_M:
    if (SlotUnit == IA64::UnitM)
      return true;
    if (SlotUnit == IA64::UnitI) {
      Inst.setOpcode(IA64::MOV_IMM_TO_AR_I);
      return true;
    }
    return false;
  default:
    return false;
  }
}

bool IA64AsmParser::instFitsSlot(const PendingInsn &PI, IA64::UnitKind SlotUnit,
                                 bool AllowBHint) const {
  if (PI.IsGenericUnit) {
    MCInst Copy = PI.Inst;
    return adaptGenericInstToUnit(Copy, SlotUnit, AllowBHint);
  }
  const MCInstrDesc &Desc = MII.get(PI.Inst.getOpcode());
  IA64::UnitKind U = IA64::getUnitKind(Desc.TSFlags);
  if (IA64::unitFitsSlot(U, SlotUnit))
    return true;
  // SDM Vol. 3 permits nop.i / break.i / hint.i in the X slot of MLX.
  if (SlotUnit == IA64::UnitX &&
      (PI.Inst.getOpcode() == IA64::NOP_I ||
       PI.Inst.getOpcode() == IA64::BREAK_I ||
       PI.Inst.getOpcode() == IA64::HINT_I))
    return true;
  return false;
}

//===----------------------------------------------------------------------===//
// Instruction Parsing
//===----------------------------------------------------------------------===//

bool IA64AsmParser::parseAllocOperands(OperandVector &Operands, SMLoc NameLoc) {
  // Syntax:
  //   alloc r1 = ar.pfs, i, l, o, r    (standard IAS/GAS)
  //   alloc r1 = i, l, o, r            (IAS/MSVC shorthand without ar.pfs,)
  //   alloc r1 = ar.pfs, sof, sol, sor (3-arg hardware encoding round-trip)
  //
  // Defer resolving an identifier destination (e.g. `alloc loc0 = ar.pfs, i, l,
  // o, r`) until after parsing the 4-argument register stack counts so `alloc`
  // implicitly binds `in0..in(i-1)`, `loc0..loc(l-1)`, `out0..out(o-1)` for
  // both its own destination operand and subsequent instructions.
  MCRegister DstReg;
  SMLoc RegS, RegE;
  std::string DeferredDstName;
  ParseStatus RotRes = tryParseRotatingReg(DstReg, RegS, RegE);
  if (RotRes.isFailure())
    return true;
  if (RotRes.isNoMatch()) {
    if (!getLexer().is(AsmToken::Identifier) ||
        getLexer().peekTok().is(AsmToken::Hash))
      return Error(getLoc(), "expected IA-64 register");
    RegS = getLoc();
    RegE = getTok().getEndLoc();
    DeferredDstName = getTok().getString().str();
    getParser().Lex();
  }

  if (!getLexer().is(AsmToken::Equal))
    return Error(getLoc(), "expected '=' in 'alloc' instruction");
  SMLoc EqLoc = getLoc();
  getParser().Lex();

  // Optional `ar.pfs,` (always push AR64 so TableGen matches IA64::ALLOC).
  SMLoc PfsS = getLoc();
  SMLoc PfsE = PfsS;
  MCRegister MaybePfs;
  if (tryParseRegister(MaybePfs, PfsS, PfsE).isSuccess()) {
    if (MaybePfs != IA64::AR64)
      return Error(PfsS, "expected 'ar.pfs' in 'alloc' instruction");
    if (!getLexer().is(AsmToken::Comma))
      return Error(getLoc(), "expected ',' after 'ar.pfs'");
    getParser().Lex();
  }

  SmallVector<std::pair<int64_t, SMLoc>, 4> Args;
  while (true) {
    SMLoc ArgLoc = getLoc();
    int64_t Val = 0;
    if (getParser().parseAbsoluteExpression(Val))
      return true;
    Args.emplace_back(Val, ArgLoc);
    if (!getLexer().is(AsmToken::Comma))
      break;
    getParser().Lex();
  }

  int64_t Sof = 0, Sol = 0, Sor = 0;
  if (Args.size() == 4) {
    int64_t In = Args[0].first;
    int64_t Loc = Args[1].first;
    int64_t Out = Args[2].first;
    int64_t Rot = Args[3].first;
    if (In < 0 || Loc < 0 || Out < 0 || Rot < 0)
      return Error(NameLoc, "'alloc' register counts must be non-negative");
    Sof = In + Loc + Out;
    Sol = In + Loc;
    if (Sof > 96)
      return Error(NameLoc, "'alloc' total frame size (i + l + o) exceeds 96");
    if ((Rot & 7) != 0)
      return Error(Args[3].second,
                   "'alloc' rotating register count must be a multiple of 8");
    if (Rot > Sof)
      return Error(Args[3].second,
                   "'alloc' rotating register count exceeds frame size");
    Sor = Rot >> 3;
    RegStkIn = static_cast<unsigned>(In);
    RegStkLoc = static_cast<unsigned>(Loc);
    RegStkOut = static_cast<unsigned>(Out);
    RegStkRot = static_cast<unsigned>(Rot);
  } else if (Args.size() == 3) {
    Sof = Args[0].first;
    Sol = Args[1].first;
    Sor = Args[2].first;
    if (Sof < 0 || Sof > 96 || Sol < 0 || Sol > Sof || Sor < 0 || Sor > 12 ||
        Sor * 8 > Sof)
      return Error(NameLoc, "invalid 'alloc' sof/sol/sor encoding");
  } else {
    return Error(NameLoc, "expected 4 arguments (i, l, o, r) in 'alloc'");
  }

  if (!DeferredDstName.empty()) {
    DstReg = matchNamedRegister(DeferredDstName);
    if (!DstReg)
      return Error(RegS, "expected IA-64 register");
  }

  auto &Ctx = getContext();
  Operands.push_back(IA64Operand::createReg(DstReg, RegS, RegE));
  Operands.push_back(IA64Operand::createToken("=", EqLoc));
  Operands.push_back(IA64Operand::createReg(IA64::AR64, PfsS, PfsE));
  Operands.push_back(
      IA64Operand::createImm(MCConstantExpr::create(Sof, Ctx), NameLoc, NameLoc));
  Operands.push_back(
      IA64Operand::createImm(MCConstantExpr::create(Sol, Ctx), NameLoc, NameLoc));
  Operands.push_back(
      IA64Operand::createImm(MCConstantExpr::create(Sor, Ctx), NameLoc, NameLoc));
  return false;
}

bool IA64AsmParser::parseOperandList(OperandVector &Operands) {
  bool ExpectSep = false;
  bool TrailingComma = false;
  SMLoc LastCommaLoc;

  while (!getLexer().is(AsmToken::EndOfStatement) &&
         !getLexer().is(AsmToken::Eof) && !getLexer().is(AsmToken::RCurly)) {
    AsmToken::TokenKind K = getLexer().getKind();
    SMLoc Loc = getLoc();

    if (K == AsmToken::Comma) {
      if (!ExpectSep)
        return Error(Loc, "unexpected ',' in operand list");
      ExpectSep = false;
      TrailingComma = true;
      LastCommaLoc = Loc;
      getParser().Lex();
      continue;
    }
    TrailingComma = false;

    if (K == AsmToken::Equal) {
      Operands.push_back(IA64Operand::createToken("=", Loc));
      ExpectSep = false;
      getParser().Lex();
      continue;
    }
    if (K == AsmToken::LBrac) {
      if (ExpectSep)
        return Error(Loc, "expected ',' before '['");
      Operands.push_back(IA64Operand::createToken("[", Loc));
      ExpectSep = false;
      getParser().Lex();
      continue;
    }
    if (K == AsmToken::RBrac) {
      Operands.push_back(IA64Operand::createToken("]", Loc));
      ExpectSep = true;
      getParser().Lex();
      continue;
    }

    if (ExpectSep)
      return Error(Loc, "expected ',' between operands");

    // Try register first (tryParseRegister handles rotating regs and rejects `ident#`).
    MCRegister Reg;
    SMLoc RegS, RegE;
    ParseStatus RegRes = tryParseRegister(Reg, RegS, RegE);
    if (RegRes.isFailure())
      return true;
    if (RegRes.isSuccess()) {
      Operands.push_back(IA64Operand::createReg(Reg, RegS, RegE));
      ExpectSep = true;
      continue;
    }

    // Indirect register bank indexing (`cpuid[r3]`, `rr[r3]`, `dbr[r3]`,
    // `ibr[r3]`, `pkr[r3]`, `pmc[r3]`, `pmd[r3]`, `msr[r3]`, `dtr[r3]`,
    // `itr[r3]`, `dahr[r3]`).
    if (K == AsmToken::Identifier && getLexer().peekTok().is(AsmToken::LBrac)) {
      std::string LowerBank = getTok().getString().lower();
      if (isIndirectRegBank(LowerBank)) {
        Operands.push_back(IA64Operand::createToken(LowerBank, Loc));
        getParser().Lex(); // Eat bank name; next iteration consumes '['.
        ExpectSep = false;
        continue;
      }
    }

    // Otherwise parse an expression (handles @reloc(...), @const, sym#, imm).
    const MCExpr *Expr = nullptr;
    SMLoc ExprEnd;
    if (getParser().parseExpression(Expr, ExprEnd))
      return true;
    Operands.push_back(
        IA64Operand::createImm(Expr, Loc, ExprEnd, AllowUnionImm));
    ExpectSep = true;
  }

  if (TrailingComma)
    return Error(LastCommaLoc, "trailing ',' in operand list");
  return false;
}

bool IA64AsmParser::parseDataValues(StringRef DirName,
                                    OperandVector &Operands) {
  bool IsStr = (DirName == "string" || DirName == "stringz");
  while (true) {
    SMLoc Loc = getLoc();
    if (IsStr) {
      if (!getLexer().is(AsmToken::String))
        return Error(Loc, "expected string literal");
      std::string Data;
      if (getParser().parseEscapedString(Data))
        return true;
      Operands.push_back(IA64Operand::createToken(Data, Loc));
    } else {
      const MCExpr *Expr = nullptr;
      SMLoc EndLoc;
      if (getParser().parseExpression(Expr, EndLoc))
        return true;
      Operands.push_back(IA64Operand::createImm(Expr, Loc, EndLoc));
    }
    if (!getLexer().is(AsmToken::Comma))
      break;
    getParser().Lex();
  }
  return false;
}

bool IA64AsmParser::parseRealValueBytes(unsigned ElemSize,
                                        std::string &OutBytes) {
  const fltSemantics &Sem =
      (ElemSize == 4)
          ? APFloat::IEEEsingle()
          : ((ElemSize == 8) ? APFloat::IEEEdouble()
                             : APFloat::x87DoubleExtended());
  APFloat Val(Sem);

  // Peek ahead before consuming leading '+'/'-' so compound integer
  // expressions such as `real4 -1 - 2` or `real4 -1 + 2` are delegated intact
  // to parseAbsoluteExpression without inverting operator precedence.
  auto isSpecialFPIdent = [](const AsmToken &T) {
    return T.is(AsmToken::Identifier) &&
           (T.getString().equals_insensitive("inf") ||
            T.getString().equals_insensitive("infinity") ||
            T.getString().equals_insensitive("nan") ||
            T.getString().equals_insensitive("qnan") ||
            T.getString().equals_insensitive("snan"));
  };

  bool Neg = false;
  bool DirectFP = false;
  bool DirectNegZero = false;
  SMLoc ValLoc = getLoc();

  if (getLexer().is(AsmToken::Minus) || getLexer().is(AsmToken::Plus)) {
    AsmToken Peek[2];
    size_t Cnt = getLexer().peekTokens(Peek, /*ShouldSkipSpace=*/true);
    if (Cnt >= 1 && (Peek[0].is(AsmToken::Real) || isSpecialFPIdent(Peek[0]))) {
      Neg = getLexer().is(AsmToken::Minus);
      getParser().Lex();
      DirectFP = true;
    } else if (Cnt >= 1 && Peek[0].is(AsmToken::Integer) &&
               Peek[0].getIntVal() == 0 &&
               (Cnt < 2 || Peek[1].is(AsmToken::Comma) ||
                Peek[1].is(AsmToken::EndOfStatement) ||
                Peek[1].is(AsmToken::Eof) || Peek[1].is(AsmToken::RCurly))) {
      Neg = getLexer().is(AsmToken::Minus);
      getParser().Lex(); // Eat sign.
      getParser().Lex(); // Eat '0'.
      DirectNegZero = true;
    }
  } else if (getLexer().is(AsmToken::Real) || isSpecialFPIdent(getTok())) {
    DirectFP = true;
  }

  if (DirectNegZero) {
    Val = APFloat::getZero(Sem, Neg);
  } else if (DirectFP && getLexer().is(AsmToken::Real)) {
    std::string Str = (Neg ? "-" : "") + getTok().getString().str();
    getParser().Lex();
    Expected<APFloat::opStatus> StatusOrErr =
        Val.convertFromString(Str, APFloat::rmNearestTiesToEven);
    if (!StatusOrErr) {
      consumeError(StatusOrErr.takeError());
      return Error(ValLoc, "invalid floating-point literal '" + Str + "'");
    }
  } else if (DirectFP && isSpecialFPIdent(getTok())) {
    std::string Lower = getTok().getString().lower();
    getParser().Lex();
    if (Lower == "inf" || Lower == "infinity")
      Val = APFloat::getInf(Sem, Neg);
    else if (Lower == "snan")
      Val = APFloat::getSNaN(Sem, Neg);
    else
      Val = APFloat::getQNaN(Sem, Neg);
  } else {
    int64_t IntVal = 0;
    if (getParser().parseAbsoluteExpression(IntVal))
      return true;
    Val.convertFromAPInt(APInt(64, static_cast<uint64_t>(IntVal), true),
                         /*IsSigned=*/true, APFloat::rmNearestTiesToEven);
  }

  APInt Bits = Val.bitcastToAPInt();
  unsigned RawBytes = (ElemSize == 16) ? 10U : ElemSize;
  OutBytes.clear();
  OutBytes.reserve(ElemSize);
  for (unsigned b = 0; b < RawBytes; ++b) {
    unsigned BitOff = IsBigEndianData ? ((RawBytes - 1 - b) * 8) : (b * 8);
    OutBytes.push_back(
        static_cast<char>(Bits.extractBitsAsZExtValue(8, BitOff)));
  }
  // Intel IAS real16 stores an 80-bit extended FP value followed by 6 zero
  // padding bytes.
  for (unsigned p = RawBytes; p < ElemSize; ++p)
    OutBytes.push_back('\0');
  return false;
}

bool IA64AsmParser::parseRealValues(unsigned ElemSize,
                                    OperandVector &Operands) {
  while (true) {
    SMLoc Loc = getLoc();
    std::string Bytes;
    if (parseRealValueBytes(ElemSize, Bytes))
      return true;
    Operands.push_back(IA64Operand::createToken(Bytes, Loc));
    if (!getLexer().is(AsmToken::Comma))
      break;
    getParser().Lex();
  }
  return false;
}

bool IA64AsmParser::parseInstruction(ParseInstructionInfo &Info, StringRef Name,
                                     SMLoc NameLoc, OperandVector &Operands) {
  ParsedQP = IA64::NoRegister;
  ParsedQPLoc = SMLoc();
  ParsedHasTrailingStop = false;
  ParsedIsGenericUnit = false;
  ParsedWasUnqualifiedMov = false;

  // 1. Explicit bundle opening `{ [ .tpl ]`.
  if (Name == "{") {
    Operands.push_back(IA64Operand::createToken("{", NameLoc));
    if (getLexer().is(AsmToken::Identifier) &&
        getTok().getString().starts_with(".")) {
      StringRef TplTok = getTok().getString();
      SMLoc TplLoc = getLoc();
      bool ConsumedSplit = false;
      int Tpl = parseTemplateName(TplTok, /*AlreadyConsumedDir=*/false,
                                  ConsumedSplit);
      if (Tpl >= 0) {
        getParser().Lex(); // Eat template token (e.g. `.mmi` or `.mi`)
        if (ConsumedSplit) {
          getParser().Lex(); // Eat ';'
          getParser().Lex(); // Eat 'i' or 'mi'
        }
        Operands.push_back(IA64Operand::createImm(
            MCConstantExpr::create(Tpl, getContext()), TplLoc, TplLoc));
      }
    }
    // Consume optional newline/semicolon after `{ .tpl`, leaving same-line
    // instructions intact.
    if (getLexer().is(AsmToken::EndOfStatement)) {
      if (isAtDoubleSemicolon()) {
        getParser().Lex();
        getParser().Lex();
        ParsedHasTrailingStop = true;
      } else {
        getParser().Lex();
      }
      consumeFollowingStandaloneStops(ParsedHasTrailingStop);
    }
    return false;
  }

  // 2. Explicit bundle closing `} [ ;; ]`.
  if (Name == "}") {
    Operands.push_back(IA64Operand::createToken("}", NameLoc));
    return consumeTrailingStopAndEOL(ParsedHasTrailingStop,
                                     /*StopBeforeRCurly=*/false);
  }

  // 2t. Instruction tag label `[tag:]` (IAS/GAS syntax).
  if (Name == "[") {
    StringRef TagName;
    SMLoc TagEnd;
    if (parseSymbolNameWithHash(TagName, TagEnd))
      return true;
    if (!getLexer().is(AsmToken::Colon))
      return Error(getLoc(), "expected ':' in instruction tag '[tag:]'");
    getParser().Lex(); // Eat ':'.
    if (!getLexer().is(AsmToken::RBrac))
      return Error(getLoc(), "expected ']' after instruction tag");
    getParser().Lex(); // Eat ']'.

    MCSymbol *TagSym = getContext().getOrCreateSymbol(TagName);
    if (!InExplicitBundle)
      packFrontOfQueue(getParser().getStreamer(), /*ForceDrainAll=*/true,
                       /*TerminateGroupAtEnd=*/false);
    getParser().getStreamer().emitLabel(TagSym, NameLoc);
    bool AtEOL = getLexer().is(AsmToken::EndOfStatement) ||
                 getLexer().is(AsmToken::Eof) ||
                 getLexer().is(AsmToken::RCurly);
    onLabelParsed(TagSym);

    if (AtEOL || getLexer().is(AsmToken::EndOfStatement) ||
        getLexer().is(AsmToken::Eof) || getLexer().is(AsmToken::RCurly)) {
      Operands.push_back(IA64Operand::createToken("__ia64_noop", NameLoc));
      return false;
    }
    SMLoc NextLoc = getLoc();
    StringRef NextName = getTok().getString();
    getParser().Lex();
    return parseInstruction(Info, NextName, NextLoc, Operands);
  }

  // 2$. `$`-prefixed label (`$T80374: data4 ...`, `$LN21@test_seh:`) or
  //     assignment (`$var = expr`). Require adjacency between `$` and suffix
  //     so `$ foo:` with whitespace is never merged into `$foo:`.
  if (Name == "$" &&
      (getLexer().is(AsmToken::Identifier) ||
       getLexer().is(AsmToken::Integer)) &&
      NameLoc.getPointer() + 1 == getLoc().getPointer()) {
    std::string FullName = ("$" + getTok().getString()).str();
    getParser().Lex(); // Eat suffix.
    if (getLexer().is(AsmToken::Hash))
      getParser().Lex(); // Eat optional '#'.
    if (getLexer().is(AsmToken::Equal)) {
      getParser().Lex(); // Eat '='.
      const MCExpr *Val = nullptr;
      if (getParser().parseExpression(Val))
        return true;
      bool SawStop = false;
      if (consumeTrailingStopAndEOL(SawStop, /*StopBeforeRCurly=*/true))
        return true;
      if (SawStop)
        Checker.resetGroup();
      MCSymbol *Sym = getContext().getOrCreateSymbol(FullName);
      getParser().getStreamer().emitAssignment(Sym, Val);
      Operands.push_back(IA64Operand::createToken("__ia64_noop", NameLoc));
      return false;
    }
    if (!getLexer().is(AsmToken::Colon))
      return Error(NameLoc, "unexpected '$' symbol at start of statement");
    getParser().Lex(); // Eat ':'.
    bool IsGlobalLabel = false;
    if (getLexer().is(AsmToken::Colon)) {
      getParser().Lex(); // Eat second ':' of `$foo::`.
      IsGlobalLabel = true;
    }

    auto AliasIt = SymbolAliases.find(FullName);
    StringRef FinalLabel =
        (AliasIt != SymbolAliases.end()) ? StringRef(AliasIt->second)
                                         : StringRef(FullName);
    MCSymbol *Sym = getContext().getOrCreateSymbol(FinalLabel);
    doBeforeLabelEmit(Sym, NameLoc);
    getParser().getStreamer().emitLabel(Sym, NameLoc);
    if (IsGlobalLabel)
      getParser().getStreamer().emitSymbolAttribute(Sym, MCSA_Global);
    bool AtEOL = getLexer().is(AsmToken::EndOfStatement) ||
                 getLexer().is(AsmToken::Eof) ||
                 getLexer().is(AsmToken::RCurly);
    onLabelParsed(Sym);

    if (AtEOL || getLexer().is(AsmToken::EndOfStatement) ||
        getLexer().is(AsmToken::Eof) || getLexer().is(AsmToken::RCurly)) {
      Operands.push_back(IA64Operand::createToken("__ia64_noop", NameLoc));
      return false;
    }

    SMLoc NextLoc = getLoc();
    StringRef NextName = getTok().getString();
    getParser().Lex();
    return parseInstruction(Info, NextName, NextLoc, Operands);
  }

  // 2a. IAS Windows COFF `.proc foo` entry label (`foo:` -> emits `.foo:`).
  // Note: AsmParser lowercases `Name` before calling parseInstruction(), so
  // look up by lowercased key and recover the original case-sensitive name.
  if (IASMode && isCOFF() && Name != "(" && getLexer().is(AsmToken::Colon)) {
    auto ProcIt = ActiveIASProcNames.find(Name);
    if (ProcIt != ActiveIASProcNames.end()) {
      getParser().Lex(); // Eat ':'.
      bool IsGlobalLabel = false;
      if (getLexer().is(AsmToken::Colon)) {
        getParser().Lex(); // Eat second ':' of `foo::`.
        IsGlobalLabel = true;
      }
      StringRef OrigName = ProcIt->second;
      auto AliasIt = SymbolAliases.find(OrigName);
      StringRef FinalLabel =
          (AliasIt != SymbolAliases.end()) ? StringRef(AliasIt->second) : OrigName;
      MCSymbol *Sym = getContext().getOrCreateSymbol(("." + FinalLabel).str());
      doBeforeLabelEmit(Sym, NameLoc);
      getParser().getStreamer().emitLabel(Sym, NameLoc);
      if (IsGlobalLabel)
        getParser().getStreamer().emitSymbolAttribute(Sym, MCSA_Global);
      bool AtEOL = getLexer().is(AsmToken::EndOfStatement) ||
                   getLexer().is(AsmToken::Eof) ||
                   getLexer().is(AsmToken::RCurly);
      onLabelParsed(Sym);

      if (AtEOL || getLexer().is(AsmToken::EndOfStatement) ||
          getLexer().is(AsmToken::Eof) || getLexer().is(AsmToken::RCurly)) {
        Operands.push_back(IA64Operand::createToken("__ia64_noop", NameLoc));
        return false;
      }

      SMLoc NextLoc = getLoc();
      StringRef NextName = getTok().getString();
      getParser().Lex();
      return parseInstruction(Info, NextName, NextLoc, Operands);
    }
  }

  // 2b. `#`-disambiguated label (`r1#:`, `foo#::`) or assignment (`foo# = expr`):
  // AsmParser does not treat `ident # :` or `ident # =` as label/assignment.
  if (Name != "(" && getLexer().is(AsmToken::Hash) &&
      getLexer().peekTok().is(AsmToken::Equal)) {
    getParser().Lex(); // Eat '#'.
    getParser().Lex(); // Eat '='.
    const MCExpr *Val = nullptr;
    if (getParser().parseExpression(Val))
      return true;
    bool SawStop = false;
    if (consumeTrailingStopAndEOL(SawStop, /*StopBeforeRCurly=*/true))
      return true;
    if (SawStop)
      Checker.resetGroup();
    StringRef OrigName(NameLoc.getPointer(), Name.size());
    auto AliasIt = SymbolAliases.find(OrigName);
    StringRef FinalName =
        (AliasIt != SymbolAliases.end()) ? StringRef(AliasIt->second) : OrigName;
    MCSymbol *Sym = getContext().getOrCreateSymbol(FinalName);
    getParser().getStreamer().emitAssignment(Sym, Val);
    Operands.push_back(IA64Operand::createToken("__ia64_noop", NameLoc));
    return false;
  }
  if (Name != "(" && getLexer().is(AsmToken::Hash) &&
      getLexer().peekTok().is(AsmToken::Colon)) {
    getParser().Lex(); // Eat '#'.
    getParser().Lex(); // Eat ':'.
    bool IsGlobalLabel = false;
    if (getLexer().is(AsmToken::Colon)) {
      getParser().Lex(); // Eat second ':' of `foo#::`.
      IsGlobalLabel = true;
    }
    auto ProcIt = (IASMode && isCOFF()) ? ActiveIASProcNames.find(Name)
                                        : ActiveIASProcNames.end();
    StringRef OrigName = (ProcIt != ActiveIASProcNames.end())
                             ? StringRef(ProcIt->second)
                             : StringRef(NameLoc.getPointer(), Name.size());
    auto AliasIt = SymbolAliases.find(OrigName);
    StringRef FinalLabel =
        (AliasIt != SymbolAliases.end()) ? StringRef(AliasIt->second) : OrigName;
    MCSymbol *Sym =
        (ProcIt != ActiveIASProcNames.end())
            ? getContext().getOrCreateSymbol(("." + FinalLabel).str())
            : getContext().getOrCreateSymbol(FinalLabel);
    doBeforeLabelEmit(Sym, NameLoc);
    getParser().getStreamer().emitLabel(Sym, NameLoc);
    if (IsGlobalLabel)
      getParser().getStreamer().emitSymbolAttribute(Sym, MCSA_Global);
    bool AtEOL = getLexer().is(AsmToken::EndOfStatement) ||
                 getLexer().is(AsmToken::Eof) ||
                 getLexer().is(AsmToken::RCurly);
    onLabelParsed(Sym);

    // If the label is alone on the line (or before `}`), emit a no-op marker.
    if (AtEOL || getLexer().is(AsmToken::EndOfStatement) ||
        getLexer().is(AsmToken::Eof) || getLexer().is(AsmToken::RCurly)) {
      Operands.push_back(IA64Operand::createToken("__ia64_noop", NameLoc));
      return false;
    }

    // Otherwise, an instruction/bundle begins on the same line after `sym#:`.
    SMLoc NextLoc = getLoc();
    StringRef NextName = getTok().getString();
    getParser().Lex();
    return parseInstruction(Info, NextName, NextLoc, Operands);
  }

  // 3. Optional prefix qualifying predicate `(pN)` or `(rotp[k])`.
  std::string Mnemonic = Name.lower();
  SMLoc MnemonicLoc = NameLoc;
  if (Name == "(") {
    SMLoc RegS, RegE;
    MCRegister PredReg;
    if (!tryParseRegister(PredReg, RegS, RegE).isSuccess() ||
        PredReg < IA64::P0 || PredReg > IA64::P63)
      return Error(getLoc(), "expected predicate register in '(pN)'");
    if (!getLexer().is(AsmToken::RParen))
      return Error(getLoc(), "expected ')' after qualifying predicate");
    getParser().Lex(); // Eat ')'.

    ParsedQP = PredReg;
    ParsedQPLoc = RegS;

    if (!getLexer().is(AsmToken::Identifier))
      return Error(getLoc(),
                   "expected instruction mnemonic after qualifying predicate");
    MnemonicLoc = getLoc();
    Mnemonic = getTok().getString().lower();
    getParser().Lex(); // Eat mnemonic.
  }

  // 4. Dotless IAS data & floating-point pseudo-ops (`data1..data16`,
  //    `data*.ua`, `string`, `stringz`, `real4..real16`, `real*.ua`).
  unsigned ElemSize = 0;
  bool Unaligned = false, IsStr = false, NullTerm = false;
  if (ParsedQP == IA64::NoRegister &&
      isDotlessDataMnemonic(Mnemonic, ElemSize, Unaligned, IsStr, NullTerm)) {
    Operands.push_back(IA64Operand::createToken("__ia64_data", MnemonicLoc));
    Operands.push_back(IA64Operand::createToken(Mnemonic, MnemonicLoc));
    if (parseDataValues(Mnemonic, Operands))
      return true;
    bool DummyStop = false;
    return consumeTrailingStopAndEOL(DummyStop, /*StopBeforeRCurly=*/false);
  }
  if (ParsedQP == IA64::NoRegister &&
      isDotlessRealMnemonic(Mnemonic, ElemSize, Unaligned)) {
    Operands.push_back(IA64Operand::createToken("__ia64_real", MnemonicLoc));
    Operands.push_back(IA64Operand::createToken(Mnemonic, MnemonicLoc));
    if (parseRealValues(ElemSize, Operands))
      return true;
    bool DummyStop = false;
    return consumeTrailingStopAndEOL(DummyStop, /*StopBeforeRCurly=*/false);
  }

  // Track bare unit-less generic mnemonics so they can adapt to any slot unit.
  if (Mnemonic == "nop" || Mnemonic == "break" || Mnemonic == "hint" ||
      Mnemonic == "chk.s")
    ParsedIsGenericUnit = true;
  if (Mnemonic == "mov")
    ParsedWasUnqualifiedMov = true;

  Operands.push_back(IA64Operand::createToken(Mnemonic, MnemonicLoc));

  // Special-case `alloc` (4-arg i,l,o,r -> sof,sol,sor).
  if (Mnemonic == "alloc") {
    if (parseAllocOperands(Operands, MnemonicLoc))
      return true;
  } else {
    if (parseOperandList(Operands))
      return true;
    // Support single-predicate compare/test/fclass shorthand (`cmp.eq p1 = ...`
    // defaults omitted p2 to p0).
    if (isCompareMnemonicWithTwoPreds(Mnemonic) && Operands.size() >= 4) {
      const auto &Op1 = static_cast<const IA64Operand &>(*Operands[1]);
      const auto &Op2 = static_cast<const IA64Operand &>(*Operands[2]);
      if (Op1.isReg() && Op1.getReg() >= IA64::P0 && Op1.getReg() <= IA64::P63 &&
          Op2.isToken() && Op2.getToken() == "=") {
        Operands.insert(
            Operands.begin() + 2,
            IA64Operand::createReg(IA64::P0, Op1.getEndLoc(), Op1.getEndLoc()));
      }
    }
  }

  return consumeTrailingStopAndEOL(ParsedHasTrailingStop,
                                   /*StopBeforeRCurly=*/true);
}

//===----------------------------------------------------------------------===//
// Target Operand Validation, Pseudo Expansion & Bundling Emission
//===----------------------------------------------------------------------===//

unsigned IA64AsmParser::validateTargetOperandClass(
    const MCParsedAsmOperand &GOp, unsigned Kind) {
  const auto &Op = static_cast<const IA64Operand &>(GOp);
  if (Op.isImm()) {
    int64_t Val = 0;
    if (Op.getImm()->evaluateAsAbsolute(Val)) {
      if (Kind == MCK_1 && Val == 1)
        return Match_Success;
      if (Kind == MCK_8 && Val == 8)
        return Match_Success;
      if (Kind == MCK_16 && Val == 16)
        return Match_Success;
    }
  }
  return Match_InvalidOperand;
}

bool IA64AsmParser::expandAndFixupInst(MCInst &Inst, SMLoc IDLoc) {
  unsigned Opc = Inst.getOpcode();
  const MCInstrDesc &Desc = MII.get(Opc);

  // 1. Apply prefix qualifying predicate `(pN)` or default `P0`, replacing
  //    TableGen's omitted-operand `Imm(0)` placeholder with `Reg(QP)`.
  if (IA64::isPredicated(Desc.TSFlags)) {
    MCRegister QP = ParsedQP ? ParsedQP : MCRegister(IA64::P0);
    unsigned LastIdx = Inst.getNumOperands() - 1;
    Inst.getOperand(LastIdx) = MCOperand::createReg(QP);
  } else if (ParsedQP && ParsedQP != IA64::P0) {
    return Error(ParsedQPLoc,
                 "instruction cannot be predicated with non-p0 predicate");
  }

  // 2. Expand assembler-only immediate shift pseudos (Intel SDM Vol. 3):
  //    shl   r1 = r2, cnt -> dep.z  r1 = r2, pos6=cnt, len6=64-cnt
  //    shr   r1 = r3, cnt -> extr   r1 = r3, pos6=cnt, len6=64-cnt
  //    shr.u r1 = r3, cnt -> extr.u r1 = r3, pos6=cnt, len6=64-cnt
  if (Opc == IA64::SHL_IMM || Opc == IA64::SHR_IMM || Opc == IA64::SHRU_IMM) {
    MCOperand Dst = Inst.getOperand(0);
    MCOperand Src = Inst.getOperand(1);
    int64_t Count = Inst.getOperand(2).getImm();
    if (Count < 0 || Count > 63)
      return Error(IDLoc, "shift count out of range (0..63)");
    MCOperand QP = Inst.getOperand(3);
    int64_t Len6 = 64 - Count;

    unsigned ExpandedOpc = (Opc == IA64::SHL_IMM)
                               ? IA64::DEP_Z
                               : (Opc == IA64::SHR_IMM ? IA64::EXTR
                                                       : IA64::EXTR_U);
    Inst.clear();
    Inst.setOpcode(ExpandedOpc);
    Inst.addOperand(Dst);
    Inst.addOperand(Src);
    Inst.addOperand(MCOperand::createImm(Count));
    Inst.addOperand(MCOperand::createImm(Len6));
    Inst.addOperand(QP);
  }

  // 2b. Expand assembler-only immediate compare pseudos (.le, .gt, .leu, .gtu)
  //     per Intel SDM Vol. 3 Table 2-16: encode (imm - 1) into .lt/.ltu and
  //     swap p1/p2 for .gt/.gtu.
  {
    unsigned TargetCmpOpc = 0;
    bool SwapPreds = false;
    bool IsUnsigned = false;
    switch (Opc) {
    case IA64::CMP_LE_IMM_PSEUDO:       TargetCmpOpc = IA64::CMP_LT_IMM; break;
    case IA64::CMP_LE_UNC_IMM_PSEUDO:   TargetCmpOpc = IA64::CMP_LT_UNC_IMM; break;
    case IA64::CMP_GT_IMM_PSEUDO:       TargetCmpOpc = IA64::CMP_LT_IMM; SwapPreds = true; break;
    case IA64::CMP_GT_UNC_IMM_PSEUDO:   TargetCmpOpc = IA64::CMP_LT_UNC_IMM; SwapPreds = true; break;
    case IA64::CMP_LEU_IMM_PSEUDO:      TargetCmpOpc = IA64::CMP_LTU_IMM; IsUnsigned = true; break;
    case IA64::CMP_LEU_UNC_IMM_PSEUDO:  TargetCmpOpc = IA64::CMP_LTU_UNC_IMM; IsUnsigned = true; break;
    case IA64::CMP_GTU_IMM_PSEUDO:      TargetCmpOpc = IA64::CMP_LTU_IMM; SwapPreds = true; IsUnsigned = true; break;
    case IA64::CMP_GTU_UNC_IMM_PSEUDO:  TargetCmpOpc = IA64::CMP_LTU_UNC_IMM; SwapPreds = true; IsUnsigned = true; break;
    case IA64::CMP4_LE_IMM_PSEUDO:      TargetCmpOpc = IA64::CMP4_LT_IMM; break;
    case IA64::CMP4_LE_UNC_IMM_PSEUDO:  TargetCmpOpc = IA64::CMP4_LT_UNC_IMM; break;
    case IA64::CMP4_GT_IMM_PSEUDO:      TargetCmpOpc = IA64::CMP4_LT_IMM; SwapPreds = true; break;
    case IA64::CMP4_GT_UNC_IMM_PSEUDO:  TargetCmpOpc = IA64::CMP4_LT_UNC_IMM; SwapPreds = true; break;
    case IA64::CMP4_LEU_IMM_PSEUDO:     TargetCmpOpc = IA64::CMP4_LTU_IMM; IsUnsigned = true; break;
    case IA64::CMP4_LEU_UNC_IMM_PSEUDO: TargetCmpOpc = IA64::CMP4_LTU_UNC_IMM; IsUnsigned = true; break;
    case IA64::CMP4_GTU_IMM_PSEUDO:     TargetCmpOpc = IA64::CMP4_LTU_IMM; SwapPreds = true; IsUnsigned = true; break;
    case IA64::CMP4_GTU_UNC_IMM_PSEUDO: TargetCmpOpc = IA64::CMP4_LTU_UNC_IMM; SwapPreds = true; IsUnsigned = true; break;
    default:
      break;
    }
    if (TargetCmpOpc != 0) {
      int64_t Val = Inst.getOperand(2).getImm();
      if (Val < -127 || Val > 128 || (IsUnsigned && Val == 0))
        return Error(IDLoc, IsUnsigned
                                ? "unsigned compare immediate out of range "
                                  "(-127..-1 or 1..128)"
                                : "compare immediate out of range (-127..128)");
      MCOperand P1 = Inst.getOperand(0);
      MCOperand P2 = Inst.getOperand(1);
      MCOperand R3 = Inst.getOperand(3);
      MCOperand QP = Inst.getOperand(4);
      Inst.clear();
      Inst.setOpcode(TargetCmpOpc);
      Inst.addOperand(SwapPreds ? P2 : P1);
      Inst.addOperand(SwapPreds ? P1 : P2);
      Inst.addOperand(MCOperand::createImm(Val - 1));
      Inst.addOperand(R3);
      Inst.addOperand(QP);
      Opc = TargetCmpOpc;
    }
  }

  // `chk.s fN, target` matched CHK_S_FP (not generic GR chk.s).
  if (Inst.getOpcode() == IA64::CHK_S_FP)
    ParsedIsGenericUnit = false;

  // Unqualified `mov` targeting or reading ignored AR48..AR63 / AR112..AR127
  // can legally execute in either an M-unit or I-unit slot.
  if (ParsedWasUnqualifiedMov &&
      (Inst.getOpcode() == IA64::MOV_FROM_AR_M ||
       Inst.getOpcode() == IA64::MOV_TO_AR_M ||
       Inst.getOpcode() == IA64::MOV_IMM_TO_AR_M)) {
    unsigned AROpIdx = (Inst.getOpcode() == IA64::MOV_FROM_AR_M) ? 1 : 0;
    if (Inst.getNumOperands() > AROpIdx && Inst.getOperand(AROpIdx).isReg()) {
      MCRegister AR = Inst.getOperand(AROpIdx).getReg();
      if ((AR >= IA64::AR48 && AR <= IA64::AR63) ||
          (AR >= IA64::AR112 && AR <= IA64::AR127))
        ParsedIsGenericUnit = true;
    }
  }

  // 3. In IAS Windows COFF mode, direct branches, calls, and check-branch
  //    instructions targeting a function symbol declared via `.type sym,
  //    @function` or `.proc sym` resolve to the dot-prefixed code entry `.sym`
  //    rather than the `.rdata` Plabel `sym`.
  if (IASMode && isCOFF()) {
    unsigned FinalOpc = Inst.getOpcode();
    const MCInstrDesc &FinalDesc = MII.get(FinalOpc);
    bool IsCodeTargetInst =
        FinalDesc.isBranch() || FinalDesc.isCall() ||
        MII.getName(FinalOpc).starts_with("BRP_") ||
        FinalOpc == IA64::CHK_S_M || FinalOpc == IA64::CHK_S_I ||
        FinalOpc == IA64::CHK_S_FP || FinalOpc == IA64::CHK_A_NC_R ||
        FinalOpc == IA64::CHK_A_CLR_R || FinalOpc == IA64::CHK_A_NC_F ||
        FinalOpc == IA64::CHK_A_CLR_F || FinalOpc == IA64::FCHKF_S0 ||
        FinalOpc == IA64::FCHKF_S1 || FinalOpc == IA64::FCHKF_S2 ||
        FinalOpc == IA64::FCHKF_S3;
    if (IsCodeTargetInst) {
      for (unsigned i = 0; i < Inst.getNumOperands(); ++i) {
        MCOperand &MO = Inst.getOperand(i);
        if (!MO.isExpr())
          continue;
        if (const auto *SRE = dyn_cast<MCSymbolRefExpr>(MO.getExpr())) {
          if (SRE->getSpecifier() == 0) {
            StringRef SymName = SRE->getSymbol().getName();
            if (!SymName.starts_with(".") && COFFFuncSyms.contains(SymName)) {
              MCSymbol *CodeSym =
                  getContext().getOrCreateSymbol(("." + SymName).str());
              MO = MCOperand::createExpr(
                  MCSymbolRefExpr::create(CodeSym, getContext(), SRE->getLoc()));
            }
          }
        }
      }
    }
  }

  Inst.setLoc(IDLoc);
  return false;
}

bool IA64AsmParser::emitBundle(uint8_t Template, ArrayRef<MCInst> Slots,
                               SMLoc Loc, MCStreamer &Out,
                               unsigned GenuineCount, unsigned AddedNopCount) {
  GenuineSyllables += GenuineCount;
  AddedNops += AddedNopCount;
  getTargetStreamer().noteBundleStats(GenuineCount, AddedNopCount);

  MCInst Bundle;
  Bundle.setOpcode(IA64::BUNDLE);
  Bundle.setLoc(Loc);
  Bundle.addOperand(MCOperand::createImm(Template & 0x1F));

  MCContext &Ctx = getContext();
  bool ContainsRFI = false;
  for (const MCInst &S : Slots) {
    if (S.getOpcode() == IA64::RFI)
      ContainsRFI = true;
    MCInst *Sub = Ctx.createMCInst();
    *Sub = S;
    Bundle.addOperand(MCOperand::createInst(Sub));
  }

  Out.emitInstruction(Bundle, getSTI());

  // `-f rfi` errata workaround: insert a canonical NOP bundle immediately
  // following any bundle containing `rfi`.
  if (ErrataRFI && ContainsRFI)
    return emitStopNopBundle(Loc, Out);
  return false;
}

bool IA64AsmParser::finishExplicitBundle(SMLoc Loc, bool TrailingStop,
                                         MCStreamer &Out) {
  if (!InExplicitBundle)
    return Error(Loc, "unexpected '}' outside explicit bundle");
  InExplicitBundle = false;

  auto Slots = std::move(ExplicitSlots);
  ExplicitSlots.clear();
  int Tpl = ExplicitTemplate;
  ExplicitTemplate = -1;

  if (Slots.empty()) {
    // Empty `{ .tpl }` bundle: emit all NOPs if template specified.
    if (Tpl < 0)
      return false;
    const IA64::TemplateInfo &TI = IA64::getTemplateInfo(Tpl);
    uint8_t FinalTpl = static_cast<uint8_t>(Tpl | (TrailingStop ? 1 : 0));
    SmallVector<MCInst, 3> Emitted;
    if (Tpl == 0x04) {
      Emitted.push_back(makeCanonicalNop(IA64::UnitM));
      Emitted.push_back(makeCanonicalNop(IA64::UnitX));
    } else {
      for (unsigned i = 0; i < 3; ++i)
        Emitted.push_back(makeCanonicalNop(TI.SlotUnits[i]));
    }
    if (TrailingStop)
      Checker.resetGroup();
    unsigned EmptyNops = (Tpl == 0x04) ? 2U : 3U;
    return emitBundle(FinalTpl, Emitted, Loc, Out, /*GenuineCount=*/0,
                      EmptyNops);
  }

  if (TrailingStop)
    Slots.back().StopAfter = true;

  // If no explicit template directive was given inside `{ ... }`, select one
  // (supporting 1-, 2-, and 3-instruction bundles with automatic NOP padding
  // into legal slots).
  if (Tpl < 0) {
    bool HasMLX = false;
    for (const auto &PI : Slots)
      if (IA64::isMLX(MII.get(PI.Inst.getOpcode()).TSFlags))
        HasMLX = true;
    if (HasMLX) {
      Tpl = 0x04; // .mlx
    } else {
      if (Slots.size() > 3)
        return Error(Loc, "explicit bundle cannot contain more than 3 "
                          "instructions");
      static constexpr uint8_t CandTemplates[] = {
          0x08, 0x00, 0x0A, 0x02, 0x0C, 0x0E, 0x10, 0x18, 0x1C, 0x12, 0x16};
      struct CandSlotMap {
        unsigned Pos[3];
      };
      static constexpr CandSlotMap Maps1[] = {{{0, 0, 0}}, {{1, 0, 0}}, {{2, 0, 0}}};
      static constexpr CandSlotMap Maps2[] = {{{0, 1, 0}}, {{0, 2, 0}}, {{1, 2, 0}}};
      static constexpr CandSlotMap Maps3[] = {{{0, 1, 2}}};
      ArrayRef<CandSlotMap> Maps =
          (Slots.size() == 1)
              ? ArrayRef<CandSlotMap>(Maps1)
              : ((Slots.size() == 2) ? ArrayRef<CandSlotMap>(Maps2)
                                     : ArrayRef<CandSlotMap>(Maps3));
      for (uint8_t C : CandTemplates) {
        const IA64::TemplateInfo &TI = IA64::getTemplateInfo(C);
        bool Matched = false;
        for (const CandSlotMap &M : Maps) {
          bool Ok = true;
          for (unsigned k = 0; k < Slots.size(); ++k) {
            unsigned s = M.Pos[k];
            uint64_t TS = MII.get(Slots[k].Inst.getOpcode()).TSFlags;
            if (!instFitsSlot(Slots[k], TI.SlotUnits[s], /*AllowBHint=*/true)) {
              Ok = false;
              break;
            }
            if (IA64::isPlaceSlot2(TS) && s != 2) {
              Ok = false;
              break;
            }
            if (IA64::isPlaceFirst(TS)) {
              if (k == 0 && s != 0 &&
                  static_cast<int8_t>(s) != TI.MidStopSlot + 1) {
                Ok = false;
                break;
              }
              if (k > 0 && static_cast<int8_t>(s) != TI.MidStopSlot + 1) {
                Ok = false;
                break;
              }
            }
            if (k + 1 < Slots.size() && Slots[k].StopAfter) {
              if (TI.MidStopSlot < static_cast<int8_t>(s) ||
                  TI.MidStopSlot >= static_cast<int8_t>(M.Pos[k + 1])) {
                Ok = false;
                break;
              }
            }
            if (IA64::isPlaceLast(TS)) {
              if (k + 1 < Slots.size()) {
                if (TI.MidStopSlot != static_cast<int8_t>(s)) {
                  Ok = false;
                  break;
                }
              } else if (s < 2 && TI.MidStopSlot != static_cast<int8_t>(s)) {
                Ok = false;
                break;
              }
            }
          }
          if (Ok) {
            Matched = true;
            break;
          }
        }
        if (Matched) {
          Tpl = C;
          break;
        }
      }
      if (Tpl < 0)
        return Error(Loc, "no legal IA-64 bundle template matches explicit "
                          "bundle instructions");
    }
  }

  // Auto-promote `.mmi` -> `.m;mi` or `.mii` -> `.mi;i` for 3-instruction
  // bundles when a mid-bundle `;;` or PlaceLast instruction appears at the
  // valid internal stop position.
  if (Slots.size() == 3) {
    if (Tpl == 0x08 &&
        (Slots[0].StopAfter ||
         IA64::isPlaceLast(MII.get(Slots[0].Inst.getOpcode()).TSFlags)))
      Tpl = 0x0A;
    if (Tpl == 0x00 &&
        (Slots[1].StopAfter ||
         IA64::isPlaceLast(MII.get(Slots[1].Inst.getOpcode()).TSFlags)))
      Tpl = 0x02;
  }

  bool IsMLXTpl = (Tpl == 0x04);

  SmallVector<MCInst, 3> FinalSlots;
  SmallVector<SMLoc, 3> FinalLocs;
  bool EndStop = Slots.back().StopAfter;

  if (IsMLXTpl) {
    if (Slots.size() > 2)
      return Error(Loc, "'.mlx' bundle accepts at most 2 instructions");
    MCInst S0 = makeCanonicalNop(IA64::UnitM);
    MCInst SX = makeCanonicalNop(IA64::UnitX);
    SMLoc Loc0 = Loc;
    SMLoc LocX = Loc;
    if (Slots.size() == 1) {
      if (IA64::isMLX(MII.get(Slots[0].Inst.getOpcode()).TSFlags)) {
        SX = Slots[0].Inst;
        LocX = Slots[0].Loc;
      } else if (instFitsSlot(Slots[0], IA64::UnitM, true)) {
        S0 = Slots[0].Inst;
        Loc0 = Slots[0].Loc;
        if (Slots[0].IsGenericUnit)
          adaptGenericInstToUnit(S0, IA64::UnitM, true);
      } else {
        return Error(Slots[0].Loc, "instruction does not fit '.mlx' bundle");
      }
    } else {
      if (!instFitsSlot(Slots[0], IA64::UnitM, true))
        return Error(Slots[0].Loc,
                     "slot 0 of '.mlx' bundle requires an M-unit or A-unit "
                     "instruction");
      if (Slots[0].StopAfter)
        return Error(Slots[0].Loc, "'.mlx' bundle cannot contain an internal "
                                   "stop bit");
      S0 = Slots[0].Inst;
      Loc0 = Slots[0].Loc;
      if (Slots[0].IsGenericUnit)
        adaptGenericInstToUnit(S0, IA64::UnitM, true);

      if (!instFitsSlot(Slots[1], IA64::UnitX, true))
        return Error(Slots[1].Loc,
                     "slot 1/2 of '.mlx' bundle requires an X-unit "
                     "instruction");
      SX = Slots[1].Inst;
      LocX = Slots[1].Loc;
      if (Slots[1].IsGenericUnit)
        adaptGenericInstToUnit(SX, IA64::UnitX, true);
      else if (SX.getOpcode() == IA64::NOP_I)
        SX.setOpcode(IA64::NOP_X);
      else if (SX.getOpcode() == IA64::BREAK_I)
        SX.setOpcode(IA64::BREAK_X);
      else if (SX.getOpcode() == IA64::HINT_I)
        SX.setOpcode(IA64::HINT_X);
    }
    if (IA64::isPlaceLast(MII.get(S0.getOpcode()).TSFlags))
      return Error(Loc0, "instruction in slot 0 of '.mlx' cannot be last in "
                         "instruction group");
    if (IA64::isPlaceLast(MII.get(SX.getOpcode()).TSFlags))
      EndStop = true;
    FinalSlots.push_back(S0);
    FinalLocs.push_back(Loc0);
    FinalSlots.push_back(SX);
    FinalLocs.push_back(LocX);
  } else {
    if (Slots.size() > 3)
      return Error(Loc, "explicit bundle cannot contain more than 3 "
                        "instructions");
    if (Slots.size() < 3) {
      // Generalized slot placement for explicit bundles with 1 or 2
      // instructions: assign instructions in order to legal slots and pad
      // unoccupied slots with canonical NOPs.
      struct CandSlotMap {
        unsigned Pos[2];
      };
      static constexpr CandSlotMap Maps1[] = {{{0, 0}}, {{1, 0}}, {{2, 0}}};
      static constexpr CandSlotMap Maps2[] = {{{0, 1}}, {{0, 2}}, {{1, 2}}};
      ArrayRef<CandSlotMap> Cands =
          (Slots.size() == 1) ? ArrayRef<CandSlotMap>(Maps1)
                              : ArrayRef<CandSlotMap>(Maps2);

      bool Placed = false;
      for (const CandSlotMap &M : Cands) {
        int TryTpl = Tpl;
        if (Slots.size() == 2) {
          bool S0Last =
              IA64::isPlaceLast(MII.get(Slots[0].Inst.getOpcode()).TSFlags);
          if (Slots[0].StopAfter || S0Last) {
            if (TryTpl == 0x08 && M.Pos[0] == 0)
              TryTpl = 0x0A;
            else if (TryTpl == 0x00 &&
                     (S0Last ? (M.Pos[0] == 1) : (M.Pos[1] == 2)))
              TryTpl = 0x02;
          }
        } else if (Slots.size() == 1 &&
                   IA64::isPlaceLast(
                       MII.get(Slots[0].Inst.getOpcode()).TSFlags)) {
          if (TryTpl == 0x08 && M.Pos[0] == 0)
            TryTpl = 0x0A;
          else if (TryTpl == 0x00 && M.Pos[0] == 1)
            TryTpl = 0x02;
        }
        const IA64::TemplateInfo &TryTI = IA64::getTemplateInfo(TryTpl);
        bool Ok = true;
        for (unsigned k = 0; k < Slots.size(); ++k) {
          unsigned s = M.Pos[k];
          uint64_t TS = MII.get(Slots[k].Inst.getOpcode()).TSFlags;
          if (!instFitsSlot(Slots[k], TryTI.SlotUnits[s], /*AllowBHint=*/true)) {
            Ok = false;
            break;
          }
          if (IA64::isPlaceSlot2(TS) && s != 2) {
            Ok = false;
            break;
          }
          if (IA64::isPlaceFirst(TS)) {
            if (k == 0 && s != 0 &&
                static_cast<int8_t>(s) != TryTI.MidStopSlot + 1) {
              Ok = false;
              break;
            }
            if (k > 0 && static_cast<int8_t>(s) != TryTI.MidStopSlot + 1) {
              Ok = false;
              break;
            }
          }
          if (k + 1 < Slots.size() && Slots[k].StopAfter) {
            if (TryTI.MidStopSlot < static_cast<int8_t>(s) ||
                TryTI.MidStopSlot >= static_cast<int8_t>(M.Pos[k + 1])) {
              Ok = false;
              break;
            }
          }
          if (IA64::isPlaceLast(TS)) {
            if (k + 1 < Slots.size()) {
              if (TryTI.MidStopSlot != static_cast<int8_t>(s)) {
                Ok = false;
                break;
              }
            } else if (s < 2 && TryTI.MidStopSlot != static_cast<int8_t>(s)) {
              Ok = false;
              break;
            }
          }
        }
        if (Ok) {
          Tpl = TryTpl;
          const IA64::TemplateInfo &PlacedTI = IA64::getTemplateInfo(Tpl);
          for (unsigned s = 0; s < 3; ++s) {
            FinalSlots.push_back(makeCanonicalNop(PlacedTI.SlotUnits[s]));
            FinalLocs.push_back(Loc);
          }
          for (unsigned k = 0; k < Slots.size(); ++k) {
            unsigned s = M.Pos[k];
            MCInst Inst = Slots[k].Inst;
            if (Slots[k].IsGenericUnit)
              adaptGenericInstToUnit(Inst, PlacedTI.SlotUnits[s],
                                     /*AllowBHint=*/true);
            FinalSlots[s] = Inst;
            FinalLocs[s] = Slots[k].Loc;
          }
          Placed = true;
          break;
        }
      }
      if (!Placed) {
        const IA64::TemplateInfo &ErrTI = IA64::getTemplateInfo(Tpl);
        return Error(Slots[0].Loc,
                     Twine("instructions do not fit '") + ErrTI.Name +
                         "' bundle");
      }
    } else {
      const IA64::TemplateInfo &TI3 = IA64::getTemplateInfo(Tpl);
      for (unsigned i = 0; i < 3; ++i) {
        if (!instFitsSlot(Slots[i], TI3.SlotUnits[i], /*AllowBHint=*/true))
          return Error(Slots[i].Loc,
                       Twine("instruction does not fit slot ") + Twine(i) +
                           " of '" + TI3.Name + "' bundle");
        MCInst Inst = Slots[i].Inst;
        if (Slots[i].IsGenericUnit)
          adaptGenericInstToUnit(Inst, TI3.SlotUnits[i], /*AllowBHint=*/true);
        if (i + 1 < 3 && Slots[i].StopAfter &&
            TI3.MidStopSlot != static_cast<int8_t>(i))
          return Error(Slots[i].Loc,
                       Twine("internal stop ';;' after slot ") + Twine(i) +
                           " is not valid in '" + TI3.Name + "' template");
        if (i < 2 && IA64::isPlaceLast(MII.get(Inst.getOpcode()).TSFlags) &&
            TI3.MidStopSlot != static_cast<int8_t>(i))
          return Error(Slots[i].Loc,
                       "instruction must be last in its instruction group "
                       "(use a template with internal stop or place in slot "
                       "2)");
        SmallVector<std::string, 2> SlotDiags;
        if (IA64MCChecker::checkSlotPlacement(Inst, MII, i, SlotDiags)) {
          for (const std::string &Msg : SlotDiags)
            Error(Slots[i].Loc, Msg);
          return true;
        }
        FinalSlots.push_back(Inst);
        FinalLocs.push_back(Slots[i].Loc);
      }
    }
    if (IA64::isPlaceLast(MII.get(FinalSlots.back().getOpcode()).TSFlags))
      EndStop = true;
  }

  const IA64::TemplateInfo &TI = IA64::getTemplateInfo(Tpl);

  // Run IAS policy checks and IA64MCChecker over every slot in program order.
  for (unsigned i = 0; i < FinalSlots.size(); ++i) {
    SMLoc InstLoc = FinalLocs[i];
    if (checkIASInstructionPolicy(FinalSlots[i], InstLoc))
      return true;
    SmallVector<std::string, 4> SingleDiags;
    if (IA64MCChecker::checkSingleInstruction(FinalSlots[i], MII,
                                              SingleDiags)) {
      for (const std::string &Msg : SingleDiags)
        Error(InstLoc, Msg);
      return true;
    }
    SmallVector<std::string, 4> DVDiags;
    Checker.checkInstruction(FinalSlots[i], MII, DVDiags);
    bool HadDVErr = false;
    for (const std::string &Msg : DVDiags)
      if (emitDVDiagnostic(InstLoc, Msg))
        HadDVErr = true;
    if (HadDVErr)
      return true;
    if (ErrataLdfCheck && IA64MCChecker::isFPLoadInstruction(FinalSlots[i], MII)) {
      bool HasStopAfterSlot =
          (!IsMLXTpl && TI.MidStopSlot == static_cast<int8_t>(i)) ||
          (i + 1 == FinalSlots.size() && EndStop);
      if (!HasStopAfterSlot) {
        if (Warning(InstLoc, "floating-point load without trailing stop bit "
                             "(-f ldf_check)"))
          return true;
      }
    }
    if (CloseFCalls && MII.get(FinalSlots[i].getOpcode()).isCall()) {
      for (const MCOperand &MO : FinalSlots[i]) {
        if (MO.isExpr()) {
          if (const auto *SRE = dyn_cast<MCSymbolRefExpr>(MO.getExpr()))
            SRE->getSymbol().setUsedInReloc();
        }
      }
    }
    Checker.recordInstruction(FinalSlots[i], MII);
    if ((!IsMLXTpl && TI.MidStopSlot == static_cast<int8_t>(i)) ||
        (IndirectBranchMode == "exit" &&
         MII.get(FinalSlots[i].getOpcode()).isIndirectBranch()))
      Checker.resetGroup();
  }
  if (EndStop)
    Checker.resetGroup();

  uint8_t FinalTpl = static_cast<uint8_t>((Tpl & 0x1E) | (EndStop ? 1 : 0));
  unsigned GenuineCnt = static_cast<unsigned>(Slots.size());
  unsigned TotalSlots = IsMLXTpl ? 2U : 3U;
  unsigned AddedNopCnt = TotalSlots > GenuineCnt ? (TotalSlots - GenuineCnt) : 0U;
  return emitBundle(FinalTpl, FinalSlots, Loc, Out, GenuineCnt, AddedNopCnt);
}

bool IA64AsmParser::pushStandaloneInsn(PendingInsn &&PI, MCStreamer &Out) {
  if (checkIASInstructionPolicy(PI.Inst, PI.Loc))
    return true;

  // Single-instruction architectural faults are always hard errors.
  SmallVector<std::string, 4> SingleDiags;
  if (IA64MCChecker::checkSingleInstruction(PI.Inst, MII, SingleDiags)) {
    for (const std::string &Msg : SingleDiags)
      Error(PI.Loc, Msg);
    return true;
  }

  // `-f ldf_check` errata workaround for floating-point loads.
  if (ErrataLdfCheck && IA64MCChecker::isFPLoadInstruction(PI.Inst, MII)) {
    if (Mode == BundleMode::Auto)
      PI.StopAfter = true;
    else if (!PI.StopAfter) {
      if (Warning(PI.Loc, "floating-point load without trailing stop bit "
                          "(-f ldf_check)"))
        return true;
    }
  }

  SmallVector<std::string, 4> DVDiags;
  bool NeedsStop = Checker.checkInstruction(PI.Inst, MII, DVDiags);

  if (Mode == BundleMode::Auto) {
    if (NeedsStop) {
      if (!PendingQueue.empty()) {
        PendingQueue.back().StopAfter = true;
      } else if (Checker.hasInstructionsInGroup()) {
        // Earlier instructions in this group were already flushed with s=0
        // (e.g. by a mid-group unwind directive). Emit a stop-only NOP bundle
        // to preserve architectural dependency correctness.
        if (emitStopNopBundle(PI.Loc, Out))
          return true;
      }
      Checker.resetGroup();
    } else if (!DVDiags.empty()) {
      // Cross-group serialization warnings (srlz.d / srlz.i) cannot be fixed
      // by inserting a stop bit; surface them to the user.
      for (const std::string &Msg : DVDiags)
        if (Warning(PI.Loc, Msg))
          return true;
    }
  } else {
    // Explicit mode: emit all DV and serialization diagnostics (errors under
    // `-X explicit`, warnings otherwise) rather than silently inserting stops.
    bool HadDVErr = false;
    for (const std::string &Msg : DVDiags)
      if (emitDVDiagnostic(PI.Loc, Msg))
        HadDVErr = true;
    if (HadDVErr)
      return true;
  }

  // `-N close_fcalls`: mark call target symbols as used in relocation so
  // global function calls are preserved for linker resolution.
  if (CloseFCalls && MII.get(PI.Inst.getOpcode()).isCall()) {
    for (const MCOperand &MO : PI.Inst) {
      if (MO.isExpr()) {
        if (const auto *SRE = dyn_cast<MCSymbolRefExpr>(MO.getExpr()))
          SRE->getSymbol().setUsedInReloc();
      }
    }
  }

  Checker.recordInstruction(PI.Inst, MII);

  bool EndGroupAfter =
      PI.StopAfter || IA64::isPlaceLast(MII.get(PI.Inst.getOpcode()).TSFlags) ||
      (IndirectBranchMode == "exit" &&
       MII.get(PI.Inst.getOpcode()).isIndirectBranch());
  if (EndGroupAfter) {
    PI.StopAfter = true;
    Checker.resetGroup();
  }

  PendingQueue.push_back(std::move(PI));

  // Keep a 1-instruction lookahead so a DV on the next instruction can still
  // set StopAfter on PendingQueue.back() before its bundle is emitted.
  if (PendingQueue.size() >= 4)
    return packFrontOfQueue(Out, /*ForceDrainAll=*/false,
                            /*TerminateGroupAtEnd=*/false);
  return false;
}

bool IA64AsmParser::tryPackN(unsigned N, MCStreamer &Out, bool ForceEndStop) {
  if (PendingQueue.size() < N || N == 0)
    return false;

  // Check if any of the first N instructions is an MLX instruction.
  if (N == 2) {
    const PendingInsn &P0 = PendingQueue[0];
    const PendingInsn &P1 = PendingQueue[1];
    bool P0MLX = IA64::isMLX(MII.get(P0.Inst.getOpcode()).TSFlags);
    bool P1MLX = IA64::isMLX(MII.get(P1.Inst.getOpcode()).TSFlags);
    if (!P0MLX && P1MLX && !P0.StopAfter &&
        !IA64::isPlaceFirst(MII.get(P1.Inst.getOpcode()).TSFlags) &&
        instFitsSlot(P0, IA64::UnitM, /*AllowBHint=*/false)) {
      MCInst S0 = P0.Inst;
      if (P0.IsGenericUnit)
        adaptGenericInstToUnit(S0, IA64::UnitM, false);
      MCInst SX = P1.Inst;
      bool EndStop = P1.StopAfter || ForceEndStop;
      SMLoc Loc = P0.Loc;
      PendingQueue.pop_front();
      PendingQueue.pop_front();
      return !emitBundle(static_cast<uint8_t>(0x04 | (EndStop ? 1 : 0)),
                         {S0, SX}, Loc, Out, /*GenuineCount=*/2,
                         /*AddedNopCount=*/0);
    }
  }

  // Non-MLX templates ordered by Itanium 2 dispersal preference.
  static constexpr uint8_t TemplatesNoMid[] = {0x08, 0x00, 0x0C, 0x0E, 0x10,
                                               0x18, 0x1C, 0x12, 0x16};

  if (N == 3) {
    const PendingInsn &P0 = PendingQueue[0];
    const PendingInsn &P1 = PendingQueue[1];
    const PendingInsn &P2 = PendingQueue[2];
    if (IA64::isMLX(MII.get(P0.Inst.getOpcode()).TSFlags) ||
        IA64::isMLX(MII.get(P1.Inst.getOpcode()).TSFlags) ||
        IA64::isMLX(MII.get(P2.Inst.getOpcode()).TSFlags))
      return false;
    // PlaceSlot2 instructions may only occupy slot 2.
    if (IA64::isPlaceSlot2(MII.get(P0.Inst.getOpcode()).TSFlags) ||
        IA64::isPlaceSlot2(MII.get(P1.Inst.getOpcode()).TSFlags))
      return false;
    // PlaceFirst instructions may only start a group (slot 0, or right after
    // an internal stop).
    if (IA64::isPlaceFirst(MII.get(P1.Inst.getOpcode()).TSFlags) &&
        !P0.StopAfter)
      return false;
    if (IA64::isPlaceFirst(MII.get(P2.Inst.getOpcode()).TSFlags) &&
        !P1.StopAfter)
      return false;

    SmallVector<uint8_t, 9> Cands;
    if (P0.StopAfter && P1.StopAfter)
      return false; // No template has stops after both slot 0 and slot 1.
    if (P0.StopAfter)
      Cands.push_back(0x0A); // M;;MI
    else if (P1.StopAfter)
      Cands.push_back(0x02); // MI;;I
    else
      Cands.append(std::begin(TemplatesNoMid), std::end(TemplatesNoMid));

    for (uint8_t Tpl : Cands) {
      const IA64::TemplateInfo &TI = IA64::getTemplateInfo(Tpl);
      if (instFitsSlot(P0, TI.SlotUnits[0], false) &&
          instFitsSlot(P1, TI.SlotUnits[1], false) &&
          instFitsSlot(P2, TI.SlotUnits[2], false)) {
        MCInst S0 = P0.Inst, S1 = P1.Inst, S2 = P2.Inst;
        if (P0.IsGenericUnit)
          adaptGenericInstToUnit(S0, TI.SlotUnits[0], false);
        if (P1.IsGenericUnit)
          adaptGenericInstToUnit(S1, TI.SlotUnits[1], false);
        if (P2.IsGenericUnit)
          adaptGenericInstToUnit(S2, TI.SlotUnits[2], false);
        bool EndStop = P2.StopAfter || ForceEndStop;
        SMLoc Loc = P0.Loc;
        PendingQueue.pop_front();
        PendingQueue.pop_front();
        PendingQueue.pop_front();
        return !emitBundle(static_cast<uint8_t>(Tpl | (EndStop ? 1 : 0)),
                           {S0, S1, S2}, Loc, Out, /*GenuineCount=*/3,
                           /*AddedNopCount=*/0);
      }
    }
    return false;
  }

  if (N == 2) {
    const PendingInsn &P0 = PendingQueue[0];
    const PendingInsn &P1 = PendingQueue[1];
    if (IA64::isMLX(MII.get(P0.Inst.getOpcode()).TSFlags) ||
        IA64::isMLX(MII.get(P1.Inst.getOpcode()).TSFlags))
      return false;
    if (IA64::isPlaceSlot2(MII.get(P0.Inst.getOpcode()).TSFlags))
      return false;

    bool P1Slot2 = IA64::isPlaceSlot2(MII.get(P1.Inst.getOpcode()).TSFlags);
    bool P1First = IA64::isPlaceFirst(MII.get(P1.Inst.getOpcode()).TSFlags);
    if (P1First && !P0.StopAfter)
      return false;

    // Try placements of (P0, P1) into slots (a, b) with 0 <= a < b <= 2.
    struct Placement {
      unsigned A, B;
    };
    SmallVector<Placement, 3> Placements;
    if (P1Slot2) {
      Placements.push_back({0, 2});
      Placements.push_back({1, 2});
    } else {
      Placements.push_back({0, 1});
      Placements.push_back({0, 2});
      Placements.push_back({1, 2});
    }

    for (Placement Pl : Placements) {
      SmallVector<uint8_t, 9> Cands;
      if (P0.StopAfter) {
        if (Pl.A == 0 && Pl.B >= 1)
          Cands.push_back(0x0A); // M;;MI
        if (Pl.A <= 1 && Pl.B == 2)
          Cands.push_back(0x02); // MI;;I
      } else {
        Cands.append(std::begin(TemplatesNoMid), std::end(TemplatesNoMid));
      }

      for (uint8_t Tpl : Cands) {
        const IA64::TemplateInfo &TI = IA64::getTemplateInfo(Tpl);
        if (!instFitsSlot(P0, TI.SlotUnits[Pl.A], false) ||
            !instFitsSlot(P1, TI.SlotUnits[Pl.B], false))
          continue;
        // If P0 is PlaceFirst, it must start a group (slot 0, or directly
        // after an internal stop).
        if (IA64::isPlaceFirst(MII.get(P0.Inst.getOpcode()).TSFlags) &&
            Pl.A != 0 && static_cast<int8_t>(Pl.A) != TI.MidStopSlot + 1)
          continue;
        // If P1 is PlaceFirst, it must land directly after the mid-stop.
        if (P1First && static_cast<int8_t>(Pl.B) != TI.MidStopSlot + 1)
          continue;
        // If P0 has PlaceLast, stop must occur right after Pl.A.
        if (IA64::isPlaceLast(MII.get(P0.Inst.getOpcode()).TSFlags) &&
            TI.MidStopSlot != static_cast<int8_t>(Pl.A))
          continue;
        // If P1 has PlaceLast, it must end a group (slot 2, or directly before
        // an internal stop).
        if (IA64::isPlaceLast(MII.get(P1.Inst.getOpcode()).TSFlags) &&
            Pl.B != 2 && TI.MidStopSlot != static_cast<int8_t>(Pl.B))
          continue;
        MCInst Slots[3];
        for (unsigned s = 0; s < 3; ++s)
          Slots[s] = makeCanonicalNop(TI.SlotUnits[s]);
        Slots[Pl.A] = P0.Inst;
        if (P0.IsGenericUnit)
          adaptGenericInstToUnit(Slots[Pl.A], TI.SlotUnits[Pl.A], false);
        Slots[Pl.B] = P1.Inst;
        if (P1.IsGenericUnit)
          adaptGenericInstToUnit(Slots[Pl.B], TI.SlotUnits[Pl.B], false);

        bool EndStop = P1.StopAfter || ForceEndStop;
        SMLoc Loc = P0.Loc;
        PendingQueue.pop_front();
        PendingQueue.pop_front();
        return !emitBundle(static_cast<uint8_t>(Tpl | (EndStop ? 1 : 0)),
                           {Slots[0], Slots[1], Slots[2]}, Loc, Out,
                           /*GenuineCount=*/2, /*AddedNopCount=*/1);
      }
    }
    return false;
  }

  // N == 1: guaranteed single-instruction fallback for every unit class.
  const PendingInsn &P0 = PendingQueue[0];
  unsigned Opc = P0.Inst.getOpcode();
  uint64_t TS = MII.get(Opc).TSFlags;
  bool EndStop = P0.StopAfter || ForceEndStop;
  SMLoc Loc = P0.Loc;

  if (IA64::isMLX(TS)) {
    MCInst S0 = makeCanonicalNop(IA64::UnitM);
    MCInst SX = P0.Inst;
    PendingQueue.pop_front();
    return !emitBundle(static_cast<uint8_t>(0x04 | (EndStop ? 1 : 0)),
                       {S0, SX}, Loc, Out, /*GenuineCount=*/1,
                       /*AddedNopCount=*/1);
  }

  // PlaceLast M-unit ops (itc.d, itc.i, ptc.g, ptc.ga) MUST use M;;MI so the
  // stop bit immediately follows slot 0.
  if (IA64::isPlaceLast(TS) && IA64::getUnitKind(TS) == IA64::UnitM) {
    MCInst S0 = P0.Inst;
    MCInst S1 = makeCanonicalNop(IA64::UnitM);
    MCInst S2 = makeCanonicalNop(IA64::UnitI);
    PendingQueue.pop_front();
    return !emitBundle(static_cast<uint8_t>(0x0A | (EndStop ? 1 : 0)),
                       {S0, S1, S2}, Loc, Out, /*GenuineCount=*/1,
                       /*AddedNopCount=*/2);
  }

  // PlaceSlot2 (counted/modulo branches) MUST occupy slot 2.
  if (IA64::isPlaceSlot2(TS)) {
    MCInst S0 = makeCanonicalNop(IA64::UnitM);
    MCInst S1 = makeCanonicalNop(IA64::UnitI);
    MCInst S2 = P0.Inst;
    PendingQueue.pop_front();
    return !emitBundle(static_cast<uint8_t>(0x10 | (EndStop ? 1 : 0)),
                       {S0, S1, S2}, Loc, Out, /*GenuineCount=*/1,
                       /*AddedNopCount=*/2);
  }

  IA64::UnitKind U = IA64::getUnitKind(TS);
  uint8_t Tpl = 0x08; // Default MMI
  unsigned SlotIdx = 0;
  if (P0.IsGenericUnit || U == IA64::UnitM || U == IA64::UnitA) {
    Tpl = 0x08; // MMI
    SlotIdx = 0;
  } else if (U == IA64::UnitI) {
    Tpl = 0x08; // MMI (I in slot 2)
    SlotIdx = 2;
  } else if (U == IA64::UnitF) {
    Tpl = 0x0C; // MFI (F in slot 1)
    SlotIdx = 1;
  } else if (U == IA64::UnitB) {
    Tpl = 0x10; // MIB (B in slot 2)
    SlotIdx = 2;
  }

  const IA64::TemplateInfo &TI = IA64::getTemplateInfo(Tpl);
  MCInst Slots[3];
  for (unsigned s = 0; s < 3; ++s)
    Slots[s] = makeCanonicalNop(TI.SlotUnits[s]);
  Slots[SlotIdx] = P0.Inst;
  if (P0.IsGenericUnit)
    adaptGenericInstToUnit(Slots[SlotIdx], TI.SlotUnits[SlotIdx], true);
  PendingQueue.pop_front();
  return !emitBundle(static_cast<uint8_t>(Tpl | (EndStop ? 1 : 0)),
                     {Slots[0], Slots[1], Slots[2]}, Loc, Out,
                     /*GenuineCount=*/1, /*AddedNopCount=*/2);
}

bool IA64AsmParser::packFrontOfQueue(MCStreamer &Out, bool ForceDrainAll,
                                     bool TerminateGroupAtEnd) {
  while (!PendingQueue.empty()) {
    if (!ForceDrainAll && PendingQueue.size() < 4)
      break;

    // Never consume the last instruction when !ForceDrainAll so the next
    // incoming instruction can still mark StopAfter on it if a DV occurs.
    size_t MaxConsumable =
        ForceDrainAll ? PendingQueue.size() : (PendingQueue.size() - 1);
    bool Packed = false;

    for (unsigned N = std::min<unsigned>(3, MaxConsumable); N >= 1; --N) {
      bool IsFinalDrain = ForceDrainAll && TerminateGroupAtEnd &&
                          (N == PendingQueue.size());
      if (tryPackN(N, Out, IsFinalDrain)) {
        Packed = true;
        break;
      }
    }
    if (!Packed)
      return true;
  }
  return false;
}

bool IA64AsmParser::emitPendingData(StringRef DirName, OperandVector &Operands,
                                    MCStreamer &Out) {
  flushPendingInstructions(Out);

  unsigned ElemSize = 0;
  bool Unaligned = false, IsStr = false, NullTerm = false;
  bool Ok = isDotlessDataMnemonic(DirName, ElemSize, Unaligned, IsStr, NullTerm);
  (void)Ok;
  assert(Ok && "Unexpected data pseudo-op");

  if (IsStr) {
    for (unsigned i = 2; i < Operands.size(); ++i) {
      StringRef Str = static_cast<IA64Operand &>(*Operands[i]).getToken();
      Out.emitBytes(Str);
      if (NullTerm)
        Out.emitIntValue(0, 1);
    }
    return false;
  }

  // IAS dataN auto-aligns to natural alignment unless `.ua` is specified.
  if (!Unaligned && ElemSize > 1)
    Out.emitValueToAlignment(Align(ElemSize));

  for (unsigned i = 2; i < Operands.size(); ++i) {
    auto &Op = static_cast<IA64Operand &>(*Operands[i]);
    const MCExpr *Expr = Op.getImm();
    if (ElemSize <= 8) {
      int64_t ConstVal = 0;
      if (ElemSize == 4 && IsILP32 && !SuppressW32 &&
          Expr->evaluateAsAbsolute(ConstVal) && !isInt<32>(ConstVal) &&
          !isUInt<32>(ConstVal)) {
        if (Warning(Op.getStartLoc(),
                    "value exceeds 32-bit ILP32 range (-N w32 to suppress)"))
          return true;
      }
      if (IsBigEndianData && Expr->evaluateAsAbsolute(ConstVal)) {
        uint64_t UVal = static_cast<uint64_t>(ConstVal);
        uint8_t Buf[8];
        for (unsigned b = 0; b < ElemSize; ++b)
          Buf[ElemSize - 1 - b] = static_cast<uint8_t>((UVal >> (8 * b)) & 0xFF);
        Out.emitBytes(StringRef(reinterpret_cast<const char *>(Buf), ElemSize));
      } else {
        Out.emitValue(Expr, ElemSize, Op.getStartLoc());
      }
    } else if (ElemSize == 16) {
      Out.emitValue(Expr, 8, Op.getStartLoc());
      Out.emitIntValue(0, 8);
    }
  }
  return false;
}

bool IA64AsmParser::emitPendingReal(StringRef DirName, OperandVector &Operands,
                                    MCStreamer &Out) {
  flushPendingInstructions(Out);

  unsigned ElemSize = 0;
  bool Unaligned = false;
  bool Ok = isDotlessRealMnemonic(DirName, ElemSize, Unaligned);
  (void)Ok;
  assert(Ok && "Unexpected real pseudo-op");

  if (!Unaligned) {
    Align RealAlign =
        (ElemSize == 4) ? Align(4) : ((ElemSize == 8) ? Align(8) : Align(16));
    Out.emitValueToAlignment(RealAlign);
  }
  for (unsigned i = 2; i < Operands.size(); ++i)
    Out.emitBytes(static_cast<IA64Operand &>(*Operands[i]).getToken());
  return false;
}

bool IA64AsmParser::matchAndEmitInstruction(SMLoc IDLoc, unsigned &Opcode,
                                            OperandVector &Operands,
                                            MCStreamer &Out,
                                            uint64_t &ErrorInfo,
                                            bool MatchingInlineAsm) {
  auto &First = static_cast<IA64Operand &>(*Operands[0]);

  // 1. Explicit bundle start `{ [ .tpl ]`.
  if (First.isToken() && First.getToken() == "{") {
    if (InExplicitBundle)
      return Error(IDLoc, "nested explicit bundle '{' is not allowed");
    flushPendingInstructions(Out);
    InExplicitBundle = true;
    ExplicitBundleLoc = IDLoc;
    ExplicitTemplate = -1;
    ExplicitSlots.clear();
    if (Operands.size() >= 2) {
      int64_t TplVal = 0;
      static_cast<IA64Operand &>(*Operands[1])
          .getImm()
          ->evaluateAsAbsolute(TplVal);
      ExplicitTemplate = static_cast<int>(TplVal);
    }
    if (ParsedHasTrailingStop)
      Checker.resetGroup();
    return false;
  }

  // 2. Explicit bundle close `} [ ;; ]`.
  if (First.isToken() && First.getToken() == "}")
    return finishExplicitBundle(IDLoc, ParsedHasTrailingStop, Out);

  // 3. Dotless IAS data pseudo-op (`data4`, `data8`, `data4.ua`, `stringz`)
  //    or empty `#`-disambiguated label line.
  if (First.isToken() && First.getToken() == "__ia64_noop")
    return false;
  if (First.isToken() && First.getToken() == "__ia64_data") {
    StringRef DirName = static_cast<IA64Operand &>(*Operands[1]).getToken();
    return emitPendingData(DirName, Operands, Out);
  }
  if (First.isToken() && First.getToken() == "__ia64_real") {
    StringRef DirName = static_cast<IA64Operand &>(*Operands[1]).getToken();
    return emitPendingReal(DirName, Operands, Out);
  }

  // 4. Match IA-64 instruction via TableGen matcher.
  MCInst Inst;
  FeatureBitset MissingFeatures;
  unsigned MatchResult = MatchInstructionImpl(
      Operands, Inst, ErrorInfo, MissingFeatures, MatchingInlineAsm);

  switch (MatchResult) {
  case Match_Success: {
    if (expandAndFixupInst(Inst, IDLoc))
      return true;
    Opcode = Inst.getOpcode();

    if (MatchingInlineAsm) {
      Out.emitInstruction(Inst, getSTI());
      return false;
    }

    PendingInsn PI;
    PI.Inst = std::move(Inst);
    PI.Loc = IDLoc;
    PI.StopAfter = ParsedHasTrailingStop;
    PI.IsGenericUnit = ParsedIsGenericUnit;

    if (InExplicitBundle) {
      ExplicitSlots.push_back(std::move(PI));
      return false;
    }
    return pushStandaloneInsn(std::move(PI), Out);
  }
  case Match_MissingFeature: {
    std::string Msg = "instruction requires:";
    for (unsigned i = 0; i < MissingFeatures.size(); ++i) {
      if (MissingFeatures[i]) {
        Msg += " ";
        Msg += getSubtargetFeatureName(i);
      }
    }
    return Error(IDLoc, Msg);
  }
  case Match_MnemonicFail: {
    std::string Suggestion =
        IA64MnemonicSpellCheck(First.getToken(), getAvailableFeatures(), 0);
    return Error(IDLoc, "unrecognized instruction mnemonic '" +
                            First.getToken() + "'" + Suggestion);
  }
  case Match_InvalidTiedOperand:
    return Error(IDLoc, "tied operand registers must match");
  default: {
    SMLoc ErrorLoc = IDLoc;
    if (ErrorInfo != ~0ULL) {
      if (ErrorInfo >= Operands.size())
        return Error(IDLoc, "too few operands for instruction");
      ErrorLoc = Operands[ErrorInfo]->getStartLoc();
      if (ErrorLoc == SMLoc())
        ErrorLoc = IDLoc;
    }
    switch (MatchResult) {
    case Match_InvalidSImm1:
      return Error(ErrorLoc, "expected 1-bit signed immediate (-1 or 0)");
    case Match_InvalidSImm8:
      return Error(ErrorLoc, "expected 8-bit signed immediate (-128..127)");
    case Match_InvalidSImm9:
      return Error(ErrorLoc, "expected 9-bit signed immediate (-256..255)");
    case Match_InvalidSImm14:
      return Error(ErrorLoc, "expected 14-bit signed immediate (-8192..8191)");
    case Match_InvalidSImm22:
      return Error(ErrorLoc, "expected 22-bit signed immediate");
    case Match_InvalidUImm2:
      return Error(ErrorLoc, "expected 2-bit unsigned immediate (0..3)");
    case Match_InvalidUImm4:
      return Error(ErrorLoc, "expected 4-bit unsigned immediate (0..15)");
    case Match_InvalidUImm5:
      return Error(ErrorLoc, "expected 5-bit unsigned immediate (0..31)");
    case Match_InvalidUImm6:
      return Error(ErrorLoc, "expected 6-bit unsigned immediate (0..63)");
    case Match_InvalidUImm7:
      return Error(ErrorLoc, "expected 7-bit unsigned immediate (0..127)");
    case Match_InvalidUImm8:
      return Error(ErrorLoc, "expected 8-bit unsigned immediate (0..255)");
    case Match_InvalidUImm9:
      return Error(ErrorLoc, "expected 9-bit unsigned immediate (0..511)");
    case Match_InvalidUImm21:
      return Error(ErrorLoc, "expected 21-bit unsigned immediate");
    case Match_InvalidUImm24:
      return Error(ErrorLoc, "expected 24-bit unsigned immediate");
    case Match_InvalidCount2:
      return Error(ErrorLoc, "expected shift count in range 1..4");
    case Match_InvalidCount2_3:
      return Error(ErrorLoc, "expected parallel shift-add count in range 1..3");
    case Match_InvalidCCount5:
      return Error(ErrorLoc, "expected parallel shift count in range 0..31");
    case Match_InvalidPmpyShrCount:
      return Error(ErrorLoc,
                   "expected pmpyshr2 shift count (0, 7, 15, or 16)");
    case Match_InvalidTFImm5:
      return Error(ErrorLoc, "expected test-feature immediate in range 32..63");
    case Match_InvalidLfetchStride:
      return Error(ErrorLoc,
                   "expected lfetch.count stride in range -1024..1023");
    case Match_InvalidLen4:
      return Error(ErrorLoc, "expected field length in range 1..16");
    case Match_InvalidLen6:
      return Error(ErrorLoc, "expected field length in range 1..64");
    case Match_InvalidInc3:
      return Error(ErrorLoc,
                   "expected fetchadd increment (-16, -8, -4, -1, 1, 4, 8, 16)");
    case Match_InvalidMask17:
      return Error(ErrorLoc, "expected 17-bit predicate mask");
    case Match_InvalidImm44:
      return Error(ErrorLoc,
                   "expected 44-bit rotating predicate immediate (low 16 bits 0)");
    case Match_InvalidImm62:
      return Error(ErrorLoc, "expected 62-bit immediate");
    case Match_InvalidImm64:
      return Error(ErrorLoc, "expected 64-bit immediate or expression");
    case Match_InvalidBrTarget25:
    case Match_InvalidBrTarget64:
      return Error(ErrorLoc, "expected branch target");
    default:
      return Error(ErrorLoc, "invalid operand for instruction");
    }
  }
  }
}

//===----------------------------------------------------------------------===//
// Directive Parsing Helpers (Unwind, Register Stack, Predicates, Data, IAS)
//===----------------------------------------------------------------------===//

bool IA64AsmParser::parseGRNumber(unsigned &RegNum, SMLoc &Loc) {
  MCRegister Reg;
  SMLoc EndLoc;
  Loc = getLoc();
  if (parseRegister(Reg, Loc, EndLoc))
    return true;
  if (Reg < IA64::R0 || Reg > IA64::R127)
    return Error(Loc, "expected general register (r0..r127)");
  RegNum = static_cast<unsigned>(Reg - IA64::R0);
  return false;
}

bool IA64AsmParser::parseBRNumber(unsigned &RegNum, SMLoc &Loc) {
  MCRegister Reg;
  SMLoc EndLoc;
  Loc = getLoc();
  if (parseRegister(Reg, Loc, EndLoc))
    return true;
  if (Reg < IA64::B0 || Reg > IA64::B7)
    return Error(Loc, "expected branch register (b0..b7)");
  RegNum = static_cast<unsigned>(Reg - IA64::B0);
  return false;
}

bool IA64AsmParser::parsePredNumber(unsigned &PredNum, SMLoc &Loc) {
  MCRegister Reg;
  SMLoc EndLoc;
  Loc = getLoc();
  if (parseRegister(Reg, Loc, EndLoc))
    return true;
  if (Reg < IA64::P0 || Reg > IA64::P63)
    return Error(Loc, "expected predicate register (p0..p63)");
  PredNum = static_cast<unsigned>(Reg - IA64::P0);
  return false;
}

bool IA64AsmParser::parseUnwindRegName(std::string &RegName) {
  // Accept `@priunat`, `ar.pfs`, `rp`, `b0`, `pr`, `ar.unat`, `r4`, `f2`, etc.
  if (getLexer().is(AsmToken::At)) {
    getParser().Lex();
    if (!getLexer().is(AsmToken::Identifier))
      return Error(getLoc(), "expected identifier after '@'");
    RegName = ("@" + getTok().getString().lower());
    getParser().Lex();
    return false;
  }
  if (!getLexer().is(AsmToken::Identifier))
    return Error(getLoc(), "expected register name in unwind directive");
  // Resolve `.regstk` aliases if a stacked GR alias is used.
  StringRef Raw = getTok().getString();
  MCRegister Reg = matchNamedRegister(Raw);
  if (Reg >= IA64::R0 && Reg <= IA64::R127 &&
      (Raw.starts_with_insensitive("in") ||
       Raw.starts_with_insensitive("loc") ||
       Raw.starts_with_insensitive("out"))) {
    RegName = "r" + std::to_string(Reg - IA64::R0);
  } else {
    RegName = Raw.lower();
  }
  getParser().Lex();
  return false;
}

bool IA64AsmParser::parseDirectiveMode(BundleMode NewMode) {
  if (InExplicitBundle)
    return Error(getLoc(), "cannot switch bundling mode inside '{ ... }'");
  if (parseDirectiveEOL())
    return true;
  packFrontOfQueue(getParser().getStreamer(), /*ForceDrainAll=*/true,
                   /*TerminateGroupAtEnd=*/true);
  Checker.resetGroup();
  Mode = NewMode;
  return false;
}

bool IA64AsmParser::parseDirectiveTemplate(StringRef DirName, SMLoc Loc) {
  bool ConsumedSplit = false;
  int Tpl = parseTemplateName(DirName, /*AlreadyConsumedDir=*/true,
                              ConsumedSplit);
  if (Tpl < 0)
    return Error(Loc, "unknown bundle template '" + DirName + "'");
  if (ConsumedSplit) {
    getParser().Lex(); // ';'
    getParser().Lex(); // 'i' or 'mi'
  }
  if (!InExplicitBundle)
    return Error(Loc, "bundle template directive must appear inside '{ ... }'");
  if (!ExplicitSlots.empty())
    return Error(Loc, "bundle template directive must precede instructions "
                      "in '{ ... }'");
  ExplicitTemplate = Tpl;
  bool SawStop = false;
  if (consumeTrailingStopAndEOL(SawStop, /*StopBeforeRCurly=*/true))
    return true;
  if (SawStop)
    Checker.resetGroup();
  return false;
}

bool IA64AsmParser::parseDirectiveRegstk() {
  // `.regstk` with no arguments resets all counts to 0.
  if (getLexer().is(AsmToken::EndOfStatement) || getLexer().is(AsmToken::Eof)) {
    RegStkIn = RegStkLoc = RegStkOut = RegStkRot = 0;
    return parseDirectiveEOL();
  }

  int64_t Vals[4] = {0, 0, 0, 0};
  SMLoc Locs[4];
  unsigned Count = 0;
  while (Count < 4) {
    Locs[Count] = getLoc();
    if (getParser().parseAbsoluteExpression(Vals[Count]))
      return true;
    ++Count;
    if (!getLexer().is(AsmToken::Comma))
      break;
    getParser().Lex();
  }
  if (parseDirectiveEOL())
    return true;

  for (unsigned i = 0; i < 4; ++i)
    if (Vals[i] < 0)
      return Error(Locs[i], "'.regstk' counts must be non-negative");
  if (Vals[0] + Vals[1] + Vals[2] > 96)
    return Error(Locs[0], "'.regstk' total (in + loc + out) exceeds 96");
  if ((Vals[3] & 7) != 0 || Vals[3] > 96)
    return Error(Locs[3],
                 "'.regstk' rotating count must be a multiple of 8 <= 96");

  RegStkIn = static_cast<unsigned>(Vals[0]);
  RegStkLoc = static_cast<unsigned>(Vals[1]);
  RegStkOut = static_cast<unsigned>(Vals[2]);
  RegStkRot = static_cast<unsigned>(Vals[3]);
  return false;
}

bool IA64AsmParser::parseDirectiveRot(char Bank) {
  auto &Map = (Bank == 'r') ? RotGRs : (Bank == 'f' ? RotFRs : RotPRs);
  unsigned Limit = (Bank == 'p') ? 48 : 96;
  if (Bank == 'r' && RegStkRot > 0)
    Limit = RegStkRot;
  Map.clear();

  unsigned Cursor = 0;
  while (!getLexer().is(AsmToken::EndOfStatement) &&
         !getLexer().is(AsmToken::Eof)) {
    SMLoc NameLoc = getLoc();
    StringRef Name;
    if (getParser().parseIdentifier(Name))
      return true;
    if (getLexer().is(AsmToken::Hash))
      getParser().Lex(); // Optional '#' suffix (e.g. `.rotp p#[2]`).
    if (!getLexer().is(AsmToken::LBrac))
      return Error(getLoc(), "expected '[' after rotating register array name");
    getParser().Lex();
    int64_t Count = 0;
    SMLoc CntLoc = getLoc();
    if (getParser().parseAbsoluteExpression(Count))
      return true;
    if (Count <= 0)
      return Error(CntLoc, "rotating register array size must be positive");
    if (!getLexer().is(AsmToken::RBrac))
      return Error(getLoc(), "expected ']' after rotating register array size");
    getParser().Lex();

    if (Cursor + static_cast<unsigned>(Count) > Limit)
      return Error(NameLoc, "rotating register allocation exceeds bank limit");
    Map[Name] = {Cursor, static_cast<unsigned>(Count)};
    Cursor += static_cast<unsigned>(Count);

    if (!getLexer().is(AsmToken::Comma))
      break;
    getParser().Lex();
  }
  return parseDirectiveEOL();
}

bool IA64AsmParser::parseDirectivePredRel(StringRef SubMode) {
  std::string RelKind = SubMode.lower();
  if (RelKind.empty()) {
    if (getLexer().is(AsmToken::String)) {
      if (getParser().parseEscapedString(RelKind))
        return true;
      RelKind = StringRef(RelKind).lower();
    } else if (getLexer().is(AsmToken::At)) {
      getParser().Lex();
      if (!getLexer().is(AsmToken::Identifier))
        return Error(getLoc(), "expected relation name after '@'");
      RelKind = getTok().getString().lower();
      getParser().Lex();
    } else {
      return Error(getLoc(),
                   "expected '\"mutex\"', '\"imply\"', or '\"clear\"'");
    }
    if (getLexer().is(AsmToken::Comma))
      getParser().Lex();
  }

  // Parse predicate list (including `p1-p5` ranges).
  SmallVector<unsigned, 8> Preds;
  while (!getLexer().is(AsmToken::EndOfStatement) &&
         !getLexer().is(AsmToken::Eof)) {
    unsigned PStart = 0;
    SMLoc PLoc;
    if (parsePredNumber(PStart, PLoc))
      return true;
    if (getLexer().is(AsmToken::Minus)) {
      getParser().Lex();
      unsigned PEnd = 0;
      SMLoc EndLoc;
      if (parsePredNumber(PEnd, EndLoc))
        return true;
      if (PEnd < PStart)
        return Error(EndLoc, "invalid predicate range");
      for (unsigned p = PStart; p <= PEnd; ++p)
        Preds.push_back(p);
    } else {
      Preds.push_back(PStart);
    }
    if (!getLexer().is(AsmToken::Comma))
      break;
    getParser().Lex();
  }
  if (parseDirectiveEOL())
    return true;

  if (RelKind == "mutex") {
    for (size_t i = 0; i < Preds.size(); ++i)
      for (size_t j = i + 1; j < Preds.size(); ++j)
        Checker.addPredMutex(Preds[i], Preds[j]);
  } else if (RelKind == "imply") {
    if (Preds.size() != 2)
      return Error(getLoc(), "'.pred.rel \"imply\"' requires 2 predicates");
    Checker.addPredImply(Preds[0], Preds[1]);
  } else if (RelKind == "clear") {
    if (Preds.empty())
      Checker.clearPredRelations();
    else
      for (unsigned P : Preds)
        Checker.clearPredRelationsFor(P);
  } else {
    return Error(getLoc(), "unknown '.pred.rel' relation '" + RelKind + "'");
  }
  return false;
}

bool IA64AsmParser::parseDirectivePredSafeAcrossCalls() {
  while (!getLexer().is(AsmToken::EndOfStatement) &&
         !getLexer().is(AsmToken::Eof)) {
    unsigned P = 0;
    SMLoc Loc;
    if (parsePredNumber(P, Loc))
      return true;
    if (getLexer().is(AsmToken::Minus)) {
      getParser().Lex();
      unsigned PEnd = 0;
      if (parsePredNumber(PEnd, Loc))
        return true;
    }
    if (!getLexer().is(AsmToken::Comma))
      break;
    getParser().Lex();
  }
  return parseDirectiveEOL();
}

bool IA64AsmParser::parseDirectiveProc() {
  packFrontOfQueue(getParser().getStreamer(), /*ForceDrainAll=*/true,
                   /*TerminateGroupAtEnd=*/true);
  Checker.resetAll();

  MCStreamer &Out = getParser().getStreamer();
  SmallVector<MCSymbol *, 4> Syms;
  while (!getLexer().is(AsmToken::EndOfStatement) &&
         !getLexer().is(AsmToken::Eof)) {
    StringRef Name;
    SMLoc EndLoc;
    if (parseSymbolNameWithHash(Name, EndLoc))
      return true;
    if (IASMode && isCOFF() && !Name.starts_with(".")) {
      if (COFFGlobalSyms.contains(Name) || COFFFuncSyms.contains(Name)) {
        // Global or `@function`-typed proc: split into `.Name` code entry and
        // `.rdata` Plabel `Name` (Windows IA-64 COFF ABI).
        COFFFuncSyms.insert(Name);
        ActiveIASProcNames[Name.lower()] = Name.str();
        MCSymbol *CodeSym = getContext().getOrCreateSymbol(("." + Name).str());
        if (COFFGlobalSyms.contains(Name))
          Out.emitSymbolAttribute(CodeSym, MCSA_Global);
        Syms.push_back(CodeSym);
      } else {
        // Defer dual-symbol split until `.global Name` appears (or keep as a
        // plain local code label for SEH funclets like `__filter$LN8.*`).
        DeferredIASProcNames.insert(Name);
        Syms.push_back(getContext().getOrCreateSymbol(Name));
      }
    } else {
      Syms.push_back(getContext().getOrCreateSymbol(Name));
    }
    if (!getLexer().is(AsmToken::Comma))
      break;
    getParser().Lex();
  }
  if (parseDirectiveEOL())
    return true;

  getTargetStreamer().emitProc(Syms);
  return false;
}

bool IA64AsmParser::parseDirectiveEndp() {
  packFrontOfQueue(getParser().getStreamer(), /*ForceDrainAll=*/true,
                   /*TerminateGroupAtEnd=*/true);
  Checker.resetAll();

  SmallVector<MCSymbol *, 4> Syms;
  while (!getLexer().is(AsmToken::EndOfStatement) &&
         !getLexer().is(AsmToken::Eof)) {
    StringRef Name;
    SMLoc EndLoc;
    if (parseSymbolNameWithHash(Name, EndLoc))
      return true;
    if (IASMode && isCOFF() && !Name.starts_with(".") &&
        ActiveIASProcNames.contains(Name.lower())) {
      Syms.push_back(getContext().getOrCreateSymbol(("." + Name).str()));
      ActiveIASProcNames.erase(Name.lower());
    } else {
      if (IASMode && isCOFF())
        DeferredIASProcNames.erase(Name);
      Syms.push_back(getContext().getOrCreateSymbol(Name));
    }
    if (!getLexer().is(AsmToken::Comma))
      break;
    getParser().Lex();
  }
  if (Syms.empty() && IASMode && isCOFF()) {
    ActiveIASProcNames.clear();
    DeferredIASProcNames.clear();
  }
  if (parseDirectiveEOL())
    return true;

  // Clear register-stack aliases at procedure end so stale inN/locN/outN
  // bindings from one procedure cannot leak into subsequent procedures.
  RegStkIn = RegStkLoc = RegStkOut = RegStkRot = 0;

  getTargetStreamer().emitEndp(Syms);
  return false;
}

bool IA64AsmParser::parseDirectiveSymAttr(MCSymbolAttr Attr) {
  MCStreamer &Out = getParser().getStreamer();
  while (true) {
    StringRef Name;
    SMLoc EndLoc;
    if (parseSymbolNameWithHash(Name, EndLoc))
      return true;
    MCSymbol *Sym = getContext().getOrCreateSymbol(Name);
    Out.emitSymbolAttribute(Sym, Attr);
    if (IASMode && isCOFF() && Attr == MCSA_Global && !Name.starts_with(".")) {
      COFFGlobalSyms.insert(Name);
      if (DeferredIASProcNames.erase(Name)) {
        // `.global foo` appeared right after `.proc foo` (before `foo:`):
        // promote the active procedure to dual-symbol `.foo` + `foo` Plabel.
        COFFFuncSyms.insert(Name);
        ActiveIASProcNames[Name.lower()] = Name.str();
        MCSymbol *CodeSym = getContext().getOrCreateSymbol(("." + Name).str());
        Out.emitSymbolAttribute(CodeSym, MCSA_Global);
        getTargetStreamer().promoteProcSymbol(Sym, CodeSym);
      } else if (ActiveIASProcNames.contains(Name.lower())) {
        MCSymbol *CodeSym = getContext().getOrCreateSymbol(("." + Name).str());
        Out.emitSymbolAttribute(CodeSym, MCSA_Global);
      }
    }
    if (!getLexer().is(AsmToken::Comma))
      break;
    getParser().Lex();
  }
  return parseDirectiveEOL();
}

bool IA64AsmParser::parseDirectiveData(unsigned ElemSize, bool Unaligned) {
  MCStreamer &Out = getParser().getStreamer();
  if (!Unaligned && ElemSize > 1)
    Out.emitValueToAlignment(Align(ElemSize));

  while (true) {
    SMLoc ExprLoc = getLoc();
    const MCExpr *Expr = nullptr;
    if (getParser().parseExpression(Expr))
      return true;
    if (ElemSize <= 8) {
      int64_t ConstVal = 0;
      if (ElemSize == 4 && IsILP32 && !SuppressW32 &&
          Expr->evaluateAsAbsolute(ConstVal) && !isInt<32>(ConstVal) &&
          !isUInt<32>(ConstVal)) {
        if (Warning(ExprLoc,
                    "value exceeds 32-bit ILP32 range (-N w32 to suppress)"))
          return true;
      }
      if (IsBigEndianData && Expr->evaluateAsAbsolute(ConstVal)) {
        uint64_t UVal = static_cast<uint64_t>(ConstVal);
        uint8_t Buf[8];
        for (unsigned b = 0; b < ElemSize; ++b)
          Buf[ElemSize - 1 - b] = static_cast<uint8_t>((UVal >> (8 * b)) & 0xFF);
        Out.emitBytes(StringRef(reinterpret_cast<const char *>(Buf), ElemSize));
      } else {
        Out.emitValue(Expr, ElemSize, ExprLoc);
      }
    } else if (ElemSize == 16) {
      Out.emitValue(Expr, 8, ExprLoc);
      Out.emitIntValue(0, 8);
    }
    if (!getLexer().is(AsmToken::Comma))
      break;
    getParser().Lex();
  }
  return parseDirectiveEOL();
}

bool IA64AsmParser::parseDirectiveReal(unsigned ElemSize, bool Unaligned) {
  MCStreamer &Out = getParser().getStreamer();
  if (!Unaligned) {
    Align RealAlign =
        (ElemSize == 4) ? Align(4) : ((ElemSize == 8) ? Align(8) : Align(16));
    Out.emitValueToAlignment(RealAlign);
  }
  while (true) {
    std::string Bytes;
    if (parseRealValueBytes(ElemSize, Bytes))
      return true;
    Out.emitBytes(Bytes);
    if (!getLexer().is(AsmToken::Comma))
      break;
    getParser().Lex();
  }
  return parseDirectiveEOL();
}

static bool isIA64COFFShortDataSection(StringRef SecName) {
  auto Matches = [&](StringRef Base) {
    return SecName == Base ||
           (SecName.starts_with(Base) && SecName[Base.size()] == '$');
  };
  return Matches(".sdata") || Matches(".sbss") || Matches(".srdata");
}

static unsigned getIA64COFFXDataSectionChars(StringRef SecName) {
  unsigned Chars =
      COFF::IMAGE_SCN_CNT_INITIALIZED_DATA | COFF::IMAGE_SCN_MEM_READ;
  if (isIA64COFFShortDataSection(SecName)) {
    Chars |= COFF::IMAGE_SCN_GPREL;
    if (SecName == ".sdata" || SecName.starts_with(".sdata$") ||
        SecName == ".sbss" || SecName.starts_with(".sbss$"))
      Chars |= COFF::IMAGE_SCN_MEM_WRITE;
  }
  return Chars;
}

bool IA64AsmParser::parseDirectiveXReal(unsigned ElemSize, bool Unaligned) {
  StringRef SecName;
  if (getLexer().is(AsmToken::String)) {
    std::string Unquoted;
    if (getParser().parseEscapedString(Unquoted))
      return true;
    SecName = getContext().allocateString(Unquoted);
  } else if (getParser().parseIdentifier(SecName)) {
    return true;
  }
  if (getLexer().is(AsmToken::Hash))
    getParser().Lex();
  if (!getLexer().is(AsmToken::Comma))
    return Error(getLoc(), "expected ',' after section name in '.xreal'");
  getParser().Lex();

  auto AliasIt = SectionAliases.find(SecName);
  if (AliasIt != SectionAliases.end())
    SecName = AliasIt->second;

  MCStreamer &Out = getParser().getStreamer();
  MCSection *Sec = nullptr;
  if (isCOFF()) {
    Sec = getContext().getCOFFSection(SecName,
                                      getIA64COFFXDataSectionChars(SecName));
  } else {
    Sec = getContext().getELFSection(SecName, ELF::SHT_PROGBITS,
                                     ELF::SHF_ALLOC);
  }
  Out.pushSection();
  Out.switchSection(Sec);
  bool Err = parseDirectiveReal(ElemSize, Unaligned);
  Out.popSection();
  return Err;
}

bool IA64AsmParser::parseDirectiveShortSection(StringRef Dir) {
  if (parseDirectiveEOL())
    return true;
  MCStreamer &Out = getParser().getStreamer();
  flushPendingInstructions(Out);
  MCSection *Sec = nullptr;
  if (isCOFF()) {
    if (Dir == ".sdata") {
      Sec = getContext().getCOFFSection(
          ".sdata", COFF::IMAGE_SCN_CNT_INITIALIZED_DATA |
                        COFF::IMAGE_SCN_MEM_READ | COFF::IMAGE_SCN_MEM_WRITE |
                        COFF::IMAGE_SCN_GPREL);
    } else if (Dir == ".sbss") {
      Sec = getContext().getCOFFSection(
          ".sbss", COFF::IMAGE_SCN_CNT_UNINITIALIZED_DATA |
                       COFF::IMAGE_SCN_MEM_READ | COFF::IMAGE_SCN_MEM_WRITE |
                       COFF::IMAGE_SCN_GPREL);
    } else if (Dir == ".srdata" || Dir == ".srodata") {
      Sec = getContext().getCOFFSection(
          ".srdata", COFF::IMAGE_SCN_CNT_INITIALIZED_DATA |
                         COFF::IMAGE_SCN_MEM_READ | COFF::IMAGE_SCN_GPREL);
    } else {
      Sec = getContext().getCOFFSection(
          ".rdata", COFF::IMAGE_SCN_CNT_INITIALIZED_DATA |
                        COFF::IMAGE_SCN_MEM_READ);
    }
  } else {
    if (Dir == ".sdata") {
      Sec = getContext().getELFSection(
          ".sdata", ELF::SHT_PROGBITS,
          ELF::SHF_ALLOC | ELF::SHF_WRITE | ELF::SHF_IA_64_SHORT);
    } else if (Dir == ".sbss") {
      Sec = getContext().getELFSection(
          ".sbss", ELF::SHT_NOBITS,
          ELF::SHF_ALLOC | ELF::SHF_WRITE | ELF::SHF_IA_64_SHORT);
    } else if (Dir == ".srdata" || Dir == ".srodata") {
      Sec = getContext().getELFSection(
          Dir, ELF::SHT_PROGBITS, ELF::SHF_ALLOC | ELF::SHF_IA_64_SHORT);
    } else {
      Sec = getContext().getELFSection(".rodata", ELF::SHT_PROGBITS,
                                       ELF::SHF_ALLOC);
    }
  }
  Out.switchSection(Sec);
  Checker.resetAll();
  return false;
}

bool IA64AsmParser::parseDirectiveXData(unsigned ElemSize, bool Unaligned,
                                        bool IsString, bool NullTerm) {
  StringRef SecName;
  if (getLexer().is(AsmToken::String)) {
    std::string Unquoted;
    if (getParser().parseEscapedString(Unquoted))
      return true;
    SecName = getContext().allocateString(Unquoted);
  } else if (getParser().parseIdentifier(SecName)) {
    return true;
  }
  if (getLexer().is(AsmToken::Hash))
    getParser().Lex();
  if (!getLexer().is(AsmToken::Comma))
    return Error(getLoc(), "expected ',' after section name in '.xdata'");
  getParser().Lex();

  auto AliasIt = SectionAliases.find(SecName);
  if (AliasIt != SectionAliases.end())
    SecName = AliasIt->second;

  MCStreamer &Out = getParser().getStreamer();
  MCSection *Sec = nullptr;
  if (isCOFF()) {
    Sec = getContext().getCOFFSection(SecName,
                                      getIA64COFFXDataSectionChars(SecName));
  } else {
    Sec = getContext().getELFSection(SecName, ELF::SHT_PROGBITS,
                                     ELF::SHF_ALLOC);
  }
  Out.pushSection();
  Out.switchSection(Sec);

  bool Err = false;
  if (IsString)
    Err = parseDirectiveString(NullTerm);
  else
    Err = parseDirectiveData(ElemSize, Unaligned);

  Out.popSection();
  return Err;
}

bool IA64AsmParser::parseDirectiveString(bool NullTerm) {
  MCStreamer &Out = getParser().getStreamer();
  while (true) {
    if (!getLexer().is(AsmToken::String))
      return Error(getLoc(), "expected string literal");
    std::string Data;
    if (getParser().parseEscapedString(Data))
      return true;
    Out.emitBytes(Data);
    if (NullTerm)
      Out.emitIntValue(0, 1);
    if (!getLexer().is(AsmToken::Comma))
      break;
    getParser().Lex();
  }
  return parseDirectiveEOL();
}

bool IA64AsmParser::parseDirectiveSectionIAS() {
  // Handle IAS-style `.section name, "flags", "progbits"|"nobits" [, entsize]`
  // and IAS COFF COMDAT `.section name = "flags", "comdat" [, assoc_sec]`,
  // plus short data `"s"` flag on both COFF and ELF.
  StringRef SecName;
  if (getLexer().is(AsmToken::String)) {
    std::string Unquoted;
    if (getParser().parseEscapedString(Unquoted))
      return true;
    SecName = getContext().allocateString(Unquoted);
  } else {
    // Support dotted/hyphenated/??. section names (e.g. `.text-foo`,
    // `.rodata.str1.1`, `??.pdata`, `??.test_seh`, `.extra#`).
    std::string NameBuf;
    while (!getLexer().is(AsmToken::Comma) &&
           !getLexer().is(AsmToken::Equal) &&
           !getLexer().is(AsmToken::EndOfStatement) &&
           !getLexer().is(AsmToken::Eof)) {
      if (getLexer().is(AsmToken::Hash)) {
        getParser().Lex();
        break;
      }
      NameBuf += getTok().getString();
      getParser().Lex();
    }
    if (NameBuf.empty())
      return Error(getLoc(), "expected section name in '.section' directive");
    SecName = getContext().allocateString(NameBuf);
  }

  std::string FlagsStr;
  std::string TypeStr = "progbits";
  std::string AssocSecName;
  unsigned EntrySize = 0;
  bool IsEqualSyntax = getLexer().is(AsmToken::Equal);
  if (IsEqualSyntax || getLexer().is(AsmToken::Comma)) {
    getParser().Lex();
    if (getLexer().is(AsmToken::String)) {
      if (getParser().parseEscapedString(FlagsStr))
        return true;
    } else if (getLexer().is(AsmToken::Identifier)) {
      FlagsStr = getTok().getString().str();
      getParser().Lex();
    }
    if (getLexer().is(AsmToken::Comma)) {
      getParser().Lex();
      if (getLexer().is(AsmToken::String)) {
        if (getParser().parseEscapedString(TypeStr))
          return true;
      } else if (getLexer().is(AsmToken::At)) {
        getParser().Lex();
        if (getLexer().is(AsmToken::Identifier)) {
          TypeStr = getTok().getString().lower();
          getParser().Lex();
        }
      } else if (getLexer().is(AsmToken::Identifier)) {
        TypeStr = getTok().getString().lower();
        getParser().Lex();
      }
      // Optional 4th argument: associative/COMDAT key symbol or section name
      // for COFF, or entry size for ELF SHF_MERGE sections.
      auto isCOFFComdatType = [](StringRef T) {
        return T.equals_insensitive("comdat") ||
               T.equals_insensitive("associative") ||
               T.equals_insensitive("discard") ||
               T.equals_insensitive("one_only") ||
               T.equals_insensitive("same_size") ||
               T.equals_insensitive("largest") ||
               T.equals_insensitive("newest") ||
               T.equals_insensitive("no_duplicates");
      };
      if (getLexer().is(AsmToken::Comma)) {
        getParser().Lex();
        if (isCOFFComdatType(TypeStr)) {
          if (getLexer().is(AsmToken::String)) {
            if (getParser().parseEscapedString(AssocSecName))
              return true;
          } else {
            while (!getLexer().is(AsmToken::Comma) &&
                   !getLexer().is(AsmToken::EndOfStatement) &&
                   !getLexer().is(AsmToken::Eof)) {
              AssocSecName += getTok().getString();
              getParser().Lex();
            }
          }
        } else {
          int64_t EntVal = 0;
          SMLoc EntLoc = getLoc();
          if (getParser().parseAbsoluteExpression(EntVal))
            return true;
          if (EntVal < 0)
            return Error(EntLoc, "section entry size must be non-negative");
          EntrySize = static_cast<unsigned>(EntVal);
        }
      }
    }
  }
  if (parseDirectiveEOL())
    return true;

  bool IsNoBits = StringRef(TypeStr).equals_insensitive("nobits");
  MCStreamer &Out = getParser().getStreamer();

  // Resolve `.secalias` mappings if present.
  auto AliasIt = SectionAliases.find(SecName);
  if (AliasIt != SectionAliases.end())
    SecName = AliasIt->second;

  if (isCOFF()) {
    unsigned Chars = COFF::IMAGE_SCN_MEM_READ;
    bool IsCode = false;
    bool IsWrite = false;
    bool IsShort = false;
    for (char C : FlagsStr) {
      if (C == 'x')
        IsCode = true;
      else if (C == 'w')
        IsWrite = true;
      else if (C == 's')
        IsShort = true;
      else if (C == 'b')
        IsNoBits = true;
    }
    if (IsCode)
      Chars |= COFF::IMAGE_SCN_CNT_CODE | COFF::IMAGE_SCN_MEM_EXECUTE;
    else if (IsNoBits)
      Chars |= COFF::IMAGE_SCN_CNT_UNINITIALIZED_DATA;
    else
      Chars |= COFF::IMAGE_SCN_CNT_INITIALIZED_DATA;
    if (IsWrite)
      Chars |= COFF::IMAGE_SCN_MEM_WRITE;
    // For IAS COFF COMDAT sections (`.section ??.pdata = "aA", "comdat",
    // .pdata` or `.section ??.fn = "axD", "comdat"`), map synthetic `??.`
    // section aliases to their base COFF section name.
    StringRef FinalSecName = SecName;
    if (IsEqualSyntax || StringRef(TypeStr).equals_insensitive("comdat")) {
      if (!AssocSecName.empty())
        FinalSecName = getContext().allocateString(AssocSecName);
      else if (FinalSecName.starts_with("??."))
        FinalSecName = IsCode ? ".text" : ".rdata";
    }
    if (IsShort || isIA64COFFShortDataSection(FinalSecName))
      Chars |= COFF::IMAGE_SCN_GPREL;

    int COFFComdatSel = 0;
    if (StringRef(TypeStr).equals_insensitive("associative"))
      COFFComdatSel = COFF::IMAGE_COMDAT_SELECT_ASSOCIATIVE;
    else if (StringRef(TypeStr).equals_insensitive("discard"))
      COFFComdatSel = COFF::IMAGE_COMDAT_SELECT_ANY;
    else if (StringRef(TypeStr).equals_insensitive("one_only"))
      COFFComdatSel = COFF::IMAGE_COMDAT_SELECT_NODUPLICATES;
    else if (StringRef(TypeStr).equals_insensitive("no_duplicates"))
      COFFComdatSel = COFF::IMAGE_COMDAT_SELECT_NODUPLICATES;
    else if (StringRef(TypeStr).equals_insensitive("same_size"))
      COFFComdatSel = COFF::IMAGE_COMDAT_SELECT_SAME_SIZE;
    else if (StringRef(TypeStr).equals_insensitive("largest"))
      COFFComdatSel = COFF::IMAGE_COMDAT_SELECT_LARGEST;
    else if (StringRef(TypeStr).equals_insensitive("newest"))
      COFFComdatSel = COFF::IMAGE_COMDAT_SELECT_NEWEST;

    MCSection *Sec = nullptr;
    if (COFFComdatSel != 0 && !AssocSecName.empty()) {
      Chars |= COFF::IMAGE_SCN_LNK_COMDAT;
      Sec = getContext().getCOFFSection(FinalSecName, Chars, AssocSecName,
                                        COFFComdatSel);
    } else {
      Sec = getContext().getCOFFSection(FinalSecName, Chars);
    }
    if (Chars & COFF::IMAGE_SCN_MEM_EXECUTE)
      Sec->ensureMinAlignment(Align(16));
    Out.switchSection(Sec);
  } else {
    unsigned Flags = 0;
    for (char C : FlagsStr) {
      switch (C) {
      case 'a':
        Flags |= ELF::SHF_ALLOC;
        break;
      case 'w':
        Flags |= ELF::SHF_WRITE;
        break;
      case 'x':
        Flags |= ELF::SHF_EXECINSTR;
        break;
      case 's':
        Flags |= ELF::SHF_IA_64_SHORT;
        break;
      case 'M':
        Flags |= ELF::SHF_MERGE;
        break;
      case 'S':
        Flags |= ELF::SHF_STRINGS;
        break;
      case 'T':
        Flags |= ELF::SHF_TLS;
        break;
      default:
        break;
      }
    }
    unsigned Type = IsNoBits ? ELF::SHT_NOBITS : ELF::SHT_PROGBITS;
    MCSection *Sec =
        getContext().getELFSection(SecName, Type, Flags, EntrySize);
    if (Flags & ELF::SHF_EXECINSTR)
      Sec->ensureMinAlignment(Align(16));
    Out.switchSection(Sec);
  }
  Checker.resetAll();
  return false;
}

bool IA64AsmParser::parseDirectiveTypeIAS() {
  StringRef SymName;
  SMLoc EndLoc;
  if (parseSymbolNameWithHash(SymName, EndLoc))
    return true;
  if (!getLexer().is(AsmToken::Comma))
    return Error(getLoc(), "expected ',' in '.type' directive");
  getParser().Lex();

  std::string TypeName;
  if (getLexer().is(AsmToken::At)) {
    getParser().Lex();
    if (!getLexer().is(AsmToken::Identifier))
      return Error(getLoc(), "expected type name after '@'");
    TypeName = getTok().getString().lower();
    getParser().Lex();
  } else if (getLexer().is(AsmToken::String)) {
    if (getParser().parseEscapedString(TypeName))
      return true;
    TypeName = StringRef(TypeName).lower();
  } else if (getLexer().is(AsmToken::Identifier)) {
    TypeName = getTok().getString().lower();
    getParser().Lex();
  } else {
    return Error(getLoc(), "expected symbol type in '.type' directive");
  }
  if (parseDirectiveEOL())
    return true;

  MCSymbol *Sym = getContext().getOrCreateSymbol(SymName);
  if (isELF()) {
    if (TypeName == "function")
      getParser().getStreamer().emitSymbolAttribute(Sym, MCSA_ELF_TypeFunction);
    else if (TypeName == "object")
      getParser().getStreamer().emitSymbolAttribute(Sym, MCSA_ELF_TypeObject);
    else if (TypeName == "tls_object")
      getParser().getStreamer().emitSymbolAttribute(Sym, MCSA_ELF_TypeTLS);
    else if (TypeName == "common")
      getParser().getStreamer().emitSymbolAttribute(Sym, MCSA_ELF_TypeCommon);
    else if (TypeName == "notype")
      getParser().getStreamer().emitSymbolAttribute(Sym, MCSA_ELF_TypeNoType);
    else if (TypeName == "gnu_indirect_function")
      getParser().getStreamer().emitSymbolAttribute(Sym,
                                                    MCSA_ELF_TypeIndFunction);
    else if (TypeName == "gnu_unique_object")
      getParser().getStreamer().emitSymbolAttribute(
          Sym, MCSA_ELF_TypeGnuUniqueObject);
  } else if (IASMode && isCOFF() && TypeName == "function" &&
             !SymName.starts_with(".")) {
    // In IAS Windows COFF mode, `.type sym, @function` marks `sym` as a
    // function descriptor (Plabel) whose code entry point is `.sym`. Do NOT
    // eagerly emit `MCSA_Global` on `.sym` for externals, so Plabel-only refs
    // (such as `.personality ext_handler`) never create phantom `.ext_handler`
    // undefined symbols.
    COFFFuncSyms.insert(SymName);
    if (DeferredIASProcNames.erase(SymName)) {
      ActiveIASProcNames[SymName.lower()] = SymName.str();
      MCSymbol *CodeSym = getContext().getOrCreateSymbol(("." + SymName).str());
      if (COFFGlobalSyms.contains(SymName))
        getParser().getStreamer().emitSymbolAttribute(CodeSym, MCSA_Global);
      getTargetStreamer().promoteProcSymbol(Sym, CodeSym);
    }
  }
  return false;
}

bool IA64AsmParser::parseDirectiveCommon(bool IsLocal) {
  StringRef Name;
  SMLoc EndLoc;
  if (parseSymbolNameWithHash(Name, EndLoc))
    return true;
  if (!getLexer().is(AsmToken::Comma))
    return Error(getLoc(), "expected ',' after symbol name");
  getParser().Lex();

  int64_t Size = 0;
  SMLoc SizeLoc = getLoc();
  if (getParser().parseAbsoluteExpression(Size))
    return true;
  if (Size < 0)
    return Error(SizeLoc, "common symbol size must be non-negative");

  int64_t Alignment = 1;
  if (getLexer().is(AsmToken::Comma)) {
    getParser().Lex();
    SMLoc AlignLoc = getLoc();
    if (getParser().parseAbsoluteExpression(Alignment))
      return true;
    if (Alignment <= 0 || !isPowerOf2_64(static_cast<uint64_t>(Alignment)))
      return Error(AlignLoc, "alignment must be a positive power of two");
  }
  if (parseDirectiveEOL())
    return true;

  MCSymbol *Sym = getContext().getOrCreateSymbol(Name);
  MCStreamer &Out = getParser().getStreamer();
  if (IsLocal)
    Out.emitLocalCommonSymbol(Sym, static_cast<uint64_t>(Size),
                              Align(static_cast<uint64_t>(Alignment)));
  else
    Out.emitCommonSymbol(Sym, static_cast<uint64_t>(Size),
                         Align(static_cast<uint64_t>(Alignment)));
  return false;
}

bool IA64AsmParser::parseDirectiveAlias() {
  StringRef AliasName;
  SMLoc EndLoc;
  if (parseSymbolNameWithHash(AliasName, EndLoc))
    return true;
  if (!getLexer().is(AsmToken::Comma))
    return Error(getLoc(), "expected ',' in '.alias' directive");
  getParser().Lex();
  if (!getLexer().is(AsmToken::String))
    return Error(getLoc(), "expected quoted external name in '.alias'");
  std::string ExtName;
  if (getParser().parseEscapedString(ExtName))
    return true;
  if (parseDirectiveEOL())
    return true;
  SymbolAliases[AliasName] = std::move(ExtName);
  return false;
}

bool IA64AsmParser::parseDirectiveRadix() {
  // IAS `.radix C|D|H|O|B` (or numeric 10|16|8|2), or bare `.radix` to pop
  // the previous radix from the stack.
  if (getLexer().is(AsmToken::EndOfStatement) || getLexer().is(AsmToken::Eof)) {
    if (parseDirectiveEOL())
      return true;
    if (!RadixStack.empty()) {
      std::tie(CurRadix, CurLexMasm) = RadixStack.pop_back_val();
    } else {
      CurRadix = 10;
      CurLexMasm = false;
    }
    getLexer().setLexMasmIntegers(CurLexMasm);
    getLexer().setMasmDefaultRadix(CurRadix);
    getLexer().useMasmDefaultRadix(CurLexMasm && CurRadix != 10);
    return false;
  }

  unsigned Radix = 10;
  bool UseMasm = true;
  SMLoc ArgLoc = getLoc();
  if (getLexer().is(AsmToken::Identifier)) {
    std::string Kind = getTok().getString().lower();
    getParser().Lex();
    if (Kind == "c") {
      Radix = 10;
      UseMasm = false;
    } else if (Kind == "d" || Kind == "dec" || Kind == "decimal") {
      Radix = 10;
    } else if (Kind == "h" || Kind == "hex" || Kind == "hexadecimal") {
      Radix = 16;
    } else if (Kind == "o" || Kind == "q" || Kind == "oct" || Kind == "octal") {
      Radix = 8;
    } else if (Kind == "b" || Kind == "bin" || Kind == "binary") {
      Radix = 2;
    } else {
      return Error(ArgLoc,
                   "expected radix 'C', 'D', 'H', 'O', or 'B' in '.radix'");
    }
  } else {
    int64_t Val = 0;
    if (getParser().parseAbsoluteExpression(Val))
      return true;
    if (Val != 2 && Val != 8 && Val != 10 && Val != 16)
      return Error(ArgLoc, "'.radix' value must be 2, 8, 10, or 16");
    Radix = static_cast<unsigned>(Val);
  }
  if (parseDirectiveEOL())
    return true;

  RadixStack.emplace_back(CurRadix, CurLexMasm);
  CurRadix = Radix;
  CurLexMasm = UseMasm;
  getLexer().setLexMasmIntegers(CurLexMasm);
  getLexer().setMasmDefaultRadix(CurRadix);
  // Keep `0x...` hex prefixes working under C/decimal radix; enable MASM
  // default radix only for non-decimal default radices (H/O/B).
  getLexer().useMasmDefaultRadix(CurLexMasm && CurRadix != 10);
  return false;
}

bool IA64AsmParser::parseDirectiveSecAlias() {
  // IAS `.secalias alias_name, "real_section_name"`.
  std::string AliasName;
  if (getLexer().is(AsmToken::String)) {
    if (getParser().parseEscapedString(AliasName))
      return true;
  } else {
    while (!getLexer().is(AsmToken::Comma) &&
           !getLexer().is(AsmToken::EndOfStatement) &&
           !getLexer().is(AsmToken::Eof)) {
      if (getLexer().is(AsmToken::Hash)) {
        getParser().Lex();
        break;
      }
      AliasName += getTok().getString();
      getParser().Lex();
    }
  }
  if (AliasName.empty())
    return Error(getLoc(), "expected section alias name in '.secalias'");
  if (!getLexer().is(AsmToken::Comma))
    return Error(getLoc(), "expected ',' in '.secalias' directive");
  getParser().Lex();

  std::string RealName;
  if (getLexer().is(AsmToken::String)) {
    if (getParser().parseEscapedString(RealName))
      return true;
  } else {
    while (!getLexer().is(AsmToken::EndOfStatement) &&
           !getLexer().is(AsmToken::Eof)) {
      RealName += getTok().getString();
      getParser().Lex();
    }
  }
  if (RealName.empty())
    return Error(getLoc(), "expected target section name in '.secalias'");
  if (parseDirectiveEOL())
    return true;

  SectionAliases[AliasName] = RealName;
  return false;
}

//===----------------------------------------------------------------------===//
// Unwind Directive Handlers (IA64TargetStreamer Contract)
//===----------------------------------------------------------------------===//

bool IA64AsmParser::parseDirectivePrologue() {
  uint32_t Mask = 0;
  int32_t GrSave = -1;
  if (!getLexer().is(AsmToken::EndOfStatement) &&
      !getLexer().is(AsmToken::Eof)) {
    int64_t MaskVal = 0;
    if (getParser().parseAbsoluteExpression(MaskVal))
      return true;
    Mask = static_cast<uint32_t>(MaskVal);
    if (getLexer().is(AsmToken::Comma)) {
      getParser().Lex();
      // Accept both IAS/GAS register syntax (`.prologue 12, r32`) and GCC
      // integer syntax (`.prologue 12, 32`).
      MCRegister Reg;
      SMLoc RegS, RegE;
      if (tryParseRegister(Reg, RegS, RegE).isSuccess()) {
        if (Reg < IA64::R0 || Reg > IA64::R127)
          return Error(RegS, "expected general register (r0..r127)");
        GrSave = static_cast<int32_t>(Reg - IA64::R0);
      } else {
        int64_t RegNumVal = 0;
        SMLoc NumLoc = getLoc();
        if (getParser().parseAbsoluteExpression(RegNumVal))
          return true;
        if (RegNumVal < 0 || RegNumVal > 127)
          return Error(NumLoc, "'.prologue' GR save register must be 0..127");
        GrSave = static_cast<int32_t>(RegNumVal);
      }
    }
  }
  if (parseDirectiveEOL())
    return true;
  getTargetStreamer().emitUnwindPrologue(Mask, GrSave);
  return false;
}

bool IA64AsmParser::parseDirectiveBody() {
  if (parseDirectiveEOL())
    return true;
  getTargetStreamer().emitUnwindBody();
  return false;
}

bool IA64AsmParser::parseDirectiveSave() {
  std::string RegName;
  if (parseUnwindRegName(RegName))
    return true;
  if (!getLexer().is(AsmToken::Comma))
    return Error(getLoc(), "expected ',' in '.save' directive");
  getParser().Lex();

  // Second operand is usually a GR (e.g. `.save ar.pfs, r35`), or occasionally
  // a branch register (e.g. `.save rp, b0`).
  MCRegister TargetReg;
  SMLoc RegS, RegE;
  uint64_t SlotOffset = InExplicitBundle ? ExplicitSlots.size() : 0;
  if (tryParseRegister(TargetReg, RegS, RegE).isSuccess()) {
    if (getLexer().is(AsmToken::Comma)) {
      getParser().Lex();
      StringRef TagName;
      SMLoc TagEnd;
      if (parseSymbolNameWithHash(TagName, TagEnd))
        return true;
    }
    if (parseDirectiveEOL())
      return true;
    if (TargetReg >= IA64::R0 && TargetReg <= IA64::R127) {
      getTargetStreamer().emitUnwindSave(
          RegName, static_cast<unsigned>(TargetReg - IA64::R0), SlotOffset);
    } else if (TargetReg >= IA64::B0 && TargetReg <= IA64::B7) {
      getTargetStreamer().emitUnwindSaveReg(
          RegName, "b" + std::to_string(TargetReg - IA64::B0), SlotOffset);
    } else {
      getTargetStreamer().emitUnwindSaveReg(
          RegName, getContext().getRegisterInfo()->getName(TargetReg),
          SlotOffset);
    }
    return false;
  }

  std::string TargetName;
  if (parseUnwindRegName(TargetName))
    return true;
  if (getLexer().is(AsmToken::Comma)) {
    getParser().Lex();
    StringRef TagName;
    SMLoc TagEnd;
    if (parseSymbolNameWithHash(TagName, TagEnd))
      return true;
  }
  if (parseDirectiveEOL())
    return true;
  getTargetStreamer().emitUnwindSaveReg(RegName, TargetName, SlotOffset);
  return false;
}

bool IA64AsmParser::parseDirectiveSaveReg() {
  std::string RegName, TargetName;
  if (parseUnwindRegName(RegName))
    return true;
  if (!getLexer().is(AsmToken::Comma))
    return Error(getLoc(), "expected ',' in '.savereg' directive");
  getParser().Lex();
  if (parseUnwindRegName(TargetName))
    return true;
  if (getLexer().is(AsmToken::Comma)) {
    getParser().Lex();
    StringRef TagName;
    SMLoc TagEnd;
    if (parseSymbolNameWithHash(TagName, TagEnd))
      return true;
  }
  if (parseDirectiveEOL())
    return true;
  uint64_t SlotOffset = InExplicitBundle ? ExplicitSlots.size() : 0;
  getTargetStreamer().emitUnwindSaveReg(RegName, TargetName, SlotOffset);
  return false;
}

bool IA64AsmParser::parseDirectiveSaveMem(bool IsPspRel) {
  std::string RegName;
  if (parseUnwindRegName(RegName))
    return true;
  if (!getLexer().is(AsmToken::Comma))
    return Error(getLoc(), "expected ',' in '.savesp'/'.savepsp' directive");
  getParser().Lex();
  int64_t Offset = 0;
  if (getParser().parseAbsoluteExpression(Offset))
    return true;
  if (getLexer().is(AsmToken::Comma)) {
    getParser().Lex();
    StringRef TagName;
    SMLoc TagEnd;
    if (parseSymbolNameWithHash(TagName, TagEnd))
      return true;
  }
  if (parseDirectiveEOL())
    return true;
  uint64_t SlotOffset = InExplicitBundle ? ExplicitSlots.size() : 0;
  if (IsPspRel)
    getTargetStreamer().emitUnwindSavePsp(RegName, Offset, SlotOffset);
  else
    getTargetStreamer().emitUnwindSaveSp(RegName, Offset, SlotOffset);
  return false;
}

bool IA64AsmParser::parseDirectiveSaveMask(char Kind) {
  int64_t Mask = 0;
  if (getParser().parseAbsoluteExpression(Mask))
    return true;

  unsigned GrSave = 0;
  if (getLexer().is(AsmToken::Comma)) {
    getParser().Lex();
    SMLoc RegLoc;
    if (parseGRNumber(GrSave, RegLoc))
      return true;
  }
  if (parseDirectiveEOL())
    return true;

  if (Kind == 'g')
    getTargetStreamer().emitUnwindSaveG(static_cast<unsigned>(Mask), GrSave);
  else if (Kind == 'f')
    getTargetStreamer().emitUnwindSaveF(static_cast<unsigned>(Mask));
  else
    getTargetStreamer().emitUnwindSaveB(static_cast<unsigned>(Mask), GrSave);
  return false;
}

bool IA64AsmParser::parseDirectiveSaveGF() {
  int64_t GMask = 0, FMask = 0;
  if (getParser().parseAbsoluteExpression(GMask))
    return true;
  if (!getLexer().is(AsmToken::Comma))
    return Error(getLoc(), "expected ',' in '.save.gf' directive");
  getParser().Lex();
  if (getParser().parseAbsoluteExpression(FMask))
    return true;
  if (parseDirectiveEOL())
    return true;
  getTargetStreamer().emitUnwindSaveGF(static_cast<unsigned>(GMask),
                                       static_cast<unsigned>(FMask));
  return false;
}

bool IA64AsmParser::parseDirectiveFframe() {
  int64_t FrameSize = 0;
  if (getParser().parseAbsoluteExpression(FrameSize))
    return true;
  if (parseDirectiveEOL())
    return true;
  uint64_t SlotOffset = InExplicitBundle ? ExplicitSlots.size() : 0;
  getTargetStreamer().emitUnwindFframe(FrameSize, SlotOffset);
  return false;
}

bool IA64AsmParser::parseDirectiveVframe() {
  unsigned FrameReg = 0;
  SMLoc RegLoc;
  if (parseGRNumber(FrameReg, RegLoc))
    return true;
  if (parseDirectiveEOL())
    return true;
  uint64_t SlotOffset = InExplicitBundle ? ExplicitSlots.size() : 0;
  getTargetStreamer().emitUnwindVframe(FrameReg, SlotOffset);
  return false;
}

bool IA64AsmParser::parseDirectiveVframeMem(bool IsPspRel) {
  int64_t Offset = 0;
  if (getParser().parseAbsoluteExpression(Offset))
    return true;
  if (parseDirectiveEOL())
    return true;
  uint64_t SlotOffset = InExplicitBundle ? ExplicitSlots.size() : 0;
  if (IsPspRel)
    getTargetStreamer().emitUnwindVframePsp(Offset, SlotOffset);
  else
    getTargetStreamer().emitUnwindSaveSp("psp", Offset, SlotOffset);
  return false;
}

bool IA64AsmParser::parseDirectiveSpill() {
  int64_t Offset = 0;
  if (getParser().parseAbsoluteExpression(Offset))
    return true;
  if (parseDirectiveEOL())
    return true;
  getTargetStreamer().emitUnwindSpill(Offset);
  return false;
}

bool IA64AsmParser::parseDirectiveSpillReg(bool Predicated) {
  if (Predicated) {
    unsigned QP = 0;
    SMLoc QPLoc;
    if (parsePredNumber(QP, QPLoc))
      return true;
    if (!getLexer().is(AsmToken::Comma))
      return Error(getLoc(), "expected ',' after predicate in '.spillreg.p'");
    getParser().Lex();
  }
  std::string RegName, TargetName;
  if (parseUnwindRegName(RegName))
    return true;
  if (!getLexer().is(AsmToken::Comma))
    return Error(getLoc(), "expected ',' in '.spillreg' directive");
  getParser().Lex();
  if (parseUnwindRegName(TargetName))
    return true;
  if (parseDirectiveEOL())
    return true;
  getTargetStreamer().emitUnwindSpillReg(RegName, TargetName);
  return false;
}

bool IA64AsmParser::parseDirectiveSpillMem(bool IsPspRel, bool GenericMem,
                                           bool Predicated) {
  if (Predicated) {
    unsigned QP = 0;
    SMLoc QPLoc;
    if (parsePredNumber(QP, QPLoc))
      return true;
    if (!getLexer().is(AsmToken::Comma))
      return Error(getLoc(), "expected ',' after predicate");
    getParser().Lex();
  }
  std::string RegName;
  if (parseUnwindRegName(RegName))
    return true;
  if (!getLexer().is(AsmToken::Comma))
    return Error(getLoc(), "expected ',' in spill directive");
  getParser().Lex();
  int64_t Offset = 0;
  if (getParser().parseAbsoluteExpression(Offset))
    return true;
  if (parseDirectiveEOL())
    return true;
  if (GenericMem)
    getTargetStreamer().emitUnwindSpillMem(RegName, Offset, IsPspRel);
  else if (IsPspRel)
    getTargetStreamer().emitUnwindSpillPsp(RegName, Offset);
  else
    getTargetStreamer().emitUnwindSpillSp(RegName, Offset);
  return false;
}

bool IA64AsmParser::parseDirectiveRestore() {
  // `.restore sp [, offset]`
  std::string RegName;
  if (parseUnwindRegName(RegName))
    return true;
  if (getLexer().is(AsmToken::Comma)) {
    getParser().Lex();
    int64_t OptOff = 0;
    if (getParser().parseAbsoluteExpression(OptOff))
      return true;
  }
  if (parseDirectiveEOL())
    return true;
  uint64_t SlotOffset = InExplicitBundle ? ExplicitSlots.size() : 0;
  getTargetStreamer().emitUnwindRestoreSp(SlotOffset);
  return false;
}

bool IA64AsmParser::parseDirectiveRestoreReg(bool Predicated) {
  if (Predicated) {
    unsigned QP = 0;
    SMLoc QPLoc;
    if (parsePredNumber(QP, QPLoc))
      return true;
    if (!getLexer().is(AsmToken::Comma))
      return Error(getLoc(), "expected ',' after predicate in '.restorereg.p'");
    getParser().Lex();
  }
  std::string RegName;
  if (parseUnwindRegName(RegName))
    return true;
  return parseDirectiveEOL();
}

bool IA64AsmParser::parseDirectiveLabelOrCopyState(bool IsLabel) {
  int64_t Label = 0;
  SMLoc Loc = getLoc();
  if (getParser().parseAbsoluteExpression(Label))
    return true;
  if (Label < 0)
    return Error(Loc, "unwind state label must be non-negative");
  if (parseDirectiveEOL())
    return true;
  if (IsLabel)
    getTargetStreamer().emitUnwindLabelState(static_cast<uint32_t>(Label));
  else
    getTargetStreamer().emitUnwindCopyState(static_cast<uint32_t>(Label));
  return false;
}

bool IA64AsmParser::parseDirectivePersonality() {
  StringRef Name;
  SMLoc EndLoc;
  if (parseSymbolNameWithHash(Name, EndLoc))
    return true;
  uint16_t Flags = 0;
  while (getLexer().is(AsmToken::Comma)) {
    Lex();
    if (getLexer().is(AsmToken::At))
      Lex();
    if (getLexer().isNot(AsmToken::Identifier))
      return Error(getLoc(),
                   "expected '@except' or '@unwind' in '.personality'");
    StringRef Qual = getTok().getIdentifier();
    if (Qual == "except")
      Flags |= IA64Unwind::UNW_FLAG_EHANDLER;
    else if (Qual == "unwind")
      Flags |= IA64Unwind::UNW_FLAG_UHANDLER;
    else
      return Error(getLoc(),
                   "unknown '.personality' qualifier '" + Qual + "'");
    Lex();
  }
  if (parseDirectiveEOL())
    return true;
  MCSymbol *Sym = getContext().getOrCreateSymbol(Name);
  if (Flags != 0)
    getTargetStreamer().setUnwindFlags(Flags);
  getTargetStreamer().emitUnwindPersonality(Sym);
  return false;
}

bool IA64AsmParser::parseDirectiveHandlerData() {
  if (parseDirectiveEOL())
    return true;
  getTargetStreamer().emitUnwindHandlerData();
  return false;
}

bool IA64AsmParser::parseDirectiveUnwabi() {
  int64_t Abi = 0, Context = 0;
  if (getParser().parseAbsoluteExpression(Abi))
    return true;
  if (!getLexer().is(AsmToken::Comma))
    return Error(getLoc(), "expected ',' in '.unwabi' directive");
  getParser().Lex();
  if (getParser().parseAbsoluteExpression(Context))
    return true;
  if (parseDirectiveEOL())
    return true;
  getTargetStreamer().emitUnwindUnwabi(static_cast<uint8_t>(Abi),
                                       static_cast<uint8_t>(Context));
  return false;
}

bool IA64AsmParser::parseDirectiveAltrp() {
  unsigned BReg = 0;
  SMLoc Loc;
  if (parseBRNumber(BReg, Loc))
    return true;
  if (parseDirectiveEOL())
    return true;
  getTargetStreamer().emitUnwindAltrp(BReg);
  return false;
}

//===----------------------------------------------------------------------===//
// Top-Level Directive Dispatch
//===----------------------------------------------------------------------===//

ParseStatus IA64AsmParser::parseDirective(AsmToken DirectiveID) {
  StringRef IDVal = DirectiveID.getString();
  SMLoc Loc = DirectiveID.getLoc();
  std::string Lower = IDVal.lower();
  StringRef Dir = Lower;

  // Bundling mode & endianness directives.
  if (Dir == ".explicit")
    return parseDirectiveMode(BundleMode::Explicit);
  if (Dir == ".auto" || Dir == ".default")
    return parseDirectiveMode(BundleMode::Auto);
  if (Dir == ".lsb") {
    IsBigEndianData = false;
    return parseDirectiveEOL();
  }
  if (Dir == ".msb") {
    IsBigEndianData = true;
    return parseDirectiveEOL();
  }
  if (Dir == ".psr") {
    while (!getLexer().is(AsmToken::EndOfStatement) &&
           !getLexer().is(AsmToken::Eof)) {
      StringRef Opt = getTok().getString();
      if (Opt.equals_insensitive("lsb"))
        IsBigEndianData = false;
      else if (Opt.equals_insensitive("msb"))
        IsBigEndianData = true;
      getParser().Lex();
    }
    return parseDirectiveEOL();
  }

  // Bundle template directives (inside `{ ... }`).
  {
    bool DummySplit = false;
    if (parseTemplateName(Dir, /*AlreadyConsumedDir=*/true, DummySplit) >= 0)
      return parseDirectiveTemplate(Dir, Loc);
  }

  // Register stack & rotating register directives.
  if (Dir == ".regstk")
    return parseDirectiveRegstk();
  if (Dir == ".rotr" || Dir == ".rotg")
    return parseDirectiveRot('r');
  if (Dir == ".rotf")
    return parseDirectiveRot('f');
  if (Dir == ".rotp")
    return parseDirectiveRot('p');

  // Predicate relations & DV annotations.
  if (Dir == ".pred.rel")
    return parseDirectivePredRel("");
  if (Dir == ".pred.rel.mutex")
    return parseDirectivePredRel("mutex");
  if (Dir == ".pred.rel.imply")
    return parseDirectivePredRel("imply");
  if (Dir == ".pred.rel.clear")
    return parseDirectivePredRel("clear");
  if (Dir == ".pred.safe_across_calls")
    return parseDirectivePredSafeAcrossCalls();
  if (Dir == ".serialize.data") {
    Checker.noteDataSerialized();
    return parseDirectiveEOL();
  }
  if (Dir == ".serialize.instruction") {
    Checker.noteInstrSerialized();
    return parseDirectiveEOL();
  }
  if (Dir == ".mem.offset" || Dir == ".reg.val" || Dir == ".pred.vector" ||
      Dir == ".entry") {
    while (!getLexer().is(AsmToken::EndOfStatement) &&
           !getLexer().is(AsmToken::Eof))
      getParser().Lex();
    return parseDirectiveEOL();
  }
  if (Dir == ".vreg.family" || Dir == ".vreg.safe_across_calls" ||
      Dir == ".vreg.var" || Dir == ".vreg.undef") {
    if (!VRALMode && Warning(Loc, "virtual register directive '" + IDVal +
                                      "' requires '-X vral'"))
      return ParseStatus::Failure;
    getParser().eatToEndOfStatement();
    return ParseStatus::Success;
  }
  if (Dir == ".alias")
    return parseDirectiveAlias();
  if (Dir == ".radix")
    return parseDirectiveRadix();
  if (Dir == ".secalias")
    return parseDirectiveSecAlias();

  // Procedure framing.
  if (Dir == ".proc")
    return parseDirectiveProc();
  if (Dir == ".endp")
    return parseDirectiveEndp();

  // In `-X unwind` automatic unwind generation mode, warn and ignore manual
  // unwind directives (matching Intel IAS empirically).
  if (AutoUnwindMode && isAutoUnwindIgnoredDirective(Dir)) {
    if (Warning(Loc, "Directive " + IDVal +
                         " is ignored in the unwind generation mode"))
      return ParseStatus::Failure;
    getParser().eatToEndOfStatement();
    return ParseStatus::Success;
  }

  // Unwind directives.
  if (Dir == ".prologue")
    return parseDirectivePrologue();
  if (Dir == ".body")
    return parseDirectiveBody();
  if (Dir == ".save")
    return parseDirectiveSave();
  if (Dir == ".savereg")
    return parseDirectiveSaveReg();
  if (Dir == ".savesp")
    return parseDirectiveSaveMem(/*IsPspRel=*/false);
  if (Dir == ".savepsp")
    return parseDirectiveSaveMem(/*IsPspRel=*/true);
  if (Dir == ".save.g")
    return parseDirectiveSaveMask('g');
  if (Dir == ".save.f")
    return parseDirectiveSaveMask('f');
  if (Dir == ".save.b")
    return parseDirectiveSaveMask('b');
  if (Dir == ".save.gf")
    return parseDirectiveSaveGF();
  if (Dir == ".fframe")
    return parseDirectiveFframe();
  if (Dir == ".vframe")
    return parseDirectiveVframe();
  if (Dir == ".vframepsp")
    return parseDirectiveVframeMem(/*IsPspRel=*/true);
  if (Dir == ".vframesp")
    return parseDirectiveVframeMem(/*IsPspRel=*/false);
  if (Dir == ".spill")
    return parseDirectiveSpill();
  if (Dir == ".spillreg")
    return parseDirectiveSpillReg(/*Predicated=*/false);
  if (Dir == ".spillreg.p")
    return parseDirectiveSpillReg(/*Predicated=*/true);
  if (Dir == ".spillsp")
    return parseDirectiveSpillMem(/*IsPspRel=*/false, /*GenericMem=*/false,
                                  /*Predicated=*/false);
  if (Dir == ".spillsp.p")
    return parseDirectiveSpillMem(/*IsPspRel=*/false, /*GenericMem=*/false,
                                  /*Predicated=*/true);
  if (Dir == ".spillpsp")
    return parseDirectiveSpillMem(/*IsPspRel=*/true, /*GenericMem=*/false,
                                  /*Predicated=*/false);
  if (Dir == ".spillpsp.p")
    return parseDirectiveSpillMem(/*IsPspRel=*/true, /*GenericMem=*/false,
                                  /*Predicated=*/true);
  if (Dir == ".spillmem")
    return parseDirectiveSpillMem(/*IsPspRel=*/false, /*GenericMem=*/true,
                                  /*Predicated=*/false);
  if (Dir == ".spillmem.p")
    return parseDirectiveSpillMem(/*IsPspRel=*/false, /*GenericMem=*/true,
                                  /*Predicated=*/true);
  if (Dir == ".restore")
    return parseDirectiveRestore();
  if (Dir == ".restorereg")
    return parseDirectiveRestoreReg(/*Predicated=*/false);
  if (Dir == ".restorereg.p")
    return parseDirectiveRestoreReg(/*Predicated=*/true);
  if (Dir == ".label_state")
    return parseDirectiveLabelOrCopyState(/*IsLabel=*/true);
  if (Dir == ".copy_state")
    return parseDirectiveLabelOrCopyState(/*IsLabel=*/false);
  if (Dir == ".personality")
    return parseDirectivePersonality();
  if (Dir == ".handlerdata")
    return parseDirectiveHandlerData();
  if (Dir == ".unwabi")
    return parseDirectiveUnwabi();
  if (Dir == ".altrp")
    return parseDirectiveAltrp();
  if (Dir == ".unwind_entry" || Dir == ".unwentry")
    return parseDirectiveEOL();

  // IAS dotted data, cross-section `.xdata*`, and `.stringz` directives.
  if (Dir == ".data1")
    return parseDirectiveData(1, /*Unaligned=*/false);
  if (Dir == ".data2")
    return parseDirectiveData(2, /*Unaligned=*/false);
  if (Dir == ".data4")
    return parseDirectiveData(4, /*Unaligned=*/false);
  if (Dir == ".data8")
    return parseDirectiveData(8, /*Unaligned=*/false);
  if (Dir == ".data16")
    return parseDirectiveData(16, /*Unaligned=*/false);
  if (Dir == ".data1.ua")
    return parseDirectiveData(1, /*Unaligned=*/true);
  if (Dir == ".data2.ua")
    return parseDirectiveData(2, /*Unaligned=*/true);
  if (Dir == ".data4.ua")
    return parseDirectiveData(4, /*Unaligned=*/true);
  if (Dir == ".data8.ua")
    return parseDirectiveData(8, /*Unaligned=*/true);
  if (Dir == ".data16.ua")
    return parseDirectiveData(16, /*Unaligned=*/true);

  if (Dir == ".xdata1")
    return parseDirectiveXData(1, false, false, false);
  if (Dir == ".xdata2")
    return parseDirectiveXData(2, false, false, false);
  if (Dir == ".xdata4")
    return parseDirectiveXData(4, false, false, false);
  if (Dir == ".xdata8")
    return parseDirectiveXData(8, false, false, false);
  if (Dir == ".xdata16")
    return parseDirectiveXData(16, false, false, false);
  if (Dir == ".xdata1.ua")
    return parseDirectiveXData(1, true, false, false);
  if (Dir == ".xdata2.ua")
    return parseDirectiveXData(2, true, false, false);
  if (Dir == ".xdata4.ua")
    return parseDirectiveXData(4, true, false, false);
  if (Dir == ".xdata8.ua")
    return parseDirectiveXData(8, true, false, false);
  if (Dir == ".xdata16.ua")
    return parseDirectiveXData(16, true, false, false);
  if (Dir == ".xstring")
    return parseDirectiveXData(1, true, true, false);
  if (Dir == ".xstringz")
    return parseDirectiveXData(1, true, true, true);
  if (Dir == ".string")
    return parseDirectiveString(/*NullTerm=*/false);
  if (Dir == ".stringz")
    return parseDirectiveString(/*NullTerm=*/true);

  // IAS floating-point data directives (.real4..16, .real*.ua, .xreal*).
  if (Dir == ".real4")
    return parseDirectiveReal(4, /*Unaligned=*/false);
  if (Dir == ".real8")
    return parseDirectiveReal(8, /*Unaligned=*/false);
  if (Dir == ".real10")
    return parseDirectiveReal(10, /*Unaligned=*/false);
  if (Dir == ".real16")
    return parseDirectiveReal(16, /*Unaligned=*/false);
  if (Dir == ".real4.ua")
    return parseDirectiveReal(4, /*Unaligned=*/true);
  if (Dir == ".real8.ua")
    return parseDirectiveReal(8, /*Unaligned=*/true);
  if (Dir == ".real10.ua")
    return parseDirectiveReal(10, /*Unaligned=*/true);
  if (Dir == ".real16.ua")
    return parseDirectiveReal(16, /*Unaligned=*/true);
  if (Dir == ".xreal4")
    return parseDirectiveXReal(4, /*Unaligned=*/false);
  if (Dir == ".xreal8")
    return parseDirectiveXReal(8, /*Unaligned=*/false);
  if (Dir == ".xreal10")
    return parseDirectiveXReal(10, /*Unaligned=*/false);
  if (Dir == ".xreal16")
    return parseDirectiveXReal(16, /*Unaligned=*/false);
  if (Dir == ".xreal4.ua")
    return parseDirectiveXReal(4, /*Unaligned=*/true);
  if (Dir == ".xreal8.ua")
    return parseDirectiveXReal(8, /*Unaligned=*/true);
  if (Dir == ".xreal10.ua")
    return parseDirectiveXReal(10, /*Unaligned=*/true);
  if (Dir == ".xreal16.ua")
    return parseDirectiveXReal(16, /*Unaligned=*/true);

  // IAS / GAS shorthand section directives (.sdata, .sbss, .srdata, and COFF .rodata).
  // On ELF, leave `.rodata` to the generic parser so `.rodata <subsection>` works.
  if (Dir == ".sdata" || Dir == ".sbss" || Dir == ".srdata" ||
      Dir == ".srodata" || (Dir == ".rodata" && isCOFF()))
    return parseDirectiveShortSection(Dir);

  // IAS `.global` / `.globl` / `.weak` / `.local` with optional `#` suffix.
  if (Dir == ".global" || Dir == ".globl")
    return parseDirectiveSymAttr(MCSA_Global);
  if (Dir == ".weak")
    return parseDirectiveSymAttr(MCSA_Weak);
  if (Dir == ".local")
    return parseDirectiveSymAttr(MCSA_Local);

  // IAS `.common` / `.lcomm` with optional `#` suffix.
  if (Dir == ".common")
    return parseDirectiveCommon(/*IsLocal=*/false);
  if (Dir == ".lcomm")
    return parseDirectiveCommon(/*IsLocal=*/true);

  // IAS `.section name, "flags", "progbits"` (quoted 3rd arg or `"s"` flag,
  // supporting hyphenated section names like `.text-foo`), IAS COFF COMDAT
  // `.section name = "flags", "comdat" [, assoc_sec]`, and `.secalias` names.
  if (Dir == ".section") {
    AsmToken Peek[10];
    size_t Cnt = getLexer().peekTokens(Peek, /*ShouldSkipSpace=*/true);

    // Check if the section name (including multi-token `??.foo`) matches a
    // `.secalias` entry.
    if (!SectionAliases.empty() && !getLexer().is(AsmToken::EndOfStatement) &&
        !getLexer().is(AsmToken::Eof)) {
      std::string Candidate = getTok().getString().str();
      for (size_t i = 0; i < Cnt; ++i) {
        if (Peek[i].is(AsmToken::Comma) || Peek[i].is(AsmToken::Equal) ||
            Peek[i].is(AsmToken::EndOfStatement) || Peek[i].is(AsmToken::Eof))
          break;
        Candidate += Peek[i].getString();
      }
      if (SectionAliases.contains(Candidate))
        return parseDirectiveSectionIAS();
    }
    bool IsIAS3Arg = false;
    bool HasShortFlag = false;
    bool IsIASEqualComdat = false;
    bool HasHashSuffix = false;
    for (size_t i = 0; i < Cnt; ++i) {
      if (Peek[i].is(AsmToken::EndOfStatement))
        break;
      if (Peek[i].is(AsmToken::Hash)) {
        HasHashSuffix = true;
        break;
      }
      if (i + 1 < Cnt && Peek[i].is(AsmToken::Equal) &&
          Peek[i + 1].is(AsmToken::String)) {
        IsIASEqualComdat = true;
        break;
      }
      if (i + 1 < Cnt && Peek[i].is(AsmToken::Comma) &&
          Peek[i + 1].is(AsmToken::String)) {
        StringRef FlagsTok = Peek[i + 1].getString();
        // On COFF outside IAS mode, do not hijack 2-arg GNU COFF `.section
        // .shared, "drws"` where `'s'` means IMAGE_SCN_MEM_SHARED.
        if (FlagsTok.contains('s') && (!isCOFF() || IASMode))
          HasShortFlag = true;
        if (i + 3 < Cnt && Peek[i + 2].is(AsmToken::Comma) &&
            Peek[i + 3].is(AsmToken::String))
          IsIAS3Arg = true;
        break;
      }
    }
    if (IsIAS3Arg || HasShortFlag || IsIASEqualComdat || HasHashSuffix)
      return parseDirectiveSectionIAS();
    return ParseStatus::NoMatch;
  }

  // IAS `.type sym, @function` / `@object` (needed on COFF as well as ELF).
  if (Dir == ".type") {
    // Only intercept `sym, @type` or `sym, "type"` (not COFF `.def` `.type 32`).
    if (getLexer().is(AsmToken::Identifier)) {
      AsmToken Peek[3];
      size_t Cnt = getLexer().peekTokens(Peek, /*ShouldSkipSpace=*/true);
      bool LooksLikeIASType = false;
      if (Cnt >= 2 && Peek[0].is(AsmToken::Comma) &&
          (Peek[1].is(AsmToken::At) || Peek[1].is(AsmToken::String)))
        LooksLikeIASType = true;
      if (Cnt >= 3 && Peek[0].is(AsmToken::Hash) &&
          Peek[1].is(AsmToken::Comma) &&
          (Peek[2].is(AsmToken::At) || Peek[2].is(AsmToken::String)))
        LooksLikeIASType = true;
      if (LooksLikeIASType)
        return parseDirectiveTypeIAS();
    }
    return ParseStatus::NoMatch;
  }

  return ParseStatus::NoMatch;
}

extern "C" LLVM_ABI LLVM_EXTERNAL_VISIBILITY void
LLVMInitializeIA64AsmParser() {
  RegisterMCAsmParser<IA64AsmParser> X(getTheIA64Target());
}
