//===-- AlphaAsmParser.cpp - Alpha Assembly Parser ------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "MCTargetDesc/AlphaMCTargetDesc.h"
#include "MCTargetDesc/AlphaTargetStreamer.h"
#include "TargetInfo/AlphaTargetInfo.h"
#include "llvm/ADT/StringSwitch.h"
#include "llvm/ADT/Twine.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/MC/MCAsmInfo.h"
#include "llvm/MC/MCContext.h"
#include "llvm/MC/MCExpr.h"
#include "llvm/MC/MCInst.h"
#include "llvm/MC/MCInstrInfo.h"
#include "llvm/MC/MCParser/AsmLexer.h"
#include "llvm/MC/MCParser/MCAsmParser.h"
#include "llvm/MC/MCParser/MCParsedAsmOperand.h"
#include "llvm/MC/MCParser/MCTargetAsmParser.h"
#include "llvm/MC/MCRegister.h"
#include "llvm/MC/MCRegisterInfo.h"
#include "llvm/MC/MCSectionCOFF.h"
#include "llvm/MC/MCStreamer.h"
#include "llvm/MC/MCSubtargetInfo.h"
#include "llvm/MC/MCSymbol.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Support/Casting.h"
#include "llvm/Support/Compiler.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/raw_ostream.h"
#include <optional>
#include <string>

using namespace llvm;

#define DEBUG_TYPE "alpha-asm-parser"

namespace {

class AlphaOperand : public MCParsedAsmOperand {
  enum class KindTy { Token, Register, Immediate } Kind;

  std::string Tok;
  MCRegister Reg;
  const MCExpr *Imm = nullptr;
  bool IsExpr = false;
  SMLoc StartLoc;
  SMLoc EndLoc;

  AlphaOperand(KindTy K, SMLoc S, SMLoc E) : Kind(K), StartLoc(S), EndLoc(E) {}

public:
  static std::unique_ptr<AlphaOperand> createToken(StringRef Str, SMLoc Loc) {
    auto Op = std::unique_ptr<AlphaOperand>(
        new AlphaOperand(KindTy::Token, Loc, Loc));
    Op->Tok = Str.str();
    return Op;
  }

  static std::unique_ptr<AlphaOperand> createReg(MCRegister RegNo, SMLoc S,
                                                 SMLoc E) {
    auto Op =
        std::unique_ptr<AlphaOperand>(new AlphaOperand(KindTy::Register, S, E));
    Op->Reg = RegNo;
    return Op;
  }

  static std::unique_ptr<AlphaOperand> createImm(const MCExpr *Val, SMLoc S,
                                                 SMLoc E,
                                                 bool IsExpr = false) {
    auto Op = std::unique_ptr<AlphaOperand>(
        new AlphaOperand(KindTy::Immediate, S, E));
    Op->Imm = Val;
    Op->IsExpr = IsExpr;
    return Op;
  }

  static std::unique_ptr<AlphaOperand> createExpr(const MCExpr *Val, SMLoc S,
                                                  SMLoc E) {
    return createImm(Val, S, E, /*IsExpr=*/true);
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

  bool isConstantZero() const {
    if (!isImm())
      return false;
    int64_t Val;
    return Imm->evaluateAsAbsolute(Val) && Val == 0;
  }

  DiagnosticPredicate isUImm8() const {
    if (!isImm())
      return DiagnosticPredicate::NoMatch;
    int64_t Val;
    if (!Imm->evaluateAsAbsolute(Val))
      return DiagnosticPredicate::NearMatch;
    return isUInt<8>(Val) ? DiagnosticPredicate::Match
                          : DiagnosticPredicate::NearMatch;
  }

  DiagnosticPredicate isSImm14() const {
    if (!isImm())
      return DiagnosticPredicate::NoMatch;
    int64_t Val;
    if (!Imm->evaluateAsAbsolute(Val))
      return DiagnosticPredicate::NearMatch;
    return isInt<14>(Val) ? DiagnosticPredicate::Match
                          : DiagnosticPredicate::NearMatch;
  }

  DiagnosticPredicate isMemDisp() const {
    if (!isImm())
      return DiagnosticPredicate::NoMatch;
    if (IsExpr)
      return DiagnosticPredicate::Match;
    if (const auto *CE = dyn_cast<MCConstantExpr>(Imm))
      return isInt<16>(CE->getValue()) ? DiagnosticPredicate::Match
                                       : DiagnosticPredicate::NearMatch;
    return DiagnosticPredicate::Match;
  }

  DiagnosticPredicate isBranchTarget() const {
    if (!isImm())
      return DiagnosticPredicate::NoMatch;
    if (IsExpr)
      return DiagnosticPredicate::Match;
    if (const auto *CE = dyn_cast<MCConstantExpr>(Imm))
      return isInt<21>(CE->getValue()) ? DiagnosticPredicate::Match
                                       : DiagnosticPredicate::NearMatch;
    return DiagnosticPredicate::Match;
  }

  DiagnosticPredicate isCallPal() const {
    if (!isImm())
      return DiagnosticPredicate::NoMatch;
    int64_t Val;
    if (!Imm->evaluateAsAbsolute(Val))
      return DiagnosticPredicate::NearMatch;
    return isUInt<26>(Val) ? DiagnosticPredicate::Match
                           : DiagnosticPredicate::NearMatch;
  }

  DiagnosticPredicate isImm64() const {
    if (!isImm())
      return DiagnosticPredicate::NoMatch;
    int64_t Val;
    return Imm->evaluateAsAbsolute(Val) ? DiagnosticPredicate::Match
                                        : DiagnosticPredicate::NearMatch;
  }

  DiagnosticPredicate isAnyExpr() const {
    return isImm() ? DiagnosticPredicate::Match : DiagnosticPredicate::NoMatch;
  }

  // Render methods used by the TableGen-generated instruction matcher.
  void addRegOperands(MCInst &Inst, unsigned N) const {
    assert(N == 1 && "Invalid number of operands!");
    Inst.addOperand(MCOperand::createReg(getReg()));
  }

  void addImmOperands(MCInst &Inst, unsigned N) const {
    assert(N == 1 && "Invalid number of operands!");
    if (!IsExpr) {
      if (const auto *CE = dyn_cast<MCConstantExpr>(Imm)) {
        Inst.addOperand(MCOperand::createImm(CE->getValue()));
        return;
      }
    }
    Inst.addOperand(MCOperand::createExpr(Imm));
  }

  void addConstantImmOperands(MCInst &Inst, unsigned N) const {
    assert(N == 1 && "Invalid number of operands!");
    int64_t Val = 0;
    if (Imm->evaluateAsAbsolute(Val))
      Inst.addOperand(MCOperand::createImm(Val));
    else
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

class AlphaAsmParser : public MCTargetAsmParser {
  struct ProcInfo {
    bool Active = false;
    MCSymbol *FuncSym = nullptr;
    MCSymbol *BeginFallbackSym = nullptr;
    MCSymbol *PrologEndSym = nullptr;
    const MCExpr *ExceptionHandler = nullptr;
    const MCExpr *HandlerData = nullptr;
    MCRegister FrameReg = 0;
    int64_t FrameSize = 0;
    MCRegister ReturnReg = 0;
    int64_t LocalOffset = 0;
    uint64_t IntMask = 0;
    int64_t IntMaskOffset = 0;
    uint64_t FPMask = 0;
    int64_t FPMaskOffset = 0;
    int64_t PrologueFlag = 0;
    int64_t EFlag = 0;
  };

  // Per-instruction trailing relocation specifier (!specifier[!seq]).
  Alpha::Specifier RelocSpecifier = Alpha::S_None;
  std::optional<int64_t> RelocSequence;
  std::optional<int64_t> ActiveLiteralSequence;
  std::optional<int64_t> PendingGPDISPSequence;
  SMLoc RelocLoc;
  SMLoc PendingGPDISPLoc;
  bool PendingGPDISPInterrupted = false;

  // Active and pending procedure metadata for COFF .pdata / symbol emission.
  ProcInfo CurProc;
  const MCExpr *PendingExceptionHandler = nullptr;
  const MCExpr *PendingHandlerData = nullptr;
  int64_t PendingEFlag = 0;

  SMLoc getLoc() const { return getParser().getTok().getLoc(); }
  bool isCOFF() { return getContext().getTargetTriple().isOSBinFormatCOFF(); }
  bool isELF() { return getContext().getTargetTriple().isOSBinFormatELF(); }

  static bool isFPR(MCRegister Reg) {
    return getAlphaMCRegisterClass(Alpha::F8RCRegClassID).contains(Reg);
  }

  static bool isLituseSpecifier(Alpha::Specifier Spec) {
    switch (Spec) {
    case Alpha::S_LITUSE_ADDR:
    case Alpha::S_LITUSE_BASE:
    case Alpha::S_LITUSE_BYTOFF:
    case Alpha::S_LITUSE_JSR:
    case Alpha::S_LITUSE_TLSGD:
    case Alpha::S_LITUSE_TLSLDM:
    case Alpha::S_LITUSE_JSRDIRECT:
      return true;
    default:
      return false;
    }
  }

// Auto-generated instruction matching declarations.
#define GET_ASSEMBLER_HEADER
#include "AlphaGenAsmMatcher.inc"

  bool parseRegister(MCRegister &Reg, SMLoc &StartLoc, SMLoc &EndLoc) override;
  ParseStatus tryParseRegister(MCRegister &Reg, SMLoc &StartLoc,
                               SMLoc &EndLoc) override;
  bool ParseDirective(AsmToken DirectiveID) override;
  bool parseInstruction(ParseInstructionInfo &Info, StringRef Name,
                        SMLoc NameLoc, OperandVector &Operands) override;
  bool matchAndEmitInstruction(SMLoc IDLoc, unsigned &Opcode,
                               OperandVector &Operands, MCStreamer &Out,
                               uint64_t &ErrorInfo,
                               bool MatchingInlineAsm) override;
  unsigned checkTargetMatchPredicate(MCInst &Inst) override;
  unsigned validateTargetOperandClass(const MCParsedAsmOperand &Op,
                                      unsigned Kind) override;
  void onEndOfFile() override;

  // Custom operand parsers referenced by AlphaInstrFormats.td ParserMethod.
  ParseStatus parseMemDispOperand(OperandVector &Operands);
  ParseStatus parseBranchTarget(OperandVector &Operands);
  ParseStatus parseCallPalOperand(OperandVector &Operands);

  // Generic operand parsing helpers.
  bool parseOperand(OperandVector &Operands, StringRef Mnemonic);
  bool parseAlphaExpr(OperandVector &Operands, bool AllowDollarPrefix = false);
  bool parseParenReg(OperandVector &Operands);
  bool isNextTokenParenReg();
  bool parseComma();
  bool parseEndOfDirective();
  bool parseEndOfInstruction();

  // Post-match processing, validation, and multi-instruction macro expansion.
  bool processInstruction(MCInst &Inst, SMLoc IDLoc, OperandVector &Operands,
                          MCStreamer &Out);
  bool validateELFRelocSequence(unsigned Opcode, SMLoc IDLoc);
  void attachRelocSpecifier(MCInst &Inst);
  void emitLDA(MCStreamer &Out, SMLoc Loc, unsigned Opc, MCRegister Dst,
               int64_t Disp, MCRegister Base);
  void emitLoadImm32(MCStreamer &Out, SMLoc Loc, MCRegister Dst, int32_t Val);
  void emitLoadImm64(MCStreamer &Out, SMLoc Loc, MCRegister Dst, int64_t Val);

  // Procedure & unwind directive handlers (.ent, .frame, .prologue, .end...).
  void markFunctionSymbol(MCSymbol *Sym);
  bool parseGPRReg(MCRegister &Reg);
  bool parseDirectiveEnt();
  bool parseDirectiveAent();
  bool parseDirectiveFrame();
  bool parseDirectiveMask(bool IsFP);
  bool parseDirectivePrologue();
  bool parseDirectiveEdata();
  bool parseDirectiveEflag();
  bool parseDirectiveEnd();

public:
  enum AlphaMatchResultTy {
    Match_Dummy = FIRST_TARGET_MATCH_RESULT_TY,
    Match_ExpectedReg,
    Match_ExpectedGPR,
    Match_ExpectedFPR,
    Match_InvalidBRLinkReg,
    Match_InvalidBSRLinkReg,
    Match_InvalidRetDestReg,
    Match_InvalidRetAddrReg,
    Match_InvalidRetHint,
    Match_InvalidJSRDestReg,
    Match_InvalidJSRPVReg,
    Match_InvalidJSRHint,
#define GET_OPERAND_DIAGNOSTIC_TYPES
#include "AlphaGenAsmMatcher.inc"
#undef GET_OPERAND_DIAGNOSTIC_TYPES
  };

  AlphaAsmParser(const MCSubtargetInfo &STI, MCAsmParser &/*Parser*/,
                 const MCInstrInfo &MII)
      : MCTargetAsmParser(STI, MII) {
    setAvailableFeatures(ComputeAvailableFeatures(STI.getFeatureBits()));
  }
};

} // end anonymous namespace

#define GET_REGISTER_MATCHER
#define GET_SUBTARGET_FEATURE_NAME
#define GET_MATCHER_IMPLEMENTATION
#define GET_MNEMONIC_SPELL_CHECKER
#include "AlphaGenAsmMatcher.inc"

//===----------------------------------------------------------------------===//
// Static Lookup & Canonicalization Helpers
//===----------------------------------------------------------------------===//

static MCRegister matchNamedReg(StringRef RawName) {
  std::string DollarName = ("$" + RawName.lower());
  if (MCRegister Reg = MatchRegisterName(DollarName))
    return Reg;
  if (MCRegister Reg = MatchRegisterAltName(DollarName))
    return Reg;
  // Secondary ABI / ASAXP aliases ($s6 = $15, $t12 = $27, r0..r31).
  StringRef Lower = StringRef(DollarName).drop_front(1);
  if (Lower == "s6")
    return Alpha::R15;
  if (Lower == "t12")
    return Alpha::R27;
  if (Lower.starts_with("r") && Lower.size() > 1) {
    std::string NumName = ("$" + Lower.drop_front(1)).str();
    return MatchRegisterName(NumName);
  }
  return Alpha::NoRegister;
}

// Normalize Alpha '/'-separated instruction qualifier letters into the
// canonical TableGen mnemonic order: [s][u|v][i][c|m|d].
static std::string canonicalizeQualifier(StringRef Raw) {
  bool HasS = false, HasU = false, HasV = false, HasI = false;
  char Rnd = 0;
  for (char Ch : Raw) {
    switch (Ch) {
    case 's':
      if (HasS)
        return Raw.str();
      HasS = true;
      break;
    case 'u':
      if (HasU)
        return Raw.str();
      HasU = true;
      break;
    case 'v':
      if (HasV)
        return Raw.str();
      HasV = true;
      break;
    case 'i':
      if (HasI)
        return Raw.str();
      HasI = true;
      break;
    case 'c':
    case 'm':
    case 'd':
      if (Rnd)
        return Raw.str();
      Rnd = Ch;
      break;
    default:
      return Raw.str();
    }
  }
  std::string Out;
  if (HasS)
    Out += 's';
  if (HasU)
    Out += 'u';
  if (HasV)
    Out += 'v';
  if (HasI)
    Out += 'i';
  if (Rnd)
    Out += Rnd;
  return Out;
}

static std::optional<int64_t> lookupPALCode(StringRef Name, bool IsCOFF) {
  std::string Lower = Name.lower();
  StringRef Key = Lower;

  // Unprivileged and common architectural PALcode function numbers
  // (Alpha Architecture Reference Manual).
  int64_t Common = StringSwitch<int64_t>(Key)
                       .Case("halt", 0x00)
                       .Case("draina", 0x02)
                       .Case("swppal", 0x0A)
                       .Case("bpt", 0x80)
                       .Case("bugchk", 0x81)
                       .Cases({"callsys", "chmk"}, 0x83)
                       .Case("imb", 0x86)
                       .Case("rdunique", 0x9E)
                       .Case("wrunique", 0x9F)
                       .Case("gentrap", 0xAA)
                       .Case("rdteb", 0xAB)
                       .Case("rdteb64", 0xAE)
                       .Case("kbpt", 0xAC)
                       .Case("callkd", 0xAD)
                       .Default(-1);
  if (Common >= 0)
    return Common;

  if (IsCOFF) {
    // Windows NT Alpha PALcode privileged function codes.
    int64_t NTCode = StringSwitch<int64_t>(Key)
                         .Case("restart", 0x01)
                         .Case("reboot", 0x03)
                         .Case("initpal", 0x04)
                         .Case("wrentry", 0x05)
                         .Cases({"swpirql", "swpipl"}, 0x06)
                         .Case("rdirql", 0x07)
                         .Case("di", 0x08)
                         .Case("ei", 0x09)
                         .Case("ssir", 0x0C)
                         .Case("csir", 0x0D)
                         .Case("rfe", 0x0E)
                         .Case("retsys", 0x0F)
                         .Case("swpctx", 0x10)
                         .Case("swpprocess", 0x11)
                         .Case("rdmces", 0x12)
                         .Case("wrmces", 0x13)
                         .Cases({"tbia", "tbiap"}, 0x14)
                         .Case("tbis", 0x15)
                         .Case("dtbis", 0x16)
                         .Case("tbisasn", 0x17)
                         .Case("rdksp", 0x18)
                         .Cases({"swpksp", "wrksp"}, 0x19)
                         .Cases({"rdpsr", "rdps"}, 0x1A)
                         .Case("rdpcr", 0x1C)
                         .Case("rdthread", 0x1E)
                         .Case("tbim", 0x20)
                         .Case("tbimasn", 0x21)
                         .Case("rdcounters", 0x30)
                         .Case("rdstate", 0x31)
                         .Case("wrperfmon", 0x32)
                         .Case("initpcr", 0x38)
                         .Default(-1);
    if (NTCode >= 0)
      return NTCode;
    return std::nullopt;
  }

  // OSF/1 (Tru64/Linux) PALcode privileged function codes (Alpha ARM).
  int64_t OSFCode = StringSwitch<int64_t>(Key)
                        .Case("cflush", 0x01)
                        .Case("cserve", 0x09)
                        .Case("wripir", 0x0D)
                        .Case("rdmces", 0x10)
                        .Case("wrmces", 0x11)
                        .Case("wrfen", 0x2B)
                        .Case("wrvptptr", 0x2D)
                        .Case("swpctx", 0x30)
                        .Case("wrval", 0x31)
                        .Case("rdval", 0x32)
                        .Cases({"tbi", "tbia", "tbiap", "tbis"}, 0x33)
                        .Case("wrent", 0x34)
                        .Case("swpipl", 0x35)
                        .Case("rdps", 0x36)
                        .Case("wrkgp", 0x37)
                        .Case("wrusp", 0x38)
                        .Case("wrperfmon", 0x39)
                        .Case("rdusp", 0x3A)
                        .Case("whami", 0x3C)
                        .Case("retsys", 0x3D)
                        .Case("rti", 0x3F)
                        .Default(-1);
  if (OSFCode >= 0)
    return OSFCode;
  return std::nullopt;
}

//===----------------------------------------------------------------------===//
// Register & Operand Parsing
//===----------------------------------------------------------------------===//

ParseStatus AlphaAsmParser::tryParseRegister(MCRegister &Reg, SMLoc &StartLoc,
                                             SMLoc &EndLoc) {
  StartLoc = getLoc();
  if (getLexer().is(AsmToken::Dollar)) {
    AsmToken Next = getLexer().peekTok();
    MCRegister Matched = Alpha::NoRegister;
    if (Next.is(AsmToken::Integer)) {
      int64_t RegNo = Next.getIntVal();
      if (RegNo >= 0 && RegNo <= 31)
        Matched = MatchRegisterName("$" + std::to_string(RegNo));
    } else if (Next.is(AsmToken::Identifier)) {
      Matched = matchNamedReg(Next.getString());
    }
    if (!Matched)
      return ParseStatus::NoMatch;
    getParser().Lex(); // Eat '$'.
    EndLoc = getTok().getEndLoc();
    getParser().Lex(); // Eat register number or name.
    Reg = Matched;
    return ParseStatus::Success;
  }

  if (getLexer().is(AsmToken::Identifier)) {
    MCRegister Matched = matchNamedReg(getTok().getString());
    if (!Matched)
      return ParseStatus::NoMatch;
    EndLoc = getTok().getEndLoc();
    getParser().Lex();
    Reg = Matched;
    return ParseStatus::Success;
  }

  return ParseStatus::NoMatch;
}

bool AlphaAsmParser::parseRegister(MCRegister &Reg, SMLoc &StartLoc,
                                   SMLoc &EndLoc) {
  if (!tryParseRegister(Reg, StartLoc, EndLoc).isSuccess())
    return Error(StartLoc, "expected Alpha register");
  return false;
}

bool AlphaAsmParser::parseGPRReg(MCRegister &Reg) {
  SMLoc S, E;
  if (parseRegister(Reg, S, E))
    return true;
  if (isFPR(Reg))
    return Error(S, "expected Alpha integer register");
  return false;
}

bool AlphaAsmParser::isNextTokenParenReg() {
  if (!getLexer().is(AsmToken::LParen))
    return false;
  AsmToken Peek[2];
  size_t Count = getLexer().peekTokens(Peek);
  if (Count >= 1 && Peek[0].is(AsmToken::Dollar)) {
    if (Count >= 2) {
      if (Peek[1].is(AsmToken::Integer)) {
        int64_t RegNo = Peek[1].getIntVal();
        return RegNo >= 0 && RegNo <= 31;
      }
      if (Peek[1].is(AsmToken::Identifier))
        return matchNamedReg(Peek[1].getString()) != Alpha::NoRegister;
    }
    return false;
  }
  if (Count >= 1 && Peek[0].is(AsmToken::Identifier))
    return matchNamedReg(Peek[0].getString()) != Alpha::NoRegister;
  return false;
}

bool AlphaAsmParser::parseParenReg(OperandVector &Operands) {
  SMLoc LParenLoc = getLoc();
  if (!parseOptionalToken(AsmToken::LParen))
    return Error(LParenLoc, "expected '('");
  Operands.push_back(AlphaOperand::createToken("(", LParenLoc));

  MCRegister Reg;
  SMLoc RegS, RegE;
  if (!tryParseRegister(Reg, RegS, RegE).isSuccess())
    return Error(getLoc(), "expected Alpha register");
  Operands.push_back(AlphaOperand::createReg(Reg, RegS, RegE));

  SMLoc RParenLoc = getLoc();
  if (!parseOptionalToken(AsmToken::RParen))
    return Error(RParenLoc, "expected ')'");
  Operands.push_back(AlphaOperand::createToken(")", RParenLoc));
  return false;
}

bool AlphaAsmParser::parseAlphaExpr(OperandVector &Operands,
                                    bool AllowDollarPrefix) {
  SMLoc StartLoc = getLoc();
  bool IsCOFF = isCOFF();

  // Optional '#' immediate prefix (DEC/ASAXP syntax).
  if (getLexer().is(AsmToken::Hash))
    getParser().Lex();

  // Alpha COFF canonical call spelling `$symbol..ng` or `$"..."`.
  if (AllowDollarPrefix && IsCOFF && getLexer().is(AsmToken::Dollar) &&
      ((getLexer().peekTok().is(AsmToken::Identifier) &&
        getLexer().peekTok().getString().ends_with("..ng")) ||
       getLexer().peekTok().is(AsmToken::String)))
    getParser().Lex();

  // ASAXP multi-digit directional local labels (1 through 255).
  if (getLexer().is(AsmToken::Integer) &&
      getLexer().peekTok().is(AsmToken::Identifier)) {
    AsmToken Label = getTok();
    StringRef Direction = getLexer().peekTok().getString();
    if (Direction == "f" || Direction == "b") {
      int64_t Number = Label.getIntVal();
      if (Number < 1 || Number > 255)
        return Error(StartLoc, "directional label must be between 1 and 255");
      getParser().Lex();
      MCSymbol *Symbol =
          getContext().getDirectionalLocalSymbol(Number, Direction == "b");
      const MCExpr *Expr = MCSymbolRefExpr::create(Symbol, getContext());
      SMLoc EndLoc = getTok().getEndLoc();
      getParser().Lex();
      Operands.push_back(AlphaOperand::createExpr(Expr, StartLoc, EndLoc));
      return false;
    }
  }

  // Stop before a trailing ELF relocation suffix ('!specifier'). The generic
  // expression parser treats '!' as an infix OrNot operator.
  if (getLexer().is(AsmToken::Integer) &&
      getLexer().peekTok().is(AsmToken::Exclaim)) {
    int64_t Imm = getTok().getIntVal();
    SMLoc EndLoc = getTok().getEndLoc();
    getParser().Lex();
    Operands.push_back(AlphaOperand::createImm(
        MCConstantExpr::create(Imm, getContext()), StartLoc, EndLoc));
    return false;
  }

  if (getLexer().is(AsmToken::Plus) || getLexer().is(AsmToken::Minus)) {
    AsmToken Peek[2];
    if (getLexer().peekTokens(Peek) == 2 && Peek[0].is(AsmToken::Integer) &&
        Peek[1].is(AsmToken::Exclaim)) {
      bool IsNeg = getLexer().is(AsmToken::Minus);
      getParser().Lex();
      int64_t Imm = getTok().getIntVal();
      if (IsNeg)
        Imm = -Imm;
      SMLoc EndLoc = getTok().getEndLoc();
      getParser().Lex();
      Operands.push_back(AlphaOperand::createImm(
          MCConstantExpr::create(Imm, getContext()), StartLoc, EndLoc));
      return false;
    }
  }

  // Alpha COFF call spelling `symbol..ng`: BRADDR already carries non-GP call
  // semantics in COFF, so strip the `..ng` suffix.
  if (IsCOFF && getLexer().is(AsmToken::Identifier) &&
      getTok().getString().ends_with("..ng")) {
    StringRef SymName = getTok().getString().drop_back(4);
    const MCExpr *Expr = MCSymbolRefExpr::create(
        getContext().getOrCreateSymbol(SymName), getContext());
    SMLoc EndLoc = getTok().getEndLoc();
    getParser().Lex();
    Operands.push_back(AlphaOperand::createExpr(Expr, StartLoc, EndLoc));
    return false;
  }

  // Handle `sym !specifier` and `sym +/- imm !specifier` before generic
  // expression parsing so '!' is never consumed as an infix operator.
  if (getLexer().is(AsmToken::Identifier)) {
    AsmToken Peek[3];
    size_t Count = getLexer().peekTokens(Peek);
    bool IsSymExclaim = Count >= 1 && Peek[0].is(AsmToken::Exclaim);
    bool IsSymAddSubExclaim =
        Count >= 3 &&
        (Peek[0].is(AsmToken::Plus) || Peek[0].is(AsmToken::Minus)) &&
        Peek[1].is(AsmToken::Integer) && Peek[2].is(AsmToken::Exclaim);
    if (IsSymExclaim || IsSymAddSubExclaim) {
      StringRef SymName = getTok().getString();
      const MCExpr *Expr = MCSymbolRefExpr::create(
          getContext().getOrCreateSymbol(SymName), getContext());
      SMLoc EndLoc = getTok().getEndLoc();
      getParser().Lex();
      if (IsSymAddSubExclaim) {
        bool IsSub = getLexer().is(AsmToken::Minus);
        getParser().Lex();
        const MCExpr *Addend =
            MCConstantExpr::create(getTok().getIntVal(), getContext());
        EndLoc = getTok().getEndLoc();
        getParser().Lex();
        Expr = IsSub ? MCBinaryExpr::createSub(Expr, Addend, getContext())
                     : MCBinaryExpr::createAdd(Expr, Addend, getContext());
      }
      Operands.push_back(AlphaOperand::createExpr(Expr, StartLoc, EndLoc));
      return false;
    }
  }

  // Track whether the operand began with a symbolic/non-numeric token so that
  // assembler-folded `.set` symbols on `ldah`/`lda` retain expression
  // semantics (allowing REFHI/REFLO high-half rounding).
  bool IsNumericStart = getLexer().is(AsmToken::Integer) ||
                        getLexer().is(AsmToken::Plus) ||
                        getLexer().is(AsmToken::Minus) ||
                        getLexer().is(AsmToken::LParen) ||
                        getLexer().is(AsmToken::Tilde);
  const MCExpr *Expr;
  SMLoc EndLoc;
  if (getParser().parseExpression(Expr, EndLoc))
    return true;
  if (IsCOFF && getLexer().is(AsmToken::Identifier) &&
      getTok().getString() == "..ng")
    getParser().Lex();
  Operands.push_back(
      AlphaOperand::createImm(Expr, StartLoc, EndLoc, /*IsExpr=*/!IsNumericStart));
  return false;
}

ParseStatus AlphaAsmParser::parseMemDispOperand(OperandVector &Operands) {
  // Let `($rb)` zero-displacement shorthand be parsed as `(` Reg `)`.
  if (isNextTokenParenReg())
    return ParseStatus::NoMatch;
  if (parseAlphaExpr(Operands, /*AllowDollarPrefix=*/false))
    return ParseStatus::Failure;
  if (getLexer().is(AsmToken::LParen)) {
    if (parseParenReg(Operands))
      return ParseStatus::Failure;
  }
  return ParseStatus::Success;
}

ParseStatus AlphaAsmParser::parseBranchTarget(OperandVector &Operands) {
  // For `br $ra, target` / `bsr $ra, target`, let the link register be parsed
  // as a register operand when followed by a comma.
  if (Operands.size() == 1) {
    if (getLexer().is(AsmToken::Dollar)) {
      AsmToken Peek[2];
      if (getLexer().peekTokens(Peek) == 2 && Peek[1].is(AsmToken::Comma))
        return ParseStatus::NoMatch;
    } else if (getLexer().is(AsmToken::Identifier) &&
               getLexer().peekTok().is(AsmToken::Comma)) {
      return ParseStatus::NoMatch;
    }
  }
  if (parseAlphaExpr(Operands, /*AllowDollarPrefix=*/true))
    return ParseStatus::Failure;
  return ParseStatus::Success;
}

ParseStatus AlphaAsmParser::parseCallPalOperand(OperandVector &Operands) {
  if (getLexer().is(AsmToken::Identifier)) {
    SMLoc S = getLoc();
    StringRef Ident = getTok().getString();
    if (auto Code = lookupPALCode(Ident, isCOFF())) {
      SMLoc E = getTok().getEndLoc();
      getParser().Lex();
      Operands.push_back(AlphaOperand::createImm(
          MCConstantExpr::create(*Code, getContext()), S, E));
      return ParseStatus::Success;
    }
  }
  return ParseStatus::NoMatch;
}

bool AlphaAsmParser::parseOperand(OperandVector &Operands, StringRef Mnemonic) {
  ParseStatus Result =
      MatchOperandParserImpl(Operands, Mnemonic, /*ParseForAllFeatures=*/true);
  if (Result.isSuccess())
    return false;
  if (Result.isFailure())
    return true;

  // Parenthesized register operand: `($rb)` in jumps, rpcc, cache hints, and
  // zero-displacement memory forms.
  if (isNextTokenParenReg())
    return parseParenReg(Operands);

  // Register operand (GPR or FPR, with optional '$' prefix).
  MCRegister Reg;
  SMLoc S, E;
  if (tryParseRegister(Reg, S, E).isSuccess()) {
    Operands.push_back(AlphaOperand::createReg(Reg, S, E));
    return false;
  }

  // Immediate or expression operand, optionally followed by `($rb)` (e.g.,
  // `fetch 0($16)`).
  if (parseAlphaExpr(Operands, /*AllowDollarPrefix=*/false))
    return true;
  if (getLexer().is(AsmToken::LParen))
    return parseParenReg(Operands);
  return false;
}

bool AlphaAsmParser::parseComma() {
  if (!parseOptionalToken(AsmToken::Comma))
    return Error(getLoc(), "expected ','");
  return false;
}

bool AlphaAsmParser::parseEndOfDirective() {
  if (getLexer().isNot(AsmToken::EndOfStatement))
    return Error(getLoc(), "unexpected token");
  getParser().Lex();
  return false;
}

bool AlphaAsmParser::parseEndOfInstruction() {
  if (getLexer().is(AsmToken::Exclaim)) {
    SMLoc SuffixLoc = getLoc();
    RelocLoc = SuffixLoc;
    getParser().Lex();
    if (getLexer().isNot(AsmToken::Identifier))
      return Error(SuffixLoc, "expected Alpha relocation suffix");

    StringRef Name = getTok().getString();
    RelocSpecifier = StringSwitch<Alpha::Specifier>(Name.lower())
                         .Case("literal", Alpha::S_LITERAL)
                         .Case("lituse_addr", Alpha::S_LITUSE_ADDR)
                         .Case("lituse_base", Alpha::S_LITUSE_BASE)
                         .Case("lituse_bytoff", Alpha::S_LITUSE_BYTOFF)
                         .Case("lituse_jsr", Alpha::S_LITUSE_JSR)
                         .Case("lituse_tlsgd", Alpha::S_LITUSE_TLSGD)
                         .Case("lituse_tlsldm", Alpha::S_LITUSE_TLSLDM)
                         .Case("lituse_jsrdirect", Alpha::S_LITUSE_JSRDIRECT)
                         .Case("gpdisp", Alpha::S_GPDISP)
                         .Case("gprelhigh", Alpha::S_GPRELHIGH)
                         .Case("gprellow", Alpha::S_GPRELLOW)
                         .Case("gprel", Alpha::S_GPREL16)
                         .Case("samegp", Alpha::S_BRSGP)
                         .Case("brsgp", Alpha::S_BRSGP)
                         .Case("tlsgd", Alpha::S_TLSGD)
                         .Case("tlsldm", Alpha::S_TLSLDM)
                         .Case("gotdtprel", Alpha::S_GOTDTPREL)
                         .Case("dtprelhi", Alpha::S_DTPRELHI)
                         .Case("dtprello", Alpha::S_DTPRELLO)
                         .Case("dtprel", Alpha::S_DTPREL16)
                         .Case("gottprel", Alpha::S_GOTTPREL)
                         .Case("tprelhi", Alpha::S_TPRELHI)
                         .Case("tprello", Alpha::S_TPRELLO)
                         .Case("tprel", Alpha::S_TPREL16)
                         .Case("refq3", Alpha::S_REFQ3)
                         .Case("refq2", Alpha::S_REFQ2)
                         .Case("refq1", Alpha::S_REFQ1)
                         .Case("secrelhi", Alpha::S_SECRELHI)
                         .Case("secrello", Alpha::S_SECRELLO)
                         .Default(Alpha::S_None);
    if (RelocSpecifier == Alpha::S_None)
      return Error(SuffixLoc, "unknown Alpha relocation suffix");
    getParser().Lex();

    if (getLexer().is(AsmToken::Exclaim)) {
      getParser().Lex();
      if (getLexer().isNot(AsmToken::Integer))
        return Error(getLoc(), "expected Alpha relocation sequence number");
      RelocSequence = getTok().getIntVal();
      getParser().Lex();
    }
  }
  if (getLexer().isNot(AsmToken::EndOfStatement))
    return Error(getLoc(), "unexpected token");
  getParser().Lex();
  return false;
}

bool AlphaAsmParser::parseInstruction(ParseInstructionInfo &/*Info*/,
                                      StringRef Name, SMLoc NameLoc,
                                      OperandVector &Operands) {
  RelocSpecifier = Alpha::S_None;
  RelocSequence.reset();

  std::string FullMnemonic = Name.lower();
  if (getLexer().is(AsmToken::Slash)) {
    std::string RawQual;
    while (getLexer().is(AsmToken::Slash)) {
      getParser().Lex();
      if (getLexer().isNot(AsmToken::Identifier))
        return Error(getLoc(),
                     "expected Alpha instruction qualifier after '/'");
      RawQual += getTok().getString().lower();
      getParser().Lex();
    }
    FullMnemonic += '/';
    FullMnemonic += canonicalizeQualifier(RawQual);
  }

  Operands.push_back(AlphaOperand::createToken(FullMnemonic, NameLoc));

  if (getLexer().is(AsmToken::EndOfStatement) ||
      getLexer().is(AsmToken::Exclaim))
    return parseEndOfInstruction();

  if (parseOperand(Operands, FullMnemonic))
    return true;

  while (parseOptionalToken(AsmToken::Comma)) {
    if (parseOperand(Operands, FullMnemonic))
      return true;
  }

  return parseEndOfInstruction();
}

//===----------------------------------------------------------------------===//
// Instruction Matching, Validation & Emission
//===----------------------------------------------------------------------===//

unsigned
AlphaAsmParser::validateTargetOperandClass(const MCParsedAsmOperand &AsmOp,
                                           unsigned Kind) {
  const AlphaOperand &Op = static_cast<const AlphaOperand &>(AsmOp);
  if (Kind == MCK_0 && Op.isConstantZero())
    return Match_Success;

  if (Kind == MCK_GPRC || Kind == MCK_R0RC || Kind == MCK_R16RC) {
    if (!Op.isReg())
      return Match_ExpectedReg;
    if (isFPR(Op.getReg()))
      return Match_ExpectedGPR;
  } else if (Kind == MCK_F4RC) {
    if (!Op.isReg())
      return Match_ExpectedReg;
    if (!isFPR(Op.getReg()))
      return Match_ExpectedFPR;
  }

  return Match_InvalidOperand;
}

unsigned AlphaAsmParser::checkTargetMatchPredicate(MCInst &Inst) {
  if (isCOFF())
    return Match_Success;

  // Enforce Alpha ELF ABI link/return/hint conventions.
  switch (Inst.getOpcode()) {
  case Alpha::BR_R:
    if (Inst.getOperand(0).getReg() != Alpha::R31)
      return Match_InvalidBRLinkReg;
    break;
  case Alpha::BSR_R:
    if (Inst.getOperand(0).getReg() != Alpha::R26)
      return Match_InvalidBSRLinkReg;
    break;
  case Alpha::RET_R:
    if (Inst.getOperand(0).getReg() != Alpha::R31)
      return Match_InvalidRetDestReg;
    if (Inst.getOperand(1).getReg() != Alpha::R26)
      return Match_InvalidRetAddrReg;
    if (!Inst.getOperand(2).isImm() || Inst.getOperand(2).getImm() != 1)
      return Match_InvalidRetHint;
    break;
  case Alpha::JSR_R:
    if (Inst.getOperand(0).getReg() != Alpha::R26)
      return Match_InvalidJSRDestReg;
    if (Inst.getOperand(1).getReg() != Alpha::R27)
      return Match_InvalidJSRPVReg;
    if (!Inst.getOperand(2).isImm() || Inst.getOperand(2).getImm() != 0)
      return Match_InvalidJSRHint;
    break;
  default:
    break;
  }
  return Match_Success;
}

bool AlphaAsmParser::validateELFRelocSequence(unsigned Opcode, SMLoc IDLoc) {
  if (!isELF())
    return false;

  if (RelocSpecifier == Alpha::S_GPDISP && !RelocSequence)
    return Error(RelocLoc, "!gpdisp requires an explicit sequence number");

  switch (RelocSpecifier) {
  case Alpha::S_LITERAL:
  case Alpha::S_TLSGD:
  case Alpha::S_TLSLDM:
    ActiveLiteralSequence = RelocSequence;
    break;
  case Alpha::S_LITUSE_ADDR:
  case Alpha::S_LITUSE_BASE:
  case Alpha::S_LITUSE_BYTOFF:
  case Alpha::S_LITUSE_JSR:
  case Alpha::S_LITUSE_TLSGD:
  case Alpha::S_LITUSE_TLSLDM:
  case Alpha::S_LITUSE_JSRDIRECT:
    if (RelocSequence) {
      if (!ActiveLiteralSequence)
        return Error(RelocLoc,
                     "explicit !lituse sequence has no preceding literal");
      if (RelocSequence != ActiveLiteralSequence)
        return Error(RelocLoc, "mismatched explicit !lituse sequence number");
    }
    break;
  default:
    break;
  }

  if (!PendingGPDISPSequence) {
    if (RelocSpecifier != Alpha::S_GPDISP || !RelocSequence)
      return false;
    if (Opcode != Alpha::LDAH)
      return Error(IDLoc, "explicit !gpdisp sequence must start with ldah");
    PendingGPDISPSequence = RelocSequence;
    PendingGPDISPLoc = RelocLoc;
    PendingGPDISPInterrupted = false;
    return false;
  }

  if (PendingGPDISPInterrupted) {
    PendingGPDISPSequence.reset();
    return Error(IDLoc, "explicit !gpdisp sequence pairs must be adjacent");
  }
  if (RelocSpecifier != Alpha::S_GPDISP || !RelocSequence) {
    PendingGPDISPSequence.reset();
    return Error(IDLoc,
                 "expected adjacent lda with matching explicit !gpdisp "
                 "sequence");
  }
  if (RelocSequence != PendingGPDISPSequence) {
    PendingGPDISPSequence.reset();
    return Error(RelocLoc, "mismatched explicit !gpdisp sequence number");
  }
  if (Opcode != Alpha::LDA) {
    PendingGPDISPSequence.reset();
    return Error(IDLoc, "explicit !gpdisp sequence must end with lda");
  }

  PendingGPDISPSequence.reset();
  PendingGPDISPInterrupted = false;
  return false;
}

void AlphaAsmParser::attachRelocSpecifier(MCInst &Inst) {
  if (RelocSpecifier == Alpha::S_None)
    return;

  if (isLituseSpecifier(RelocSpecifier)) {
    const MCExpr *Zero = MCConstantExpr::create(0, getContext());
    Inst.addOperand(MCOperand::createExpr(
        MCSpecifierExpr::create(Zero, RelocSpecifier, getContext())));
    return;
  }

  for (unsigned I = 0, E = Inst.getNumOperands(); I != E; ++I) {
    MCOperand &MO = Inst.getOperand(I);
    if (MO.isImm() || MO.isExpr()) {
      const MCExpr *SubExpr =
          MO.isExpr() ? MO.getExpr()
                      : MCConstantExpr::create(MO.getImm(), getContext());
      MO = MCOperand::createExpr(
          MCSpecifierExpr::create(SubExpr, RelocSpecifier, getContext()));
      return;
    }
  }

  const MCExpr *Zero = MCConstantExpr::create(0, getContext());
  Inst.addOperand(MCOperand::createExpr(
      MCSpecifierExpr::create(Zero, RelocSpecifier, getContext())));
}

void AlphaAsmParser::emitLDA(MCStreamer &Out, SMLoc Loc, unsigned Opc,
                             MCRegister Dst, int64_t Disp, MCRegister Base) {
  MCInst Inst;
  Inst.setLoc(Loc);
  Inst.setOpcode(Opc);
  Inst.addOperand(MCOperand::createReg(Dst));
  Inst.addOperand(MCOperand::createImm(Disp));
  Inst.addOperand(MCOperand::createReg(Base));
  Out.emitInstruction(Inst, getSTI());
}

void AlphaAsmParser::emitLoadImm32(MCStreamer &Out, SMLoc Loc, MCRegister Dst,
                                   int32_t Val) {
  int64_t SVal = static_cast<int64_t>(Val);
  if (isInt<16>(SVal)) {
    emitLDA(Out, Loc, Alpha::LDA, Dst, SVal, Alpha::R31);
    return;
  }
  int16_t Lo = static_cast<int16_t>(SVal & 0xFFFF);
  int64_t Hi = (SVal - static_cast<int64_t>(Lo)) >> 16;
  if (isInt<16>(Hi)) {
    emitLDA(Out, Loc, Alpha::LDAH, Dst, Hi, Alpha::R31);
    if (Lo != 0)
      emitLDA(Out, Loc, Alpha::LDA, Dst, Lo, Dst);
    return;
  }
  // Corner case: 0x7FFF8000..0x7FFFFFFF where (Val - Lo) >> 16 == +32768.
  // Build 0xFFFFFFFF_7FFFxxxx via ldah -32768 + lda Lo, then sign-extend the
  // positive 32-bit value via addl $dst, $31, $dst.
  emitLDA(Out, Loc, Alpha::LDAH, Dst, -32768, Alpha::R31);
  emitLDA(Out, Loc, Alpha::LDA, Dst, Lo, Dst);
  MCInst AddL;
  AddL.setLoc(Loc);
  AddL.setOpcode(Alpha::ADDLr);
  AddL.addOperand(MCOperand::createReg(Dst));
  AddL.addOperand(MCOperand::createReg(Dst));
  AddL.addOperand(MCOperand::createReg(Alpha::R31));
  Out.emitInstruction(AddL, getSTI());
}

void AlphaAsmParser::emitLoadImm64(MCStreamer &Out, SMLoc Loc, MCRegister Dst,
                                   int64_t Val) {
  if (isInt<32>(Val)) {
    emitLoadImm32(Out, Loc, Dst, static_cast<int32_t>(Val));
    return;
  }
  uint64_t UVal = static_cast<uint64_t>(Val);
  int16_t Lo16 = static_cast<int16_t>(UVal & 0xFFFF);
  uint64_t Rem1 = UVal - static_cast<uint64_t>(static_cast<int64_t>(Lo16));
  int16_t Mid16 = static_cast<int16_t>((Rem1 >> 16) & 0xFFFF);
  uint64_t Rem2 =
      Rem1 - (static_cast<uint64_t>(static_cast<int64_t>(Mid16)) << 16);
  int32_t Hi32 = static_cast<int32_t>(Rem2 >> 32);

  emitLoadImm32(Out, Loc, Dst, Hi32);
  MCInst Shl;
  Shl.setLoc(Loc);
  Shl.setOpcode(Alpha::SLi);
  Shl.addOperand(MCOperand::createReg(Dst));
  Shl.addOperand(MCOperand::createReg(Dst));
  Shl.addOperand(MCOperand::createImm(32));
  Out.emitInstruction(Shl, getSTI());

  if (Mid16 != 0)
    emitLDA(Out, Loc, Alpha::LDAH, Dst, Mid16, Dst);
  if (Lo16 != 0)
    emitLDA(Out, Loc, Alpha::LDA, Dst, Lo16, Dst);
}

bool AlphaAsmParser::processInstruction(MCInst &Inst, SMLoc IDLoc,
                                        OperandVector &/*Operands*/,
                                        MCStreamer &Out) {
  Inst.setLoc(IDLoc);

  switch (Inst.getOpcode()) {
  case Alpha::PseudoLDIL:
    if (validateELFRelocSequence(Inst.getOpcode(), IDLoc))
      return true;
    emitLoadImm32(Out, IDLoc, Inst.getOperand(0).getReg(),
                  static_cast<int32_t>(Inst.getOperand(1).getImm()));
    return false;

  case Alpha::PseudoLDIQ:
  case Alpha::PseudoMOVi:
    if (validateELFRelocSequence(Inst.getOpcode(), IDLoc))
      return true;
    emitLoadImm64(Out, IDLoc, Inst.getOperand(0).getReg(),
                  Inst.getOperand(1).getImm());
    return false;

  case Alpha::PseudoLDAImm: {
    MCRegister Dst = Inst.getOperand(0).getReg();
    MCOperand DispOp = Inst.getOperand(1);
    if (RelocSpecifier == Alpha::S_None && DispOp.isImm() &&
        !isInt<16>(DispOp.getImm())) {
      if (validateELFRelocSequence(Alpha::LDA, IDLoc))
        return true;
      emitLoadImm64(Out, IDLoc, Dst, DispOp.getImm());
      return false;
    }
    Inst.clear();
    Inst.setLoc(IDLoc);
    Inst.setOpcode(Alpha::LDA);
    Inst.addOperand(MCOperand::createReg(Dst));
    Inst.addOperand(DispOp);
    Inst.addOperand(MCOperand::createReg(Alpha::R31));
    break;
  }

  case Alpha::LDAH:
    // Use LDAHr when a symbolic/expression displacement has no explicit ELF
    // specifier so AlphaMCCodeEmitter emits REFHI (with high-half rounding).
    if (RelocSpecifier == Alpha::S_None && Inst.getOperand(1).isExpr())
      Inst.setOpcode(Alpha::LDAHr);
    break;

  case Alpha::RPCC_R:
    if (Inst.getOperand(1).getReg() == Alpha::R31) {
      MCRegister Ra = Inst.getOperand(0).getReg();
      Inst.clear();
      Inst.setLoc(IDLoc);
      Inst.setOpcode(Alpha::RPCC);
      Inst.addOperand(MCOperand::createReg(Ra));
    }
    break;

  case Alpha::MF_FPCR3:
  case Alpha::MT_FPCR3: {
    MCRegister Op0 = Inst.getOperand(0).getReg();
    MCRegister Op1 = Inst.getOperand(1).getReg();
    MCRegister Op2 = Inst.getOperand(2).getReg();
    if (Op0 == Op1 && Op0 == Op2) {
      unsigned ShortOpc =
          Inst.getOpcode() == Alpha::MF_FPCR3 ? Alpha::MF_FPCR : Alpha::MT_FPCR;
      Inst.clear();
      Inst.setLoc(IDLoc);
      Inst.setOpcode(ShortOpc);
      Inst.addOperand(MCOperand::createReg(Op0));
    }
    break;
  }

  default:
    break;
  }

  unsigned ValidatedOpc =
      Inst.getOpcode() == Alpha::LDAHr ? Alpha::LDAH : Inst.getOpcode();
  if (validateELFRelocSequence(ValidatedOpc, IDLoc))
    return true;

  attachRelocSpecifier(Inst);
  Out.emitInstruction(Inst, getSTI());
  return false;
}

bool AlphaAsmParser::matchAndEmitInstruction(SMLoc IDLoc, unsigned &Opcode,
                                             OperandVector &Operands,
                                             MCStreamer &Out,
                                             uint64_t &ErrorInfo,
                                             bool MatchingInlineAsm) {
  MCInst Inst;
  FeatureBitset MissingFeatures;
  unsigned Result = MatchInstructionImpl(Operands, Inst, ErrorInfo,
                                         MissingFeatures, MatchingInlineAsm);
  if (Result > FIRST_TARGET_MATCH_RESULT_TY && ErrorInfo != ~0ULL &&
      ErrorInfo >= Operands.size())
    return Error(IDLoc, "too few operands for instruction");

  switch (Result) {
  case Match_Success:
    Opcode = Inst.getOpcode();
    return processInstruction(Inst, IDLoc, Operands, Out);

  case Match_MissingFeature: {
    std::string Msg = "instruction requires the following:";
    bool FirstFeature = true;
    for (unsigned Feature : MissingFeatures) {
      Msg += FirstFeature ? " " : ", ";
      Msg += getSubtargetFeatureName(Feature);
      FirstFeature = false;
    }
    return Error(IDLoc, Msg);
  }

  case Match_MnemonicFail: {
    FeatureBitset FBS = ComputeAvailableFeatures(getSTI().getFeatureBits());
    std::string Suggestion = AlphaMnemonicSpellCheck(
        static_cast<AlphaOperand &>(*Operands[0]).getToken(), FBS, 0);
    return Error(IDLoc, "unrecognized instruction mnemonic" + Suggestion);
  }

  case Match_InvalidOperand: {
    SMLoc ErrorLoc = IDLoc;
    if (ErrorInfo != ~0ULL) {
      if (ErrorInfo >= Operands.size())
        return Error(ErrorLoc, "too few operands for instruction");
      ErrorLoc = static_cast<AlphaOperand &>(*Operands[ErrorInfo]).getStartLoc();
      if (ErrorLoc == SMLoc())
        ErrorLoc = IDLoc;
    }
    return Error(ErrorLoc, "invalid operand for instruction");
  }

  case Match_InvalidTiedOperand:
    return Error(IDLoc, "invalid tied operand for instruction");

  case Match_ExpectedReg: {
    SMLoc ErrorLoc =
        (ErrorInfo < Operands.size()) ? Operands[ErrorInfo]->getStartLoc()
                                      : IDLoc;
    return Error(ErrorLoc, "expected Alpha register");
  }

  case Match_ExpectedGPR: {
    SMLoc ErrorLoc =
        (ErrorInfo < Operands.size()) ? Operands[ErrorInfo]->getStartLoc()
                                      : IDLoc;
    return Error(ErrorLoc, "expected Alpha integer register");
  }

  case Match_ExpectedFPR: {
    SMLoc ErrorLoc =
        (ErrorInfo < Operands.size()) ? Operands[ErrorInfo]->getStartLoc()
                                      : IDLoc;
    return Error(ErrorLoc, "expected Alpha floating-point register");
  }

  case Match_InvalidBRLinkReg:
    return Error(Operands.size() > 1 ? Operands[1]->getStartLoc() : IDLoc,
                 "br link register must be $31");

  case Match_InvalidBSRLinkReg:
    return Error(Operands.size() > 1 ? Operands[1]->getStartLoc() : IDLoc,
                 "bsr link register must be $26");

  case Match_InvalidRetDestReg:
    return Error(Operands.size() > 1 ? Operands[1]->getStartLoc() : IDLoc,
                 "ret destination register must be $31");

  case Match_InvalidRetAddrReg:
    return Error(Operands.size() > 3 ? Operands[3]->getStartLoc() : IDLoc,
                 "ret return-address register must be $26");

  case Match_InvalidRetHint:
    return Error(Operands.size() > 5 ? Operands[5]->getStartLoc() : IDLoc,
                 "ret hint must be 1");

  case Match_InvalidJSRDestReg:
    return Error(Operands.size() > 1 ? Operands[1]->getStartLoc() : IDLoc,
                 "jsr destination register must be $26");

  case Match_InvalidJSRPVReg:
    return Error(Operands.size() > 3 ? Operands[3]->getStartLoc() : IDLoc,
                 "jsr procedure-value register must be $27");

  case Match_InvalidJSRHint:
    return Error(Operands.size() > 5 ? Operands[5]->getStartLoc() : IDLoc,
                 "non-zero jsr hints are unsupported");

  case Match_InvalidUImm8: {
    SMLoc ErrorLoc =
        (ErrorInfo < Operands.size()) ? Operands[ErrorInfo]->getStartLoc()
                                      : IDLoc;
    return Error(ErrorLoc, "Alpha literal operand out of range");
  }

  case Match_InvalidSImm14: {
    SMLoc ErrorLoc =
        (ErrorInfo < Operands.size()) ? Operands[ErrorInfo]->getStartLoc()
                                      : IDLoc;
    return Error(ErrorLoc, "Alpha jump hint displacement out of range");
  }

  case Match_InvalidMemDisp: {
    SMLoc ErrorLoc =
        (ErrorInfo < Operands.size()) ? Operands[ErrorInfo]->getStartLoc()
                                      : IDLoc;
    return Error(ErrorLoc, "Alpha memory displacement out of range");
  }

  case Match_InvalidBranchTarget: {
    SMLoc ErrorLoc =
        (ErrorInfo < Operands.size()) ? Operands[ErrorInfo]->getStartLoc()
                                      : IDLoc;
    return Error(ErrorLoc, "Alpha branch displacement out of range");
  }

  case Match_InvalidCallPal: {
    SMLoc ErrorLoc =
        (ErrorInfo < Operands.size()) ? Operands[ErrorInfo]->getStartLoc()
                                      : IDLoc;
    return Error(ErrorLoc, "Alpha call_pal function out of range");
  }

  case Match_InvalidImm64: {
    SMLoc ErrorLoc =
        (ErrorInfo < Operands.size()) ? Operands[ErrorInfo]->getStartLoc()
                                      : IDLoc;
    return Error(ErrorLoc, "expected integer immediate");
  }

  default:
    return Error(IDLoc, "invalid operand for instruction");
  }
}

void AlphaAsmParser::onEndOfFile() {
  if (PendingGPDISPSequence)
    Error(PendingGPDISPLoc, "unpaired explicit !gpdisp sequence");
}

//===----------------------------------------------------------------------===//
// Assembler Directives (.gprel32, .usepv, .set, .sdata, .ent, .frame, .end...)
//===----------------------------------------------------------------------===//

bool AlphaAsmParser::ParseDirective(AsmToken DirectiveID) {
  if (PendingGPDISPSequence)
    PendingGPDISPInterrupted = true;

  StringRef Directive = DirectiveID.getString();
  std::string LowerDir = Directive.lower();

  if (LowerDir == ".gprel32") {
    SMLoc Loc = getLoc();
    const MCExpr *Expr;
    if (getParser().parseExpression(Expr)) {
      getParser().eatToEndOfStatement();
      return false;
    }
    Expr = MCSpecifierExpr::create(Expr, Alpha::S_GPREL32, getContext());
    getStreamer().emitValue(Expr, 4, Loc);
    if (parseEndOfDirective())
      getParser().eatToEndOfStatement();
    return false;
  }

  if (LowerDir == ".usepv") {
    if (!isELF()) {
      Error(DirectiveID.getLoc(), ".usepv requires Alpha ELF");
      getParser().eatToEndOfStatement();
      return false;
    }
    if (getLexer().isNot(AsmToken::Identifier)) {
      Error(getLoc(), "expected symbol name");
      getParser().eatToEndOfStatement();
      return false;
    }
    MCSymbol *Symbol = getContext().getOrCreateSymbol(getTok().getString());
    getParser().Lex();
    if (parseComma()) {
      getParser().eatToEndOfStatement();
      return false;
    }
    if (getLexer().isNot(AsmToken::Identifier)) {
      Error(getLoc(), "expected 'no' or 'std' after .usepv symbol");
      getParser().eatToEndOfStatement();
      return false;
    }
    StringRef Kind = getTok().getString();
    if (!Kind.equals_insensitive("no") && !Kind.equals_insensitive("std")) {
      Error(getLoc(), "expected 'no' or 'std' after .usepv symbol");
      getParser().eatToEndOfStatement();
      return false;
    }
    std::string LowerKind = Kind.lower();
    getParser().Lex();
    if (auto *TS = static_cast<AlphaTargetStreamer *>(
            getStreamer().getTargetStreamer()))
      TS->emitDirectiveUsePV(Symbol, LowerKind);
    if (parseEndOfDirective())
      getParser().eatToEndOfStatement();
    return false;
  }

  // Intercept assembler option forms of `.set` (e.g. `.set noreorder`,
  // `.set noat`) while letting symbol assignments (`.set sym, expr`) fall
  // through to the generic parser.
  if (LowerDir == ".set") {
    if (getLexer().is(AsmToken::Identifier) &&
        getLexer().peekTok().isNot(AsmToken::Comma)) {
      std::string Opt = getTok().getString().lower();
      bool IsAsmOpt =
          StringSwitch<bool>(Opt)
              .Cases({"reorder", "noreorder", "at", "noat"}, true)
              .Cases({"macro", "nomacro", "volatile", "novolatile"}, true)
              .Cases({"move", "nomove", "bopt", "nobopt"}, true)
              .Default(false);
      if (IsAsmOpt) {
        getParser().Lex();
        if (parseEndOfDirective())
          getParser().eatToEndOfStatement();
        return false;
      }
    }
    return true;
  }

  if (LowerDir == ".sdata" && isCOFF()) {
    MCSection *SData = getContext().getCOFFSection(
        ".sdata", COFF::IMAGE_SCN_CNT_INITIALIZED_DATA |
                      COFF::IMAGE_SCN_MEM_READ | COFF::IMAGE_SCN_MEM_WRITE);
    getStreamer().switchSection(SData);
    if (parseEndOfDirective())
      getParser().eatToEndOfStatement();
    return false;
  }

  if (LowerDir == ".ent")
    return parseDirectiveEnt();
  if (LowerDir == ".aent")
    return parseDirectiveAent();
  if (LowerDir == ".frame")
    return parseDirectiveFrame();
  if (LowerDir == ".mask")
    return parseDirectiveMask(/*IsFP=*/false);
  if (LowerDir == ".fmask")
    return parseDirectiveMask(/*IsFP=*/true);
  if (LowerDir == ".prologue")
    return parseDirectivePrologue();
  if (LowerDir == ".edata")
    return parseDirectiveEdata();
  if (LowerDir == ".eflag")
    return parseDirectiveEflag();
  if (LowerDir == ".end")
    return parseDirectiveEnd();

  if (LowerDir == ".livereg" || LowerDir == ".save_ra") {
    getParser().eatToEndOfStatement();
    return false;
  }

  return true;
}

void AlphaAsmParser::markFunctionSymbol(MCSymbol *Sym) {
  if (isCOFF()) {
    getStreamer().beginCOFFSymbolDef(Sym);
    getStreamer().emitCOFFSymbolType(COFF::IMAGE_SYM_DTYPE_FUNCTION
                                     << COFF::SCT_COMPLEX_TYPE_SHIFT);
    getStreamer().endCOFFSymbolDef();
  } else if (isELF()) {
    getStreamer().emitSymbolAttribute(Sym, MCSA_ELF_TypeFunction);
  }
}

bool AlphaAsmParser::parseDirectiveEnt() {
  StringRef Name;
  if (getParser().parseIdentifier(Name)) {
    Error(getLoc(), "expected procedure name in .ent");
    getParser().eatToEndOfStatement();
    return false;
  }
  if (parseOptionalToken(AsmToken::Comma)) {
    int64_t LexLevel = 0;
    if (getParser().parseAbsoluteExpression(LexLevel)) {
      getParser().eatToEndOfStatement();
      return false;
    }
  }
  if (parseEndOfDirective())
    getParser().eatToEndOfStatement();

  CurProc = ProcInfo{};
  CurProc.Active = true;
  CurProc.FuncSym = getContext().getOrCreateSymbol(Name);
  CurProc.ExceptionHandler = PendingExceptionHandler;
  CurProc.HandlerData = PendingHandlerData;
  CurProc.EFlag = PendingEFlag;
  PendingExceptionHandler = nullptr;
  PendingHandlerData = nullptr;
  PendingEFlag = 0;

  if (getStreamer().getCurrentSectionOnly()) {
    CurProc.BeginFallbackSym =
        getContext().createTempSymbol(Twine(Name) + "$begin");
    getStreamer().emitLabel(CurProc.BeginFallbackSym);
  }
  markFunctionSymbol(CurProc.FuncSym);
  return false;
}

bool AlphaAsmParser::parseDirectiveAent() {
  StringRef Name;
  if (getParser().parseIdentifier(Name)) {
    Error(getLoc(), "expected symbol name in .aent");
    getParser().eatToEndOfStatement();
    return false;
  }
  if (parseOptionalToken(AsmToken::Comma)) {
    int64_t LexLevel = 0;
    if (getParser().parseAbsoluteExpression(LexLevel)) {
      getParser().eatToEndOfStatement();
      return false;
    }
  }
  if (parseEndOfDirective())
    getParser().eatToEndOfStatement();

  MCSymbol *AltSym = getContext().getOrCreateSymbol(Name);
  markFunctionSymbol(AltSym);
  return false;
}

bool AlphaAsmParser::parseDirectiveFrame() {
  MCRegister FrameReg, RetReg;
  int64_t FrameSize = 0;
  int64_t LocalOffset = 0;

  if (parseGPRReg(FrameReg) || parseComma() ||
      getParser().parseAbsoluteExpression(FrameSize) || parseComma() ||
      parseGPRReg(RetReg)) {
    getParser().eatToEndOfStatement();
    return false;
  }
  if (parseOptionalToken(AsmToken::Comma)) {
    if (getParser().parseAbsoluteExpression(LocalOffset)) {
      getParser().eatToEndOfStatement();
      return false;
    }
  }
  if (parseEndOfDirective())
    getParser().eatToEndOfStatement();

  if (CurProc.Active) {
    CurProc.FrameReg = FrameReg;
    CurProc.FrameSize = FrameSize;
    CurProc.ReturnReg = RetReg;
    CurProc.LocalOffset = LocalOffset;
  }
  return false;
}

bool AlphaAsmParser::parseDirectiveMask(bool IsFP) {
  int64_t Mask = 0, Offset = 0;
  if (getParser().parseAbsoluteExpression(Mask) || parseComma() ||
      getParser().parseAbsoluteExpression(Offset)) {
    getParser().eatToEndOfStatement();
    return false;
  }
  if (parseEndOfDirective())
    getParser().eatToEndOfStatement();

  if (CurProc.Active) {
    if (IsFP) {
      CurProc.FPMask = static_cast<uint64_t>(Mask);
      CurProc.FPMaskOffset = Offset;
    } else {
      CurProc.IntMask = static_cast<uint64_t>(Mask);
      CurProc.IntMaskOffset = Offset;
    }
  }
  return false;
}

bool AlphaAsmParser::parseDirectivePrologue() {
  int64_t Flag = 1;
  if (getLexer().isNot(AsmToken::EndOfStatement)) {
    if (getParser().parseAbsoluteExpression(Flag)) {
      getParser().eatToEndOfStatement();
      return false;
    }
  }
  if (parseEndOfDirective())
    getParser().eatToEndOfStatement();

  if (CurProc.Active) {
    CurProc.PrologueFlag = Flag;
    if (Flag != 0) {
      CurProc.PrologEndSym = getContext().createTempSymbol(
          Twine(CurProc.FuncSym->getName()) + "$prolog");
      getStreamer().emitLabel(CurProc.PrologEndSym);
    } else {
      CurProc.PrologEndSym = nullptr;
    }
  }
  return false;
}

bool AlphaAsmParser::parseDirectiveEdata() {
  const MCExpr *HandlerExpr = nullptr;
  const MCExpr *DataExpr = nullptr;

  if (getLexer().is(AsmToken::Integer) || getLexer().is(AsmToken::Plus) ||
      getLexer().is(AsmToken::Minus)) {
    int64_t Flag = 0;
    if (getParser().parseAbsoluteExpression(Flag)) {
      getParser().eatToEndOfStatement();
      return false;
    }
    if (Flag == 0) {
      // `.edata 0` clears exception handler data.
      getParser().eatToEndOfStatement();
    } else {
      if (parseOptionalToken(AsmToken::Comma)) {
        if (getParser().parseExpression(HandlerExpr)) {
          getParser().eatToEndOfStatement();
          return false;
        }
        if (parseOptionalToken(AsmToken::Comma)) {
          if (getParser().parseExpression(DataExpr)) {
            getParser().eatToEndOfStatement();
            return false;
          }
        }
      }
      if (parseEndOfDirective())
        getParser().eatToEndOfStatement();
    }
  } else if (getLexer().isNot(AsmToken::EndOfStatement)) {
    if (getParser().parseExpression(HandlerExpr)) {
      getParser().eatToEndOfStatement();
      return false;
    }
    if (parseOptionalToken(AsmToken::Comma)) {
      if (getParser().parseExpression(DataExpr)) {
        getParser().eatToEndOfStatement();
        return false;
      }
    }
    if (parseEndOfDirective())
      getParser().eatToEndOfStatement();
  } else {
    getParser().Lex();
  }

  if (CurProc.Active) {
    CurProc.ExceptionHandler = HandlerExpr;
    CurProc.HandlerData = DataExpr;
  } else {
    PendingExceptionHandler = HandlerExpr;
    PendingHandlerData = DataExpr;
  }
  return false;
}

bool AlphaAsmParser::parseDirectiveEflag() {
  int64_t Flags = 0;
  if (getParser().parseAbsoluteExpression(Flags)) {
    getParser().eatToEndOfStatement();
    return false;
  }
  if (parseEndOfDirective())
    getParser().eatToEndOfStatement();

  if (CurProc.Active)
    CurProc.EFlag = Flags;
  else
    PendingEFlag = Flags;
  return false;
}

bool AlphaAsmParser::parseDirectiveEnd() {
  if (getLexer().isNot(AsmToken::EndOfStatement)) {
    StringRef Name;
    if (getParser().parseIdentifier(Name)) {
      getParser().eatToEndOfStatement();
      return false;
    }
  }
  if (parseEndOfDirective())
    getParser().eatToEndOfStatement();

  if (!CurProc.Active)
    return false;

  if (isCOFF()) {
    MCSymbol *EndSym = getContext().createTempSymbol(
        Twine(CurProc.FuncSym->getName()) + "$end");
    getStreamer().emitLabel(EndSym);

    MCSymbol *BeginSym = CurProc.FuncSym->isDefined()
                             ? CurProc.FuncSym
                             : CurProc.BeginFallbackSym;
    if (BeginSym) {
      if (auto *TS = static_cast<AlphaTargetStreamer *>(
              getStreamer().getTargetStreamer())) {
        TS->emitCOFFRuntimeFunction(BeginSym, EndSym, CurProc.ExceptionHandler,
                                    CurProc.HandlerData, CurProc.PrologEndSym);
      }
    }
  } else if (isELF()) {
    if (CurProc.FuncSym && CurProc.FuncSym->isDefined()) {
      MCSymbol *EndSym = getContext().createTempSymbol(
          Twine(CurProc.FuncSym->getName()) + "$end");
      getStreamer().emitLabel(EndSym);
      const MCExpr *SizeExpr = MCBinaryExpr::createSub(
          MCSymbolRefExpr::create(EndSym, getContext()),
          MCSymbolRefExpr::create(CurProc.FuncSym, getContext()), getContext());
      getStreamer().emitELFSize(CurProc.FuncSym, SizeExpr);
    }
  }

  CurProc = ProcInfo{};
  return false;
}

extern "C" LLVM_ABI LLVM_EXTERNAL_VISIBILITY void
LLVMInitializeAlphaAsmParser() {
  RegisterMCAsmParser<AlphaAsmParser> X(getTheAlphaTarget());
  RegisterMCAsmParser<AlphaAsmParser> Y(getTheAlpha32Target());
}
