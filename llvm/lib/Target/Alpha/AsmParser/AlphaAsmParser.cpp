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
#include "llvm/Support/Compiler.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/raw_ostream.h"
#include <optional>
#include <string>

using namespace llvm;

#define GET_REGISTER_MATCHER
#include "AlphaGenAsmMatcher.inc"

namespace {

class AlphaOperand : public MCParsedAsmOperand {
public:
  enum KindTy { Token, Register, Immediate, Expression } Kind;

private:
  StringRef Tok;
  MCRegister Reg = 0;
  int64_t Imm = 0;
  const MCExpr *Expr = nullptr;
  SMLoc StartLoc;
  SMLoc EndLoc;

  AlphaOperand(KindTy Kind, SMLoc StartLoc, SMLoc EndLoc)
      : Kind(Kind), StartLoc(StartLoc), EndLoc(EndLoc) {}

public:
  static std::unique_ptr<AlphaOperand> createToken(StringRef Tok, SMLoc Loc) {
    auto Op = std::unique_ptr<AlphaOperand>(new AlphaOperand(Token, Loc, Loc));
    Op->Tok = Tok;
    return Op;
  }

  static std::unique_ptr<AlphaOperand> createReg(MCRegister Reg, SMLoc StartLoc,
                                                 SMLoc EndLoc) {
    auto Op = std::unique_ptr<AlphaOperand>(
        new AlphaOperand(Register, StartLoc, EndLoc));
    Op->Reg = Reg;
    return Op;
  }

  static std::unique_ptr<AlphaOperand> createImm(int64_t Imm, SMLoc StartLoc,
                                                 SMLoc EndLoc) {
    auto Op = std::unique_ptr<AlphaOperand>(
        new AlphaOperand(Immediate, StartLoc, EndLoc));
    Op->Imm = Imm;
    return Op;
  }

  static std::unique_ptr<AlphaOperand> createExpr(const MCExpr *Expr,
                                                  SMLoc StartLoc,
                                                  SMLoc EndLoc) {
    auto Op = std::unique_ptr<AlphaOperand>(
        new AlphaOperand(Expression, StartLoc, EndLoc));
    Op->Expr = Expr;
    return Op;
  }

  bool isToken() const override { return Kind == Token; }
  bool isImm() const override { return Kind == Immediate; }
  bool isReg() const override { return Kind == Register; }
  bool isExpr() const { return Kind == Expression; }
  bool isMem() const override { return false; }

  MCRegister getReg() const override { return Reg; }
  int64_t getImm() const { return Imm; }
  const MCExpr *getExpr() const { return Expr; }
  StringRef getToken() const { return Tok; }

  SMLoc getStartLoc() const override { return StartLoc; }
  SMLoc getEndLoc() const override { return EndLoc; }

  void print(raw_ostream &OS, const MCAsmInfo &MAI) const override {
    switch (Kind) {
    case Token:
      OS << Tok;
      break;
    case Register:
      OS << "register";
      break;
    case Immediate:
      OS << Imm;
      break;
    case Expression:
      OS << "expression";
      break;
    }
  }
};

class AlphaAsmParser : public MCTargetAsmParser {
  // Instruction classification used between parseInstruction and
  // matchAndEmitInstruction.
  enum class ParsedKind {
    None,
    MCInstStandard,
    Operate,
    UnaryOperate,
    Amask,
    Memory,
    StoreCond,
    Prefetch,        // fetch, fetch_m, ecb, wh64, wh64en
    FP3Op,           // adds..divt (all qualifiers), cmpt*, cpys*
    FP2Op,           // sqrts/sqrtt, cvt* (all qualifiers)
    FPCmov,          // fcmov*
    IntToFP,         // itofs, itoft
    FPToInt,         // ftois, ftoit
    FPCR,            // mf_fpcr, mt_fpcr
    BranchCond,      // beq..blbs, fbeq..fbge
    BranchUncond,    // br, bsr
    Jump,            // jmp, jsr, ret, jsr_coroutine
    PAL,             // call_pal
    RPCC,            // rpcc
    SingleReg,       // implver
    MacroNop,        // nop
    MacroFNop,       // fnop
    MacroClr,        // clr
    MacroMov,        // mov
    MacroFMov,       // fmov
    MacroFAbs,       // fabs
    MacroFNeg,       // fneg
    MacroNot,        // not
    MacroNegL,       // negl
    MacroNegQ,       // negq
    MacroSextL,      // sextl
    MacroLdiL,       // ldil
    MacroLdiQ,       // ldiq
  };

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

  Alpha::Specifier RelocSpecifier = Alpha::S_None;
  std::optional<int64_t> RelocSequence;
  std::optional<int64_t> ActiveLiteralSequence;
  std::optional<int64_t> PendingGPDISPSequence;
  SMLoc CurrentInstructionLoc;
  SMLoc RelocLoc;
  SMLoc PendingGPDISPLoc;
  unsigned CurrentOpcode = 0;
  bool PendingGPDISPInterrupted = false;

  // Per-instruction parsed metadata.
  ParsedKind CurKind = ParsedKind::None;
  std::string CurMnemonic;
  std::string CurQualifier;
  unsigned CurJumpType = 0; // 0=jmp, 1=jsr, 2=ret, 3=jsr_coroutine
  MCRegister CurJumpRa = Alpha::R31;
  MCRegister CurJumpRb = Alpha::R26;
  int64_t CurJumpHint = 0;
  MCRegister CurBranchLinkReg = Alpha::R31;
  bool CurLDAImplicitBase = false;
  bool CurIsOverflowOp = false;

  // Active and pending procedure metadata for COFF .pdata / symbol emission.
  ProcInfo CurProc;
  const MCExpr *PendingExceptionHandler = nullptr;
  const MCExpr *PendingHandlerData = nullptr;
  int64_t PendingEFlag = 0;

public:
  AlphaAsmParser(const MCSubtargetInfo &STI, MCAsmParser &Parser,
                 const MCInstrInfo &MII)
      : MCTargetAsmParser(STI, MII) {}

  bool parseRegister(MCRegister &Reg, SMLoc &StartLoc,
                     SMLoc &EndLoc) override {
    return parseReg(Reg, StartLoc, EndLoc, RegKind::Any);
  }

  ParseStatus tryParseRegister(MCRegister &Reg, SMLoc &StartLoc,
                               SMLoc &EndLoc) override {
    return ParseStatus::NoMatch;
  }

  bool ParseDirective(AsmToken DirectiveID) override {
    if (PendingGPDISPSequence)
      PendingGPDISPInterrupted = true;

    StringRef Directive = DirectiveID.getString();
    std::string LowerDir = Directive.lower();

    if (LowerDir == ".gprel32") {
      SMLoc Loc = getParser().getTok().getLoc();
      const MCExpr *Expr;
      if (getParser().parseExpression(Expr)) {
        getParser().eatToEndOfStatement();
        return false;
      }
      Expr = MCSpecifierExpr::create(Expr, Alpha::S_GPREL32, getContext());
      getStreamer().emitValue(Expr, 4, Loc);
      if (parseEndOfStatement())
        getParser().eatToEndOfStatement();
      return false;
    }

    if (LowerDir == ".usepv") {
      if (!getContext().getTargetTriple().isOSBinFormatELF()) {
        Error(DirectiveID.getLoc(), ".usepv requires Alpha ELF");
        getParser().eatToEndOfStatement();
        return false;
      }
      if (getLexer().isNot(AsmToken::Identifier)) {
        Error(getParser().getTok().getLoc(), "expected symbol name");
        getParser().eatToEndOfStatement();
        return false;
      }
      MCSymbol *Symbol =
          getContext().getOrCreateSymbol(getParser().getTok().getString());
      getParser().Lex();
      if (parseComma()) {
        getParser().eatToEndOfStatement();
        return false;
      }
      if (getLexer().isNot(AsmToken::Identifier)) {
        Error(getParser().getTok().getLoc(),
              "expected 'no' or 'std' after .usepv symbol");
        getParser().eatToEndOfStatement();
        return false;
      }
      StringRef Kind = getParser().getTok().getString();
      if (!Kind.equals_insensitive("no") && !Kind.equals_insensitive("std")) {
        Error(getParser().getTok().getLoc(),
              "expected 'no' or 'std' after .usepv symbol");
        getParser().eatToEndOfStatement();
        return false;
      }
      std::string LowerKind = Kind.lower();
      getParser().Lex();
      if (auto *TS = static_cast<AlphaTargetStreamer *>(
              getStreamer().getTargetStreamer()))
        TS->emitDirectiveUsePV(Symbol, LowerKind);
      if (parseEndOfStatement())
        getParser().eatToEndOfStatement();
      return false;
    }

    // Intercept assembler option forms of `.set` (e.g. `.set noreorder`,
    // `.set noat`) while letting symbol assignments (`.set sym, expr`) fall
    // through to the generic parser.
    if (LowerDir == ".set") {
      if (getLexer().is(AsmToken::Identifier) &&
          getLexer().peekTok().isNot(AsmToken::Comma)) {
        std::string Opt = getParser().getTok().getString().lower();
        bool IsAsmOpt =
            StringSwitch<bool>(Opt)
                .Cases({"reorder", "noreorder", "at", "noat"}, true)
                .Cases({"macro", "nomacro", "volatile", "novolatile"}, true)
                .Cases({"move", "nomove", "bopt", "nobopt"}, true)
                .Default(false);
        if (IsAsmOpt) {
          getParser().Lex();
          if (parseEndOfStatement())
            getParser().eatToEndOfStatement();
          return false;
        }
      }
      return true;
    }

    if (LowerDir == ".sdata" &&
        getContext().getTargetTriple().isOSBinFormatCOFF()) {
      MCSection *SData = getContext().getCOFFSection(
          ".sdata", COFF::IMAGE_SCN_CNT_INITIALIZED_DATA |
                        COFF::IMAGE_SCN_MEM_READ | COFF::IMAGE_SCN_MEM_WRITE);
      getStreamer().switchSection(SData);
      if (parseEndOfStatement())
        getParser().eatToEndOfStatement();
      return false;
    }

    if (LowerDir == ".ent")
      return parseDirectiveEnt(DirectiveID.getLoc());
    if (LowerDir == ".aent")
      return parseDirectiveAent(DirectiveID.getLoc());
    if (LowerDir == ".frame")
      return parseDirectiveFrame(DirectiveID.getLoc());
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
      return parseDirectiveEnd(DirectiveID.getLoc());

    if (LowerDir == ".livereg" || LowerDir == ".save_ra") {
      getParser().eatToEndOfStatement();
      return false;
    }

    return true;
  }

  bool parseInstruction(ParseInstructionInfo &Info, StringRef Name,
                        SMLoc NameLoc, OperandVector &Operands) override {
    RelocSpecifier = Alpha::S_None;
    RelocSequence.reset();
    CurrentInstructionLoc = NameLoc;
    CurrentOpcode = 0;
    CurKind = ParsedKind::None;
    CurMnemonic = Name.lower();
    CurQualifier.clear();
    CurJumpType = 0;
    CurJumpRa = Alpha::R31;
    CurJumpRb = Alpha::R26;
    CurJumpHint = 0;
    CurBranchLinkReg = Alpha::R31;
    CurLDAImplicitBase = false;
    CurIsOverflowOp = false;

    Operands.push_back(AlphaOperand::createToken(Name, NameLoc));

    // Parse optional '/'-separated instruction qualifiers (e.g. /su, /svc, /v).
    while (getLexer().is(AsmToken::Slash)) {
      getParser().Lex();
      if (getLexer().isNot(AsmToken::Identifier))
        return Error(getParser().getTok().getLoc(),
                     "expected Alpha instruction qualifier after '/'");
      CurQualifier += getParser().getTok().getString().lower();
      getParser().Lex();
    }

    StringRef Mnemonic = CurMnemonic;

    // Zero-operand architectural instructions.
    if (unsigned ZeroOpc = StringSwitch<unsigned>(Mnemonic)
                               .Case("unop", Alpha::UNOP)
                               .Case("trapb", Alpha::TRAPB)
                               .Case("excb", Alpha::EXCB)
                               .Case("mb", Alpha::MB)
                               .Case("wmb", Alpha::WMB)
                               .Default(0)) {
      if (!CurQualifier.empty())
        return Error(NameLoc, "unexpected qualifier on instruction");
      CurKind = ParsedKind::MCInstStandard;
      CurrentOpcode = ZeroOpc;
      return parseEndOfInstruction();
    }

    // Zero-operand synthetic macros.
    if (Mnemonic == "nop" || Mnemonic == "fnop") {
      if (!CurQualifier.empty())
        return Error(NameLoc, "unexpected qualifier on instruction");
      CurKind = Mnemonic == "nop" ? ParsedKind::MacroNop : ParsedKind::MacroFNop;
      return parseEndOfInstruction();
    }

    // Prefetch / cache-hint Mfc instructions: fetch, fetch_m, ecb, wh64, wh64en.
    if (unsigned PrefOpc = StringSwitch<unsigned>(Mnemonic)
                               .Case("fetch", Alpha::FETCH)
                               .Case("fetch_m", Alpha::FETCH_M)
                               .Case("ecb", Alpha::ECB)
                               .Case("wh64", Alpha::WH64)
                               .Case("wh64en", Alpha::WH64EN)
                               .Default(0)) {
      if (!CurQualifier.empty())
        return Error(NameLoc, "unexpected qualifier on instruction");
      CurKind = ParsedKind::Prefetch;
      CurrentOpcode = PrefOpc;
      return parsePrefetchInstruction(Operands);
    }

    // Read process cycle counter: rpcc $Ra[, ($Rb)].
    if (Mnemonic == "rpcc") {
      if (!CurQualifier.empty())
        return Error(NameLoc, "unexpected qualifier on instruction");
      CurKind = ParsedKind::RPCC;
      CurrentOpcode = Alpha::RPCC;
      return parseRPCCInstruction(Operands);
    }

    // Architecture mask: amask $Rb|lit, $Rc.
    if (Mnemonic == "amask") {
      if (!CurQualifier.empty())
        return Error(NameLoc, "unexpected qualifier on instruction");
      CurKind = ParsedKind::Amask;
      return parseAmaskInstruction(Operands);
    }

    // Architecture implementation version: implver $Rc.
    if (Mnemonic == "implver") {
      if (!CurQualifier.empty())
        return Error(NameLoc, "unexpected qualifier on instruction");
      CurKind = ParsedKind::SingleReg;
      CurrentOpcode = Alpha::IMPLVER;
      return parseSingleRegInstruction(Operands);
    }

    // PALcode call: call_pal <imm | symbolic_name>.
    if (Mnemonic == "call_pal") {
      if (!CurQualifier.empty())
        return Error(NameLoc, "unexpected qualifier on instruction");
      CurKind = ParsedKind::PAL;
      CurrentOpcode = Alpha::CALL_PAL;
      return parsePALInstruction(Operands);
    }

    // Jump / subroutine / return instructions.
    if (Mnemonic == "ret") {
      if (!CurQualifier.empty())
        return Error(NameLoc, "unexpected qualifier on instruction");
      CurKind = ParsedKind::Jump;
      CurJumpType = 2;
      CurrentOpcode = Alpha::RETDAG;
      return parseRetInstruction();
    }
    if (Mnemonic == "jsr") {
      if (!CurQualifier.empty())
        return Error(NameLoc, "unexpected qualifier on instruction");
      CurKind = ParsedKind::Jump;
      CurJumpType = 1;
      CurrentOpcode = Alpha::JSR;
      return parseJSRInstruction();
    }
    if (Mnemonic == "jmp") {
      if (!CurQualifier.empty())
        return Error(NameLoc, "unexpected qualifier on instruction");
      CurKind = ParsedKind::Jump;
      CurJumpType = 0;
      CurrentOpcode = Alpha::JMP;
      return parseJMPInstruction();
    }
    if (Mnemonic == "jsr_coroutine") {
      if (!CurQualifier.empty())
        return Error(NameLoc, "unexpected qualifier on instruction");
      CurKind = ParsedKind::Jump;
      CurJumpType = 3;
      CurrentOpcode = Alpha::JSR_COROUTINE;
      return parseJSRCoroutineInstruction();
    }

    // Unconditional branches: br, bsr.
    if (Mnemonic == "br" || Mnemonic == "bsr") {
      if (!CurQualifier.empty())
        return Error(NameLoc, "unexpected qualifier on instruction");
      CurKind = ParsedKind::BranchUncond;
      CurrentOpcode = Mnemonic == "br" ? Alpha::BR : Alpha::BSR;
      return parseUnconditionalBranchInstruction(Operands);
    }

    // Integer and floating-point conditional branches.
    if (unsigned CondOpc = lookupCondBranchOpcode(Mnemonic)) {
      if (!CurQualifier.empty())
        return Error(NameLoc, "unexpected qualifier on instruction");
      CurKind = ParsedKind::BranchCond;
      CurrentOpcode = CondOpc;
      return parseConditionalBranchInstruction(Operands,
                                               isFPCondBranchOpcode(CondOpc));
    }

    // Synthetic assembler macros.
    if (Mnemonic == "clr") {
      if (!CurQualifier.empty())
        return Error(NameLoc, "unexpected qualifier on instruction");
      CurKind = ParsedKind::MacroClr;
      return parseSingleRegInstruction(Operands);
    }
    if (Mnemonic == "mov") {
      if (!CurQualifier.empty())
        return Error(NameLoc, "unexpected qualifier on instruction");
      CurKind = ParsedKind::MacroMov;
      return parseMovMacro(Operands);
    }
    if (Mnemonic == "fmov" || Mnemonic == "fabs" || Mnemonic == "fneg") {
      if (!CurQualifier.empty())
        return Error(NameLoc, "unexpected qualifier on instruction");
      CurKind = Mnemonic == "fmov"
                    ? ParsedKind::MacroFMov
                    : (Mnemonic == "fabs" ? ParsedKind::MacroFAbs
                                          : ParsedKind::MacroFNeg);
      return parseTwoFPRInstruction(Operands);
    }
    if (Mnemonic == "not" || Mnemonic == "sextl") {
      if (!CurQualifier.empty())
        return Error(NameLoc, "unexpected qualifier on instruction");
      CurKind = Mnemonic == "not" ? ParsedKind::MacroNot : ParsedKind::MacroSextL;
      return parseOneOrTwoGPRInstruction(Operands);
    }
    if (Mnemonic == "negl" || Mnemonic == "negq") {
      if (!CurQualifier.empty())
        return Error(NameLoc, "unexpected qualifier on instruction");
      CurKind = Mnemonic == "negl" ? ParsedKind::MacroNegL : ParsedKind::MacroNegQ;
      return parseNegMacro(Operands);
    }
    if (Mnemonic == "ldil" || Mnemonic == "ldiq") {
      if (!CurQualifier.empty())
        return Error(NameLoc, "unexpected qualifier on instruction");
      CurKind = Mnemonic == "ldil" ? ParsedKind::MacroLdiL : ParsedKind::MacroLdiQ;
      return parseLoadImmMacro(Operands);
    }

    // Unary integer operate instructions (2-operand GPR): sextb, sextw, ct*, MVI.
    if (unsigned UnaryOpc = lookupUnaryOperateOpcode(Mnemonic)) {
      if (!CurQualifier.empty())
        return Error(NameLoc, "unexpected qualifier on instruction");
      CurKind = ParsedKind::UnaryOperate;
      CurrentOpcode = UnaryOpc;
      return parseUnaryOperateInstruction(Operands);
    }

    // Int <-> FP register transfers (FIX extension).
    if (Mnemonic == "itofs" || Mnemonic == "itoft") {
      if (!CurQualifier.empty())
        return Error(NameLoc, "unexpected qualifier on instruction");
      CurKind = ParsedKind::IntToFP;
      CurrentOpcode = Mnemonic == "itofs" ? Alpha::ITOFS : Alpha::ITOFT;
      if (parseRegisterOperand(Operands, RegKind::GPR) || parseComma() ||
          parseRegisterOperand(Operands, RegKind::FPR))
        return true;
      return parseEndOfInstruction();
    }
    if (Mnemonic == "ftois" || Mnemonic == "ftoit") {
      if (!CurQualifier.empty())
        return Error(NameLoc, "unexpected qualifier on instruction");
      CurKind = ParsedKind::FPToInt;
      CurrentOpcode = Mnemonic == "ftois" ? Alpha::FTOIS : Alpha::FTOIT;
      if (parseRegisterOperand(Operands, RegKind::FPR) || parseComma() ||
          parseRegisterOperand(Operands, RegKind::GPR))
        return true;
      return parseEndOfInstruction();
    }

    // FPCR move instructions: mf_fpcr / mt_fpcr.
    if (Mnemonic == "mf_fpcr" || Mnemonic == "mt_fpcr") {
      if (!CurQualifier.empty())
        return Error(NameLoc, "unexpected qualifier on instruction");
      CurKind = ParsedKind::FPCR;
      CurrentOpcode = Mnemonic == "mf_fpcr" ? Alpha::MF_FPCR : Alpha::MT_FPCR;
      return parseFPCRInstruction(Operands);
    }

    // Floating-point conditional moves: fcmoveq..fcmovge.
    if (unsigned FCMovOpc = lookupFPCmovOpcode(Mnemonic)) {
      if (!CurQualifier.empty())
        return Error(NameLoc, "unexpected qualifier on instruction");
      CurKind = ParsedKind::FPCmov;
      CurrentOpcode = FCMovOpc;
      return parseThreeFPRInstruction(Operands);
    }

    // Floating-point 3-operand instructions (IEEE ALU/compare + cpys*).
    if (isFP3OpMnemonic(Mnemonic)) {
      unsigned ResolvedOpc = resolveFP3Op(Mnemonic, CurQualifier);
      if (!ResolvedOpc)
        return Error(NameLoc, "unsupported floating-point qualifier");
      CurKind = ParsedKind::FP3Op;
      CurrentOpcode = ResolvedOpc;
      return parseThreeFPRInstruction(Operands);
    }

    // Floating-point 2-operand instructions (sqrt, cvt*).
    if (isFP2OpMnemonic(Mnemonic)) {
      unsigned ResolvedOpc = resolveFP2Op(Mnemonic, CurQualifier);
      if (!ResolvedOpc)
        return Error(NameLoc, "unsupported floating-point qualifier");
      CurKind = ParsedKind::FP2Op;
      CurrentOpcode = ResolvedOpc;
      return parseTwoFPRInstruction(Operands);
    }

    // Integer 3-operand operate instructions (including /v overflow variants).
    if (lookupOperateOpcode(Mnemonic)) {
      if (!CurQualifier.empty()) {
        if (CurQualifier == "v" && hasIntOverflowVariant(Mnemonic)) {
          CurIsOverflowOp = true;
          CurKind = ParsedKind::Operate;
          return parseOperateInstruction(Operands);
        }
        return Error(NameLoc, "unsupported qualifier on integer operate");
      }
      CurKind = ParsedKind::Operate;
      CurrentOpcode = lookupOperateOpcode(Mnemonic);
      return parseOperateInstruction(Operands);
    }

    // Standard memory instructions (integer, FP, unaligned, LL/SC).
    if (unsigned MemOpc = lookupMemoryOpcode(Mnemonic)) {
      if (!CurQualifier.empty())
        return Error(NameLoc, "unexpected qualifier on instruction");
      CurrentOpcode = MemOpc;
      if (MemOpc == Alpha::STL_C || MemOpc == Alpha::STQ_C)
        CurKind = ParsedKind::StoreCond;
      else
        CurKind = ParsedKind::Memory;
      return parseMemoryInstruction(Operands, isFPMemoryOpcode(MemOpc),
                                    /*AllowImplicitBase=*/MemOpc == Alpha::LDA);
    }

    return Error(NameLoc, "Alpha instruction parsing is not implemented");
  }

  bool matchAndEmitInstruction(SMLoc IDLoc, unsigned &Opcode,
                               OperandVector &Operands, MCStreamer &Out,
                               uint64_t &ErrorInfo,
                               bool MatchingInlineAsm) override {
    switch (CurKind) {
    case ParsedKind::None:
      return Error(IDLoc, "Alpha instruction parsing is not implemented");

    case ParsedKind::Prefetch: {
      MCRegister Rb = static_cast<AlphaOperand &>(*Operands[1]).getReg();
      MCInst Inst;
      Inst.setLoc(IDLoc);
      Inst.setOpcode(CurrentOpcode);
      Inst.addOperand(MCOperand::createReg(Rb));
      Out.emitInstruction(Inst, getSTI());
      return false;
    }

    case ParsedKind::Amask: {
      auto &Src = static_cast<AlphaOperand &>(*Operands[1]);
      MCRegister Dst = static_cast<AlphaOperand &>(*Operands[2]).getReg();
      MCInst Inst;
      Inst.setLoc(IDLoc);
      if (Src.isReg()) {
        Inst.setOpcode(Alpha::AMASK);
        Inst.addOperand(MCOperand::createReg(Dst));
        Inst.addOperand(MCOperand::createReg(Src.getReg()));
      } else {
        Inst.setOpcode(Alpha::AMASKi);
        Inst.addOperand(MCOperand::createReg(Dst));
        Inst.addOperand(MCOperand::createImm(Src.getImm()));
      }
      Out.emitInstruction(Inst, getSTI());
      return false;
    }

    case ParsedKind::FP3Op: {
      MCRegister Fa = static_cast<AlphaOperand &>(*Operands[1]).getReg();
      MCRegister Fb = static_cast<AlphaOperand &>(*Operands[2]).getReg();
      MCRegister Fc = static_cast<AlphaOperand &>(*Operands[3]).getReg();
      MCInst Inst;
      Inst.setLoc(IDLoc);
      Inst.setOpcode(CurrentOpcode);
      Inst.addOperand(MCOperand::createReg(Fc));
      Inst.addOperand(MCOperand::createReg(Fa));
      Inst.addOperand(MCOperand::createReg(Fb));
      Out.emitInstruction(Inst, getSTI());
      return false;
    }

    case ParsedKind::FP2Op: {
      MCRegister Fb = static_cast<AlphaOperand &>(*Operands[1]).getReg();
      MCRegister Fc = static_cast<AlphaOperand &>(*Operands[2]).getReg();
      MCInst Inst;
      Inst.setLoc(IDLoc);
      Inst.setOpcode(CurrentOpcode);
      Inst.addOperand(MCOperand::createReg(Fc));
      Inst.addOperand(MCOperand::createReg(Fb));
      Out.emitInstruction(Inst, getSTI());
      return false;
    }

    case ParsedKind::FPCmov: {
      // FPForm4 encodes FCMOV* as:
      // Op0 = Fc ($RDEST), Op1 = Fc (tied $RFALSE), Op2 = Fb ($RTRUE),
      // Op3 = Fa ($RCOND).
      MCRegister Fa = static_cast<AlphaOperand &>(*Operands[1]).getReg();
      MCRegister Fb = static_cast<AlphaOperand &>(*Operands[2]).getReg();
      MCRegister Fc = static_cast<AlphaOperand &>(*Operands[3]).getReg();
      MCInst Inst;
      Inst.setLoc(IDLoc);
      Inst.setOpcode(CurrentOpcode);
      Inst.addOperand(MCOperand::createReg(Fc));
      Inst.addOperand(MCOperand::createReg(Fc));
      Inst.addOperand(MCOperand::createReg(Fb));
      Inst.addOperand(MCOperand::createReg(Fa));
      Out.emitInstruction(Inst, getSTI());
      return false;
    }

    case ParsedKind::IntToFP:
    case ParsedKind::FPToInt: {
      MCRegister Src = static_cast<AlphaOperand &>(*Operands[1]).getReg();
      MCRegister Dst = static_cast<AlphaOperand &>(*Operands[2]).getReg();
      MCInst Inst;
      Inst.setLoc(IDLoc);
      Inst.setOpcode(CurrentOpcode);
      Inst.addOperand(MCOperand::createReg(Dst));
      Inst.addOperand(MCOperand::createReg(Src));
      Out.emitInstruction(Inst, getSTI());
      return false;
    }

    case ParsedKind::FPCR: {
      MCRegister Fa = static_cast<AlphaOperand &>(*Operands[1]).getReg();
      MCRegister Fb =
          Operands.size() > 2
              ? static_cast<AlphaOperand &>(*Operands[2]).getReg()
              : Fa;
      MCRegister Fc =
          Operands.size() > 3
              ? static_cast<AlphaOperand &>(*Operands[3]).getReg()
              : Fa;
      MCInst Inst;
      Inst.setLoc(IDLoc);
      if (Fa == Fb && Fa == Fc) {
        Inst.setOpcode(CurrentOpcode);
        Inst.addOperand(MCOperand::createReg(Fa));
      } else if (CurrentOpcode == Alpha::MF_FPCR) {
        Inst.setOpcode(Alpha::MF_FPCR3);
        Inst.addOperand(MCOperand::createReg(Fc));
        Inst.addOperand(MCOperand::createReg(Fa));
        Inst.addOperand(MCOperand::createReg(Fb));
      } else {
        Inst.setOpcode(Alpha::MT_FPCR3);
        Inst.addOperand(MCOperand::createReg(Fa));
        Inst.addOperand(MCOperand::createReg(Fb));
        Inst.addOperand(MCOperand::createReg(Fc));
      }
      Out.emitInstruction(Inst, getSTI());
      return false;
    }

    case ParsedKind::RPCC: {
      MCRegister Ra = static_cast<AlphaOperand &>(*Operands[1]).getReg();
      MCInst Inst;
      Inst.setLoc(IDLoc);
      if (Operands.size() == 2 ||
          static_cast<AlphaOperand &>(*Operands[2]).getReg() == Alpha::R31) {
        Inst.setOpcode(Alpha::RPCC);
        Inst.addOperand(MCOperand::createReg(Ra));
      } else {
        MCRegister Rb = static_cast<AlphaOperand &>(*Operands[2]).getReg();
        Inst.setOpcode(Alpha::RPCC_R);
        Inst.addOperand(MCOperand::createReg(Ra));
        Inst.addOperand(MCOperand::createReg(Rb));
      }
      Out.emitInstruction(Inst, getSTI());
      return false;
    }

    case ParsedKind::SingleReg: {
      MCRegister Reg = static_cast<AlphaOperand &>(*Operands[1]).getReg();
      MCInst Inst;
      Inst.setLoc(IDLoc);
      Inst.setOpcode(CurrentOpcode);
      Inst.addOperand(MCOperand::createReg(Reg));
      Out.emitInstruction(Inst, getSTI());
      return false;
    }

    case ParsedKind::Jump: {
      MCInst Inst;
      Inst.setLoc(IDLoc);
      if (CurJumpType == 3) {
        Inst.setOpcode(Alpha::JSR_COROUTINE);
        Inst.addOperand(MCOperand::createReg(CurJumpRa));
        Inst.addOperand(MCOperand::createReg(CurJumpRb));
        Inst.addOperand(MCOperand::createImm(CurJumpHint));
      } else if (CurJumpType == 2 && CurJumpRa == Alpha::R31 &&
                 CurJumpRb == Alpha::R26 && CurJumpHint == 1) {
        Inst.setOpcode(Alpha::RETDAG);
      } else if (CurJumpType == 1 && CurJumpRb == Alpha::R27 &&
                 CurJumpHint == 0 &&
                 (CurJumpRa == Alpha::R26 || CurJumpRa == Alpha::R23)) {
        Inst.setOpcode(CurJumpRa == Alpha::R26 ? Alpha::JSR : Alpha::JSRs);
      } else if (CurJumpType == 0 && CurJumpRa == Alpha::R31 &&
                 CurJumpHint == 0) {
        Inst.setOpcode(Alpha::JMP);
        Inst.addOperand(MCOperand::createReg(CurJumpRb));
      } else {
        if (!isInt<14>(CurJumpHint))
          return Error(IDLoc, "Alpha jump hint displacement out of range");
        unsigned GenOpc = CurJumpType == 0
                              ? Alpha::JMP_R
                              : (CurJumpType == 1 ? Alpha::JSR_R : Alpha::RET_R);
        Inst.setOpcode(GenOpc);
        Inst.addOperand(MCOperand::createReg(CurJumpRa));
        Inst.addOperand(MCOperand::createReg(CurJumpRb));
        Inst.addOperand(MCOperand::createImm(CurJumpHint));
      }
      appendTrailingSpecifier(Inst);
      Out.emitInstruction(Inst, getSTI());
      return false;
    }

    case ParsedKind::BranchUncond: {
      MCRegister Expected =
          CurrentOpcode == Alpha::BR ? Alpha::R31 : Alpha::R26;
      if (CurBranchLinkReg != Expected) {
        MCInst Inst;
        Inst.setLoc(IDLoc);
        Inst.setOpcode(CurrentOpcode == Alpha::BR ? Alpha::BR_R : Alpha::BSR_R);
        Inst.addOperand(MCOperand::createReg(CurBranchLinkReg));
        auto &TargetOp = static_cast<AlphaOperand &>(*Operands[1]);
        if (RelocSpecifier != Alpha::S_None &&
            (TargetOp.isImm() || TargetOp.isExpr())) {
          const MCExpr *SubExpr =
              TargetOp.isExpr()
                  ? TargetOp.getExpr()
                  : MCConstantExpr::create(TargetOp.getImm(), getContext());
          Inst.addOperand(MCOperand::createExpr(
              MCSpecifierExpr::create(SubExpr, RelocSpecifier, getContext())));
        } else if (TargetOp.isImm()) {
          Inst.addOperand(MCOperand::createImm(TargetOp.getImm()));
        } else if (TargetOp.isExpr()) {
          Inst.addOperand(MCOperand::createExpr(TargetOp.getExpr()));
        }
        Out.emitInstruction(Inst, getSTI());
        return false;
      }
      return emitStandardMCInst(IDLoc, CurrentOpcode, Operands, Out);
    }

    // Synthetic macros.
    case ParsedKind::MacroNop:
      emitBISReg(Out, IDLoc, Alpha::R31, Alpha::R31, Alpha::R31);
      return false;

    case ParsedKind::MacroFNop: {
      MCInst Inst;
      Inst.setLoc(IDLoc);
      Inst.setOpcode(Alpha::CPYST);
      Inst.addOperand(MCOperand::createReg(Alpha::F31));
      Inst.addOperand(MCOperand::createReg(Alpha::F31));
      Inst.addOperand(MCOperand::createReg(Alpha::F31));
      Out.emitInstruction(Inst, getSTI());
      return false;
    }

    case ParsedKind::MacroClr: {
      MCRegister Dst = static_cast<AlphaOperand &>(*Operands[1]).getReg();
      emitBISReg(Out, IDLoc, Dst, Alpha::R31, Alpha::R31);
      return false;
    }

    case ParsedKind::MacroMov: {
      auto &Src = static_cast<AlphaOperand &>(*Operands[1]);
      MCRegister Dst = static_cast<AlphaOperand &>(*Operands[2]).getReg();
      if (Src.isReg()) {
        emitBISReg(Out, IDLoc, Dst, Alpha::R31, Src.getReg());
        return false;
      }
      int64_t Imm = Src.getImm();
      if (Imm >= 0 && Imm <= 255) {
        MCInst Inst;
        Inst.setLoc(IDLoc);
        Inst.setOpcode(Alpha::BISi);
        Inst.addOperand(MCOperand::createReg(Dst));
        Inst.addOperand(MCOperand::createReg(Alpha::R31));
        Inst.addOperand(MCOperand::createImm(Imm));
        Out.emitInstruction(Inst, getSTI());
        return false;
      }
      emitLoadImm64(Out, IDLoc, Dst, Imm);
      return false;
    }

    case ParsedKind::MacroFMov: {
      MCRegister Src = static_cast<AlphaOperand &>(*Operands[1]).getReg();
      MCRegister Dst = static_cast<AlphaOperand &>(*Operands[2]).getReg();
      MCInst Inst;
      Inst.setLoc(IDLoc);
      Inst.setOpcode(Alpha::CPYST);
      Inst.addOperand(MCOperand::createReg(Dst));
      Inst.addOperand(MCOperand::createReg(Src));
      Inst.addOperand(MCOperand::createReg(Src));
      Out.emitInstruction(Inst, getSTI());
      return false;
    }

    case ParsedKind::MacroFAbs: {
      MCRegister Src = static_cast<AlphaOperand &>(*Operands[1]).getReg();
      MCRegister Dst = static_cast<AlphaOperand &>(*Operands[2]).getReg();
      MCInst Inst;
      Inst.setLoc(IDLoc);
      Inst.setOpcode(Alpha::CPYST);
      Inst.addOperand(MCOperand::createReg(Dst));
      Inst.addOperand(MCOperand::createReg(Alpha::F31));
      Inst.addOperand(MCOperand::createReg(Src));
      Out.emitInstruction(Inst, getSTI());
      return false;
    }

    case ParsedKind::MacroFNeg: {
      MCRegister Src = static_cast<AlphaOperand &>(*Operands[1]).getReg();
      MCRegister Dst = static_cast<AlphaOperand &>(*Operands[2]).getReg();
      MCInst Inst;
      Inst.setLoc(IDLoc);
      Inst.setOpcode(Alpha::CPYSNT);
      Inst.addOperand(MCOperand::createReg(Dst));
      Inst.addOperand(MCOperand::createReg(Src));
      Inst.addOperand(MCOperand::createReg(Src));
      Out.emitInstruction(Inst, getSTI());
      return false;
    }

    case ParsedKind::MacroNot: {
      MCRegister Src = static_cast<AlphaOperand &>(*Operands[1]).getReg();
      MCRegister Dst = static_cast<AlphaOperand &>(*Operands[2]).getReg();
      MCInst Inst;
      Inst.setLoc(IDLoc);
      Inst.setOpcode(Alpha::ORNOTr);
      Inst.addOperand(MCOperand::createReg(Dst));
      Inst.addOperand(MCOperand::createReg(Alpha::R31));
      Inst.addOperand(MCOperand::createReg(Src));
      Out.emitInstruction(Inst, getSTI());
      return false;
    }

    case ParsedKind::MacroSextL: {
      MCRegister Src = static_cast<AlphaOperand &>(*Operands[1]).getReg();
      MCRegister Dst = static_cast<AlphaOperand &>(*Operands[2]).getReg();
      MCInst Inst;
      Inst.setLoc(IDLoc);
      Inst.setOpcode(Alpha::ADDLr);
      Inst.addOperand(MCOperand::createReg(Dst));
      Inst.addOperand(MCOperand::createReg(Src));
      Inst.addOperand(MCOperand::createReg(Alpha::R31));
      Out.emitInstruction(Inst, getSTI());
      return false;
    }

    case ParsedKind::MacroNegL:
    case ParsedKind::MacroNegQ: {
      bool IsL = CurKind == ParsedKind::MacroNegL;
      auto &Src = static_cast<AlphaOperand &>(*Operands[1]);
      MCRegister Dst = static_cast<AlphaOperand &>(*Operands[2]).getReg();
      MCInst Inst;
      Inst.setLoc(IDLoc);
      if (Src.isReg()) {
        Inst.setOpcode(IsL ? Alpha::SUBLr : Alpha::SUBQr);
        Inst.addOperand(MCOperand::createReg(Dst));
        Inst.addOperand(MCOperand::createReg(Alpha::R31));
        Inst.addOperand(MCOperand::createReg(Src.getReg()));
      } else {
        Inst.setOpcode(IsL ? Alpha::SUBLi : Alpha::SUBQi);
        Inst.addOperand(MCOperand::createReg(Dst));
        Inst.addOperand(MCOperand::createReg(Alpha::R31));
        Inst.addOperand(MCOperand::createImm(Src.getImm()));
      }
      Out.emitInstruction(Inst, getSTI());
      return false;
    }

    case ParsedKind::MacroLdiL: {
      MCRegister Dst = static_cast<AlphaOperand &>(*Operands[1]).getReg();
      int64_t Imm = static_cast<AlphaOperand &>(*Operands[2]).getImm();
      emitLoadImm32(Out, IDLoc, Dst, static_cast<int32_t>(Imm));
      return false;
    }

    case ParsedKind::MacroLdiQ: {
      MCRegister Dst = static_cast<AlphaOperand &>(*Operands[1]).getReg();
      int64_t Imm = static_cast<AlphaOperand &>(*Operands[2]).getImm();
      emitLoadImm64(Out, IDLoc, Dst, Imm);
      return false;
    }

    case ParsedKind::Memory: {
      // ASAXP shorthand `lda $Ra, large_imm` without explicit base register.
      if (CurrentOpcode == Alpha::LDA && CurLDAImplicitBase &&
          RelocSpecifier == Alpha::S_None &&
          static_cast<AlphaOperand &>(*Operands[2]).isImm()) {
        int64_t Imm = static_cast<AlphaOperand &>(*Operands[2]).getImm();
        if (!isInt<16>(Imm)) {
          MCRegister Dst = static_cast<AlphaOperand &>(*Operands[1]).getReg();
          emitLoadImm64(Out, IDLoc, Dst, Imm);
          return false;
        }
      }
      unsigned InstOpcode = CurrentOpcode;
      if (CurMnemonic == "ldah" &&
          static_cast<AlphaOperand &>(*Operands[2]).isExpr())
        InstOpcode = Alpha::LDAHr;
      return emitStandardMCInst(IDLoc, InstOpcode, Operands, Out);
    }

    case ParsedKind::Operate: {
      auto &Src2 = static_cast<AlphaOperand &>(*Operands[2]);
      unsigned InstOpcode =
          CurIsOverflowOp
              ? selectIntOverflowOpcode(CurMnemonic, Src2.isReg())
              : selectOperateOpcode(CurMnemonic, Src2.isReg());
      return emitStandardMCInst(IDLoc, InstOpcode, Operands, Out);
    }

    case ParsedKind::MCInstStandard:
    case ParsedKind::UnaryOperate:
    case ParsedKind::StoreCond:
    case ParsedKind::BranchCond:
    case ParsedKind::PAL:
      return emitStandardMCInst(IDLoc, CurrentOpcode, Operands, Out);
    }

    return Error(IDLoc, "Alpha instruction parsing is not implemented");
  }

  void convertToMapAndConstraints(unsigned Kind,
                                  const OperandVector &Operands) override {}

  void onEndOfFile() override {
    if (PendingGPDISPSequence)
      Error(PendingGPDISPLoc, "unpaired explicit !gpdisp sequence");
  }

private:
  enum class RegKind { Any, GPR, FPR };

  bool isAlpha32() {
    return getSTI().hasFeature(Alpha::FeatureTASO) ||
           getContext().getAsmInfo().getCodePointerSize() == 4;
  }

  //===--------------------------------------------------------------------===//
  // Procedure & Unwind Directive Handlers (.ent, .frame, .prologue, .end...)
  //===--------------------------------------------------------------------===//

  void markFunctionSymbol(MCSymbol *Sym) {
    if (getContext().getTargetTriple().isOSBinFormatCOFF()) {
      getStreamer().beginCOFFSymbolDef(Sym);
      getStreamer().emitCOFFSymbolType(COFF::IMAGE_SYM_DTYPE_FUNCTION
                                       << COFF::SCT_COMPLEX_TYPE_SHIFT);
      getStreamer().endCOFFSymbolDef();
    } else if (getContext().getTargetTriple().isOSBinFormatELF()) {
      getStreamer().emitSymbolAttribute(Sym, MCSA_ELF_TypeFunction);
    }
  }

  bool parseDirectiveEnt(SMLoc Loc) {
    StringRef Name;
    if (getParser().parseIdentifier(Name)) {
      Error(getParser().getTok().getLoc(), "expected procedure name in .ent");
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
    if (parseEndOfStatement())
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

  bool parseDirectiveAent(SMLoc Loc) {
    StringRef Name;
    if (getParser().parseIdentifier(Name)) {
      Error(getParser().getTok().getLoc(), "expected symbol name in .aent");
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
    if (parseEndOfStatement())
      getParser().eatToEndOfStatement();

    MCSymbol *AltSym = getContext().getOrCreateSymbol(Name);
    markFunctionSymbol(AltSym);
    return false;
  }

  bool parseDirectiveFrame(SMLoc Loc) {
    MCRegister FrameReg, RetReg;
    SMLoc StartLoc, EndLoc;
    int64_t FrameSize = 0;
    int64_t LocalOffset = 0;

    if (parseReg(FrameReg, StartLoc, EndLoc, RegKind::GPR) || parseComma() ||
        getParser().parseAbsoluteExpression(FrameSize) || parseComma() ||
        parseReg(RetReg, StartLoc, EndLoc, RegKind::GPR)) {
      getParser().eatToEndOfStatement();
      return false;
    }
    if (parseOptionalToken(AsmToken::Comma)) {
      if (getParser().parseAbsoluteExpression(LocalOffset)) {
        getParser().eatToEndOfStatement();
        return false;
      }
    }
    if (parseEndOfStatement())
      getParser().eatToEndOfStatement();

    if (CurProc.Active) {
      CurProc.FrameReg = FrameReg;
      CurProc.FrameSize = FrameSize;
      CurProc.ReturnReg = RetReg;
      CurProc.LocalOffset = LocalOffset;
    }
    return false;
  }

  bool parseDirectiveMask(bool IsFP) {
    int64_t Mask = 0, Offset = 0;
    if (getParser().parseAbsoluteExpression(Mask) || parseComma() ||
        getParser().parseAbsoluteExpression(Offset)) {
      getParser().eatToEndOfStatement();
      return false;
    }
    if (parseEndOfStatement())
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

  bool parseDirectivePrologue() {
    int64_t Flag = 1;
    if (getLexer().isNot(AsmToken::EndOfStatement)) {
      if (getParser().parseAbsoluteExpression(Flag)) {
        getParser().eatToEndOfStatement();
        return false;
      }
    }
    if (parseEndOfStatement())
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

  bool parseDirectiveEdata() {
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
        if (parseEndOfStatement())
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
      if (parseEndOfStatement())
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

  bool parseDirectiveEflag() {
    int64_t Flags = 0;
    if (getParser().parseAbsoluteExpression(Flags)) {
      getParser().eatToEndOfStatement();
      return false;
    }
    if (parseEndOfStatement())
      getParser().eatToEndOfStatement();

    if (CurProc.Active)
      CurProc.EFlag = Flags;
    else
      PendingEFlag = Flags;
    return false;
  }

  bool parseDirectiveEnd(SMLoc Loc) {
    if (getLexer().isNot(AsmToken::EndOfStatement)) {
      StringRef Name;
      if (getParser().parseIdentifier(Name)) {
        getParser().eatToEndOfStatement();
        return false;
      }
    }
    if (parseEndOfStatement())
      getParser().eatToEndOfStatement();

    if (!CurProc.Active)
      return false;

    if (getContext().getTargetTriple().isOSBinFormatCOFF()) {
      MCSymbol *EndSym = getContext().createTempSymbol(
          Twine(CurProc.FuncSym->getName()) + "$end");
      getStreamer().emitLabel(EndSym);

      MCSymbol *BeginSym = CurProc.FuncSym->isDefined()
                               ? CurProc.FuncSym
                               : CurProc.BeginFallbackSym;
      if (BeginSym) {
        if (auto *TS = static_cast<AlphaTargetStreamer *>(
                getStreamer().getTargetStreamer())) {
          TS->emitCOFFRuntimeFunction(BeginSym, EndSym,
                                      CurProc.ExceptionHandler,
                                      CurProc.HandlerData,
                                      CurProc.PrologEndSym, isAlpha32());
        }
      }
    } else if (getContext().getTargetTriple().isOSBinFormatELF()) {
      if (CurProc.FuncSym && CurProc.FuncSym->isDefined()) {
        MCSymbol *EndSym = getContext().createTempSymbol(
            Twine(CurProc.FuncSym->getName()) + "$end");
        getStreamer().emitLabel(EndSym);
        const MCExpr *SizeExpr = MCBinaryExpr::createSub(
            MCSymbolRefExpr::create(EndSym, getContext()),
            MCSymbolRefExpr::create(CurProc.FuncSym, getContext()),
            getContext());
        getStreamer().emitELFSize(CurProc.FuncSym, SizeExpr);
      }
    }

    CurProc = ProcInfo{};
    return false;
  }

  //===--------------------------------------------------------------------===//
  // Opcode Lookup Tables (100% MCInst-backed)
  //===--------------------------------------------------------------------===//

  static unsigned lookupUnaryOperateOpcode(StringRef Name) {
    return StringSwitch<unsigned>(Name)
        .Case("sextb", Alpha::SEXTB)
        .Case("sextw", Alpha::SEXTW)
        .Case("ctpop", Alpha::CTPOP)
        .Case("ctlz", Alpha::CTLZ)
        .Case("cttz", Alpha::CTTZ)
        .Case("unpkbw", Alpha::UNPKBW)
        .Case("unpkbl", Alpha::UNPKBL)
        .Case("pkwb", Alpha::PKWB)
        .Case("pklb", Alpha::PKLB)
        .Default(0);
  }

  static unsigned lookupOperateOpcode(StringRef Name) {
    return StringSwitch<unsigned>(Name)
        .Case("addl", Alpha::ADDLr)
        .Case("addq", Alpha::ADDQr)
        .Case("subl", Alpha::SUBLr)
        .Case("subq", Alpha::SUBQr)
        .Case("s4addl", Alpha::S4ADDLr)
        .Case("s4addq", Alpha::S4ADDQr)
        .Case("s8addl", Alpha::S8ADDLr)
        .Case("s8addq", Alpha::S8ADDQr)
        .Case("s4subl", Alpha::S4SUBLr)
        .Case("s4subq", Alpha::S4SUBQr)
        .Case("s8subl", Alpha::S8SUBLr)
        .Case("s8subq", Alpha::S8SUBQr)
        .Case("mull", Alpha::MULLr)
        .Case("mulq", Alpha::MULQr)
        .Case("umulh", Alpha::UMULHr)
        .Case("and", Alpha::ANDr)
        .Cases({"bic", "andnot"}, Alpha::BICr)
        .Cases({"bis", "or"}, Alpha::BISr)
        .Case("ornot", Alpha::ORNOTr)
        .Case("xor", Alpha::XORr)
        .Cases({"eqv", "xornot"}, Alpha::EQVr)
        .Case("sll", Alpha::SLr)
        .Case("sra", Alpha::SRAr)
        .Case("srl", Alpha::SRLr)
        .Case("zap", Alpha::ZAPr)
        .Case("zapnot", Alpha::ZAPNOTr)
        .Case("cmpbge", Alpha::CMPBGE)
        .Case("cmpeq", Alpha::CMPEQ)
        .Case("cmple", Alpha::CMPLE)
        .Case("cmplt", Alpha::CMPLT)
        .Case("cmpule", Alpha::CMPULE)
        .Case("cmpult", Alpha::CMPULT)
        .Case("cmoveq", Alpha::CMOVEQr)
        .Case("cmovne", Alpha::CMOVNEr)
        .Case("cmovlt", Alpha::CMOVLTr)
        .Case("cmovle", Alpha::CMOVLEr)
        .Case("cmovgt", Alpha::CMOVGTr)
        .Case("cmovge", Alpha::CMOVGEr)
        .Case("cmovlbc", Alpha::CMOVLBCr)
        .Case("cmovlbs", Alpha::CMOVLBSr)
        .Case("extbl", Alpha::EXTBL)
        .Case("extwl", Alpha::EXTWL)
        .Case("extll", Alpha::EXTLL)
        .Case("extql", Alpha::EXTQL)
        .Case("extwh", Alpha::EXTWH)
        .Case("extlh", Alpha::EXTLH)
        .Case("extqh", Alpha::EXTQH)
        .Case("insbl", Alpha::INSBL)
        .Case("inswl", Alpha::INSWL)
        .Case("insll", Alpha::INSLL)
        .Case("insql", Alpha::INSQL)
        .Case("inswh", Alpha::INSWH)
        .Case("inslh", Alpha::INSLH)
        .Case("insqh", Alpha::INSQH)
        .Case("mskbl", Alpha::MSKBL)
        .Case("mskwl", Alpha::MSKWL)
        .Case("mskll", Alpha::MSKLL)
        .Case("mskql", Alpha::MSKQL)
        .Case("mskwh", Alpha::MSKWH)
        .Case("msklh", Alpha::MSKLH)
        .Case("mskqh", Alpha::MSKQH)
        .Case("perr", Alpha::PERR)
        .Case("minsb8", Alpha::MINSB8)
        .Case("minsw4", Alpha::MINSW4)
        .Case("minub8", Alpha::MINUB8)
        .Case("minuw4", Alpha::MINUW4)
        .Case("maxub8", Alpha::MAXUB8)
        .Case("maxuw4", Alpha::MAXUW4)
        .Case("maxsb8", Alpha::MAXSB8)
        .Case("maxsw4", Alpha::MAXSW4)
        .Default(0);
  }

  static bool hasIntOverflowVariant(StringRef Name) {
    return Name == "addl" || Name == "addq" || Name == "subl" ||
           Name == "subq" || Name == "mull" || Name == "mulq";
  }

  static unsigned selectIntOverflowOpcode(StringRef Name, bool IsReg) {
    if (Name == "addl") return IsReg ? Alpha::ADDLVr : Alpha::ADDLVi;
    if (Name == "addq") return IsReg ? Alpha::ADDQVr : Alpha::ADDQVi;
    if (Name == "subl") return IsReg ? Alpha::SUBLVr : Alpha::SUBLVi;
    if (Name == "subq") return IsReg ? Alpha::SUBQVr : Alpha::SUBQVi;
    if (Name == "mull") return IsReg ? Alpha::MULLVr : Alpha::MULLVi;
    if (Name == "mulq") return IsReg ? Alpha::MULQVr : Alpha::MULQVi;
    return 0;
  }

  static unsigned selectOperateOpcode(StringRef Name, bool IsReg) {
    if (Name == "addl")    return IsReg ? Alpha::ADDLr : Alpha::ADDLi;
    if (Name == "addq")    return IsReg ? Alpha::ADDQr : Alpha::ADDQi;
    if (Name == "subl")    return IsReg ? Alpha::SUBLr : Alpha::SUBLi;
    if (Name == "subq")    return IsReg ? Alpha::SUBQr : Alpha::SUBQi;
    if (Name == "s4addl")  return IsReg ? Alpha::S4ADDLr : Alpha::S4ADDLi;
    if (Name == "s4addq")  return IsReg ? Alpha::S4ADDQr : Alpha::S4ADDQi;
    if (Name == "s8addl")  return IsReg ? Alpha::S8ADDLr : Alpha::S8ADDLi;
    if (Name == "s8addq")  return IsReg ? Alpha::S8ADDQr : Alpha::S8ADDQi;
    if (Name == "s4subl")  return IsReg ? Alpha::S4SUBLr : Alpha::S4SUBLi;
    if (Name == "s4subq")  return IsReg ? Alpha::S4SUBQr : Alpha::S4SUBQi;
    if (Name == "s8subl")  return IsReg ? Alpha::S8SUBLr : Alpha::S8SUBLi;
    if (Name == "s8subq")  return IsReg ? Alpha::S8SUBQr : Alpha::S8SUBQi;
    if (Name == "mull")    return IsReg ? Alpha::MULLr : Alpha::MULLi;
    if (Name == "mulq")    return IsReg ? Alpha::MULQr : Alpha::MULQi;
    if (Name == "umulh")   return IsReg ? Alpha::UMULHr : Alpha::UMULHi;
    if (Name == "and")     return IsReg ? Alpha::ANDr : Alpha::ANDi;
    if (Name == "bic" || Name == "andnot")
      return IsReg ? Alpha::BICr : Alpha::BICi;
    if (Name == "bis" || Name == "or")
      return IsReg ? Alpha::BISr : Alpha::BISi;
    if (Name == "ornot")   return IsReg ? Alpha::ORNOTr : Alpha::ORNOTi;
    if (Name == "xor")     return IsReg ? Alpha::XORr : Alpha::XORi;
    if (Name == "eqv" || Name == "xornot")
      return IsReg ? Alpha::EQVr : Alpha::EQVi;
    if (Name == "sll")     return IsReg ? Alpha::SLr : Alpha::SLi;
    if (Name == "sra")     return IsReg ? Alpha::SRAr : Alpha::SRAi;
    if (Name == "srl")     return IsReg ? Alpha::SRLr : Alpha::SRLi;
    if (Name == "zap")     return IsReg ? Alpha::ZAPr : Alpha::ZAPi;
    if (Name == "zapnot")  return IsReg ? Alpha::ZAPNOTr : Alpha::ZAPNOTi;
    if (Name == "cmpbge")  return IsReg ? Alpha::CMPBGE : Alpha::CMPBGEi;
    if (Name == "cmpeq")   return IsReg ? Alpha::CMPEQ : Alpha::CMPEQi;
    if (Name == "cmple")   return IsReg ? Alpha::CMPLE : Alpha::CMPLEi;
    if (Name == "cmplt")   return IsReg ? Alpha::CMPLT : Alpha::CMPLTi;
    if (Name == "cmpule")  return IsReg ? Alpha::CMPULE : Alpha::CMPULEi;
    if (Name == "cmpult")  return IsReg ? Alpha::CMPULT : Alpha::CMPULTi;
    if (Name == "cmoveq")  return IsReg ? Alpha::CMOVEQr : Alpha::CMOVEQi;
    if (Name == "cmovne")  return IsReg ? Alpha::CMOVNEr : Alpha::CMOVNEi;
    if (Name == "cmovlt")  return IsReg ? Alpha::CMOVLTr : Alpha::CMOVLTi;
    if (Name == "cmovle")  return IsReg ? Alpha::CMOVLEr : Alpha::CMOVLEi;
    if (Name == "cmovgt")  return IsReg ? Alpha::CMOVGTr : Alpha::CMOVGTi;
    if (Name == "cmovge")  return IsReg ? Alpha::CMOVGEr : Alpha::CMOVGEi;
    if (Name == "cmovlbc") return IsReg ? Alpha::CMOVLBCr : Alpha::CMOVLBCi;
    if (Name == "cmovlbs") return IsReg ? Alpha::CMOVLBSr : Alpha::CMOVLBSi;
    if (Name == "extbl")   return IsReg ? Alpha::EXTBL : Alpha::EXTBLi;
    if (Name == "extwl")   return IsReg ? Alpha::EXTWL : Alpha::EXTWLi;
    if (Name == "extll")   return IsReg ? Alpha::EXTLL : Alpha::EXTLLi;
    if (Name == "extql")   return IsReg ? Alpha::EXTQL : Alpha::EXTQLi;
    if (Name == "extwh")   return IsReg ? Alpha::EXTWH : Alpha::EXTWHi;
    if (Name == "extlh")   return IsReg ? Alpha::EXTLH : Alpha::EXTLHi;
    if (Name == "extqh")   return IsReg ? Alpha::EXTQH : Alpha::EXTQHi;
    if (Name == "insbl")   return IsReg ? Alpha::INSBL : Alpha::INSBLi;
    if (Name == "inswl")   return IsReg ? Alpha::INSWL : Alpha::INSWLi;
    if (Name == "insll")   return IsReg ? Alpha::INSLL : Alpha::INSLLi;
    if (Name == "insql")   return IsReg ? Alpha::INSQL : Alpha::INSQLi;
    if (Name == "inswh")   return IsReg ? Alpha::INSWH : Alpha::INSWHi;
    if (Name == "inslh")   return IsReg ? Alpha::INSLH : Alpha::INSLHi;
    if (Name == "insqh")   return IsReg ? Alpha::INSQH : Alpha::INSQHi;
    if (Name == "mskbl")   return IsReg ? Alpha::MSKBL : Alpha::MSKBLi;
    if (Name == "mskwl")   return IsReg ? Alpha::MSKWL : Alpha::MSKWLi;
    if (Name == "mskll")   return IsReg ? Alpha::MSKLL : Alpha::MSKLLi;
    if (Name == "mskql")   return IsReg ? Alpha::MSKQL : Alpha::MSKQLi;
    if (Name == "mskwh")   return IsReg ? Alpha::MSKWH : Alpha::MSKWHi;
    if (Name == "msklh")   return IsReg ? Alpha::MSKLH : Alpha::MSKLHi;
    if (Name == "mskqh")   return IsReg ? Alpha::MSKQH : Alpha::MSKQHi;
    if (Name == "perr")    return IsReg ? Alpha::PERR : 0;
    if (Name == "minsb8")  return IsReg ? Alpha::MINSB8 : Alpha::MINSB8i;
    if (Name == "minsw4")  return IsReg ? Alpha::MINSW4 : Alpha::MINSW4i;
    if (Name == "minub8")  return IsReg ? Alpha::MINUB8 : Alpha::MINUB8i;
    if (Name == "minuw4")  return IsReg ? Alpha::MINUW4 : Alpha::MINUW4i;
    if (Name == "maxub8")  return IsReg ? Alpha::MAXUB8 : Alpha::MAXUB8i;
    if (Name == "maxuw4")  return IsReg ? Alpha::MAXUW4 : Alpha::MAXUW4i;
    if (Name == "maxsb8")  return IsReg ? Alpha::MAXSB8 : Alpha::MAXSB8i;
    if (Name == "maxsw4")  return IsReg ? Alpha::MAXSW4 : Alpha::MAXSW4i;
    return 0;
  }

  static bool isIntCmovOpcode(unsigned Opc) {
    switch (Opc) {
    case Alpha::CMOVEQr:  case Alpha::CMOVEQi:
    case Alpha::CMOVNEr:  case Alpha::CMOVNEi:
    case Alpha::CMOVLTr:  case Alpha::CMOVLTi:
    case Alpha::CMOVLEr:  case Alpha::CMOVLEi:
    case Alpha::CMOVGTr:  case Alpha::CMOVGTi:
    case Alpha::CMOVGEr:  case Alpha::CMOVGEi:
    case Alpha::CMOVLBCr: case Alpha::CMOVLBCi:
    case Alpha::CMOVLBSr: case Alpha::CMOVLBSi:
      return true;
    default:
      return false;
    }
  }

  static unsigned lookupMemoryOpcode(StringRef Name) {
    return StringSwitch<unsigned>(Name)
        .Case("lda", Alpha::LDA)
        .Case("ldah", Alpha::LDAH)
        .Case("ldbu", Alpha::LDBU)
        .Case("ldwu", Alpha::LDWU)
        .Case("ldl", Alpha::LDL)
        .Case("ldl_l", Alpha::LDL_L)
        .Case("ldq", Alpha::LDQ)
        .Case("ldq_l", Alpha::LDQ_L)
        .Case("ldq_u", Alpha::LDQ_U)
        .Case("lds", Alpha::LDS)
        .Case("ldt", Alpha::LDT)
        .Case("stb", Alpha::STB)
        .Case("stw", Alpha::STW)
        .Case("stl", Alpha::STL)
        .Case("stl_c", Alpha::STL_C)
        .Case("stq", Alpha::STQ)
        .Case("stq_c", Alpha::STQ_C)
        .Case("stq_u", Alpha::STQ_U)
        .Case("sts", Alpha::STS)
        .Case("stt", Alpha::STT)
        .Default(0);
  }

  static bool isFPMemoryOpcode(unsigned Opcode) {
    return Opcode == Alpha::LDS || Opcode == Alpha::LDT ||
           Opcode == Alpha::STS || Opcode == Alpha::STT;
  }

  static unsigned lookupCondBranchOpcode(StringRef Name) {
    return StringSwitch<unsigned>(Name)
        .Case("beq", Alpha::BEQ)
        .Case("bne", Alpha::BNE)
        .Case("bge", Alpha::BGE)
        .Case("bgt", Alpha::BGT)
        .Case("ble", Alpha::BLE)
        .Case("blt", Alpha::BLT)
        .Case("blbc", Alpha::BLBC)
        .Case("blbs", Alpha::BLBS)
        .Case("fbeq", Alpha::FBEQ)
        .Case("fbne", Alpha::FBNE)
        .Case("fbge", Alpha::FBGE)
        .Case("fbgt", Alpha::FBGT)
        .Case("fble", Alpha::FBLE)
        .Case("fblt", Alpha::FBLT)
        .Default(0);
  }

  static bool isFPCondBranchOpcode(unsigned Opcode) {
    switch (Opcode) {
    case Alpha::FBEQ:
    case Alpha::FBNE:
    case Alpha::FBGE:
    case Alpha::FBGT:
    case Alpha::FBLE:
    case Alpha::FBLT:
      return true;
    default:
      return false;
    }
  }

  static unsigned lookupFPCmovOpcode(StringRef Name) {
    return StringSwitch<unsigned>(Name)
        .Case("fcmoveq", Alpha::FCMOVEQT)
        .Case("fcmovne", Alpha::FCMOVNET)
        .Case("fcmovlt", Alpha::FCMOVLTT)
        .Case("fcmovle", Alpha::FCMOVLET)
        .Case("fcmovgt", Alpha::FCMOVGTT)
        .Case("fcmovge", Alpha::FCMOVGET)
        .Default(0);
  }

  static bool isFP3OpMnemonic(StringRef Name) {
    return StringSwitch<bool>(Name)
        .Cases({"adds", "subs", "muls", "divs"}, true)
        .Cases({"addt", "subt", "mult", "divt"}, true)
        .Cases({"cmpteq", "cmptlt", "cmptle", "cmptun"}, true)
        .Cases({"cpys", "cpysn", "cpyse"}, true)
        .Default(false);
  }

  static bool isFP2OpMnemonic(StringRef Name) {
    return StringSwitch<bool>(Name)
        .Cases({"sqrts", "sqrtt"}, true)
        .Cases({"cvtqs", "cvtqt", "cvttq", "cvtst", "cvtts"}, true)
        .Cases({"cvtlq", "cvtql"}, true)
        .Default(false);
  }

  // Maps Alpha IEEE FP qualifier string to a 4-bit index:
  //   bits 3..2: trap mode (0=none, 1=/u or /v, 2=/su or /sv, 3=/sui or /svi)
  //   bits 1..0: rounding  (0=normal, 1=/c, 2=/m, 3=/d)
  static std::optional<unsigned> parseIEEEQualIndex(StringRef Qual,
                                                    bool AllowRounding,
                                                    bool UseVTrap) {
    bool HasS = false, HasU = false, HasV = false, HasI = false;
    bool HasC = false, HasM = false, HasD = false;
    for (char Ch : Qual) {
      switch (Ch) {
      case 's': HasS = true; break;
      case 'u': HasU = true; break;
      case 'v': HasV = true; break;
      case 'i': HasI = true; break;
      case 'c': HasC = true; break;
      case 'm': HasM = true; break;
      case 'd': HasD = true; break;
      default:
        return std::nullopt;
      }
    }
    unsigned RndCount = (HasC ? 1 : 0) + (HasM ? 1 : 0) + (HasD ? 1 : 0);
    if (RndCount > 1 || (!AllowRounding && RndCount > 0))
      return std::nullopt;

    unsigned RndIdx = 0;
    if (HasC)      RndIdx = 1;
    else if (HasM) RndIdx = 2;
    else if (HasD) RndIdx = 3;

    unsigned TrapIdx = 0;
    if (UseVTrap) {
      if (HasU)
        return std::nullopt;
      if (!HasS && !HasV && !HasI)      TrapIdx = 0;
      else if (!HasS && HasV && !HasI)  TrapIdx = 1;
      else if (HasS && HasV && !HasI)   TrapIdx = 2;
      else if (HasS && HasV && HasI)    TrapIdx = 3;
      else                              return std::nullopt;
    } else {
      if (HasV)
        return std::nullopt;
      if (!HasS && !HasU && !HasI)      TrapIdx = 0;
      else if (!HasS && HasU && !HasI)  TrapIdx = 1;
      else if (HasS && HasU && !HasI)   TrapIdx = 2;
      else if (HasS && HasU && HasI)    TrapIdx = 3;
      else                              return std::nullopt;
    }
    return (TrapIdx << 2) | RndIdx;
  }

  static unsigned resolveFP3Op(StringRef Name, StringRef Qual) {
    if (Name == "cpys" || Name == "cpysn" || Name == "cpyse") {
      if (!Qual.empty())
        return 0;
      if (Name == "cpys")  return Alpha::CPYST;
      if (Name == "cpysn") return Alpha::CPYSNT;
      return Alpha::CPYSET;
    }

    if (Name == "cmptun" || Name == "cmpteq" || Name == "cmptlt" ||
        Name == "cmptle") {
      auto Idx = parseIEEEQualIndex(Qual, /*AllowRounding=*/false,
                                    /*UseVTrap=*/false);
      if (!Idx || (*Idx != 0 && *Idx != 8))
        return 0;
      bool IsSU = (*Idx == 8);
      if (Name == "cmptun") return IsSU ? Alpha::CMPTUN : Alpha::CMPTUN_NONE;
      if (Name == "cmpteq") return IsSU ? Alpha::CMPTEQ : Alpha::CMPTEQ_NONE;
      if (Name == "cmptlt") return IsSU ? Alpha::CMPTLT : Alpha::CMPTLT_NONE;
      return IsSU ? Alpha::CMPTLE : Alpha::CMPTLE_NONE;
    }

    auto Idx = parseIEEEQualIndex(Qual, /*AllowRounding=*/true,
                                  /*UseVTrap=*/false);
    if (!Idx)
      return 0;

#define ALPHA_FP_SU_TABLE(P)                                                   \
  {Alpha::P##_NONE, Alpha::P##_C,    Alpha::P##_M,    Alpha::P##_D,            \
   Alpha::P##_U,    Alpha::P##_UC,   Alpha::P##_UM,   Alpha::P##_UD,           \
   Alpha::P,        Alpha::P##_SUC,  Alpha::P##_SUM,  Alpha::P##_SUD,          \
   Alpha::P##_SUI,  Alpha::P##_SUIC, Alpha::P##_SUIM, Alpha::P##_SUID}

    static constexpr unsigned AddsTable[16] = ALPHA_FP_SU_TABLE(ADDS);
    static constexpr unsigned SubsTable[16] = ALPHA_FP_SU_TABLE(SUBS);
    static constexpr unsigned MulsTable[16] = ALPHA_FP_SU_TABLE(MULS);
    static constexpr unsigned DivsTable[16] = ALPHA_FP_SU_TABLE(DIVS);
    static constexpr unsigned AddtTable[16] = ALPHA_FP_SU_TABLE(ADDT);
    static constexpr unsigned SubtTable[16] = ALPHA_FP_SU_TABLE(SUBT);
    static constexpr unsigned MultTable[16] = ALPHA_FP_SU_TABLE(MULT);
    static constexpr unsigned DivtTable[16] = ALPHA_FP_SU_TABLE(DIVT);

    if (Name == "adds") return AddsTable[*Idx];
    if (Name == "subs") return SubsTable[*Idx];
    if (Name == "muls") return MulsTable[*Idx];
    if (Name == "divs") return DivsTable[*Idx];
    if (Name == "addt") return AddtTable[*Idx];
    if (Name == "subt") return SubtTable[*Idx];
    if (Name == "mult") return MultTable[*Idx];
    if (Name == "divt") return DivtTable[*Idx];
    return 0;
  }

  static unsigned resolveFP2Op(StringRef Name, StringRef Qual) {
    if (Name == "cvtlq")
      return Qual.empty() ? Alpha::CVTLQ : 0;
    if (Name == "cvtql") {
      if (Qual.empty())  return Alpha::CVTQL;
      if (Qual == "v")   return Alpha::CVTQL_V;
      if (Qual == "sv")  return Alpha::CVTQL_SV;
      return 0;
    }
    if (Name == "cvtst") {
      if (Qual.empty())  return Alpha::CVTST_NONE;
      if (Qual == "s")   return Alpha::CVTST;
      return 0;
    }
    if (Name == "cvttq") {
      auto Idx = parseIEEEQualIndex(Qual, /*AllowRounding=*/true,
                                    /*UseVTrap=*/true);
      if (!Idx)
        return 0;
      static constexpr unsigned CvttqTable[16] = {
          Alpha::CVTTQ_NONE, Alpha::CVTTQ_C,    Alpha::CVTTQ_M,
          Alpha::CVTTQ_D,    Alpha::CVTTQ_V,    Alpha::CVTTQ_VC,
          Alpha::CVTTQ_VM,   Alpha::CVTTQ_VD,   Alpha::CVTTQ_SV,
          Alpha::CVTTQ,      Alpha::CVTTQ_SVM,  Alpha::CVTTQ_SVD,
          Alpha::CVTTQ_SVI,  Alpha::CVTTQ_SVIC, Alpha::CVTTQ_SVIM,
          Alpha::CVTTQ_SVID};
      return CvttqTable[*Idx];
    }

    auto Idx = parseIEEEQualIndex(Qual, /*AllowRounding=*/true,
                                  /*UseVTrap=*/false);
    if (!Idx)
      return 0;

#define ALPHA_FP_BASE_TABLE(P)                                                 \
  {Alpha::P,        Alpha::P##_C,    Alpha::P##_M,    Alpha::P##_D,            \
   Alpha::P##_U,    Alpha::P##_UC,   Alpha::P##_UM,   Alpha::P##_UD,           \
   Alpha::P##_SU,   Alpha::P##_SUC,  Alpha::P##_SUM,  Alpha::P##_SUD,          \
   Alpha::P##_SUI,  Alpha::P##_SUIC, Alpha::P##_SUIM, Alpha::P##_SUID}

    static constexpr unsigned CvtqsTable[16] = ALPHA_FP_BASE_TABLE(CVTQS);
    static constexpr unsigned CvtqtTable[16] = ALPHA_FP_BASE_TABLE(CVTQT);
    static constexpr unsigned CvttsTable[16] = ALPHA_FP_SU_TABLE(CVTTS);
    static constexpr unsigned SqrtsTable[16] = ALPHA_FP_SU_TABLE(SQRTS);
    static constexpr unsigned SqrttTable[16] = ALPHA_FP_SU_TABLE(SQRTT);

#undef ALPHA_FP_BASE_TABLE
#undef ALPHA_FP_SU_TABLE

    if (Name == "cvtqs") return CvtqsTable[*Idx];
    if (Name == "cvtqt") return CvtqtTable[*Idx];
    if (Name == "cvtts") return CvttsTable[*Idx];
    if (Name == "sqrts") return SqrtsTable[*Idx];
    if (Name == "sqrtt") return SqrttTable[*Idx];
    return 0;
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

  //===--------------------------------------------------------------------===//
  // Macro & Standard MCInst Emission Helpers
  //===--------------------------------------------------------------------===//

  void appendTrailingSpecifier(MCInst &Inst) {
    if (RelocSpecifier != Alpha::S_None) {
      const MCExpr *Zero = MCConstantExpr::create(0, getContext());
      Inst.addOperand(MCOperand::createExpr(
          MCSpecifierExpr::create(Zero, RelocSpecifier, getContext())));
    }
  }

  void emitBISReg(MCStreamer &Out, SMLoc Loc, MCRegister Dst, MCRegister Ra,
                  MCRegister Rb) {
    MCInst Inst;
    Inst.setLoc(Loc);
    Inst.setOpcode(Alpha::BISr);
    Inst.addOperand(MCOperand::createReg(Dst));
    Inst.addOperand(MCOperand::createReg(Ra));
    Inst.addOperand(MCOperand::createReg(Rb));
    Out.emitInstruction(Inst, getSTI());
  }

  void emitLDA(MCStreamer &Out, SMLoc Loc, unsigned Opc, MCRegister Dst,
               int64_t Disp, MCRegister Base) {
    MCInst Inst;
    Inst.setLoc(Loc);
    Inst.setOpcode(Opc);
    Inst.addOperand(MCOperand::createReg(Dst));
    Inst.addOperand(MCOperand::createImm(Disp));
    Inst.addOperand(MCOperand::createReg(Base));
    Out.emitInstruction(Inst, getSTI());
  }

  void emitLoadImm32(MCStreamer &Out, SMLoc Loc, MCRegister Dst, int32_t Val) {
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

  void emitLoadImm64(MCStreamer &Out, SMLoc Loc, MCRegister Dst, int64_t Val) {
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

  bool emitStandardMCInst(SMLoc IDLoc, unsigned InstOpcode,
                          OperandVector &Operands, MCStreamer &Out) {
    if (!InstOpcode)
      return Error(IDLoc, "Alpha instruction parsing is not implemented");

    MCInst Inst;
    Inst.setLoc(IDLoc);
    Inst.setOpcode(InstOpcode);
    bool SpecifierApplied = false;
    auto AddOperand = [&](unsigned I) {
      auto &Operand = static_cast<AlphaOperand &>(*Operands[I]);
      if (Operand.isReg())
        Inst.addOperand(MCOperand::createReg(Operand.getReg()));
      else if (RelocSpecifier != Alpha::S_None && !SpecifierApplied &&
               (Operand.isImm() || Operand.isExpr())) {
        const MCExpr *SubExpr =
            Operand.isExpr()
                ? Operand.getExpr()
                : MCConstantExpr::create(Operand.getImm(), getContext());
        Inst.addOperand(MCOperand::createExpr(
            MCSpecifierExpr::create(SubExpr, RelocSpecifier, getContext())));
        SpecifierApplied = true;
      } else if (Operand.isImm())
        Inst.addOperand(MCOperand::createImm(Operand.getImm()));
      else if (Operand.isExpr())
        Inst.addOperand(MCOperand::createExpr(Operand.getExpr()));
    };

    // Alpha operate instructions are written as RA,RB-or-literal,RC (or RB,RC
    // for unary operate), while their TableGen operand order has the def first.
    if (CurKind == ParsedKind::Operate) {
      AddOperand(3);
      AddOperand(1);
      AddOperand(2);
      if (isIntCmovOpcode(InstOpcode))
        AddOperand(3); // Tied $RFALSE = $RDEST operand.
    } else if (CurKind == ParsedKind::UnaryOperate) {
      AddOperand(2);
      AddOperand(1);
    } else if (CurKind == ParsedKind::StoreCond) {
      // STL_C/STQ_C have a tied output $RR = $RA before $RA, $DISP, $RB.
      AddOperand(1);
      AddOperand(1);
      AddOperand(2);
      AddOperand(3);
    } else {
      for (unsigned I = 1, E = Operands.size(); I != E; ++I)
        AddOperand(I);
    }
    if (RelocSpecifier != Alpha::S_None && !SpecifierApplied)
      appendTrailingSpecifier(Inst);

    Out.emitInstruction(Inst, getSTI());
    return false;
  }

  //===--------------------------------------------------------------------===//
  // Register & Operand Parsing (backed by TableGen MatchRegisterName/AltName)
  //===--------------------------------------------------------------------===//

  bool isFPR(MCRegister Reg) {
    const MCRegisterInfo *MRI = getContext().getRegisterInfo();
    return MRI->getRegClass(Alpha::F8RCRegClassID).contains(Reg);
  }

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

  bool isNextTokenGPR() {
    if (getLexer().is(AsmToken::Dollar))
      return true;
    if (getLexer().is(AsmToken::Identifier)) {
      if (MCRegister Reg = matchNamedReg(getLexer().getTok().getString()))
        return !isFPR(Reg);
    }
    return false;
  }

  bool parseReg(MCRegister &Reg, SMLoc &StartLoc, SMLoc &EndLoc,
                RegKind ExpectedKind) {
    StartLoc = getParser().getTok().getLoc();

    if (getLexer().is(AsmToken::Dollar))
      getParser().Lex();

    MCRegister Matched = Alpha::NoRegister;
    if (getLexer().is(AsmToken::Integer)) {
      int64_t RegNo = getParser().getTok().getIntVal();
      if (RegNo < 0 || RegNo > 31)
        return Error(StartLoc, "invalid Alpha register");
      Matched = MatchRegisterName("$" + std::to_string(RegNo));
    } else if (getLexer().is(AsmToken::Identifier)) {
      StringRef Ident = getParser().getTok().getString();
      Matched = matchNamedReg(Ident);
      if (!Matched) {
        // Distinguish out-of-range f32/r32 from non-register tokens.
        std::string Lower = Ident.lower();
        int64_t Num = -1;
        if ((StringRef(Lower).starts_with("f") ||
             StringRef(Lower).starts_with("r")) &&
            Lower.size() > 1 &&
            !StringRef(Lower).drop_front(1).getAsInteger(10, Num))
          return Error(StartLoc, "invalid Alpha register");
        return Error(StartLoc, "expected Alpha register");
      }
    } else {
      return Error(StartLoc, "expected Alpha register");
    }

    if (!Matched)
      return Error(StartLoc, "invalid Alpha register");

    bool RegIsFPR = isFPR(Matched);
    if (ExpectedKind == RegKind::GPR && RegIsFPR)
      return Error(StartLoc, "expected Alpha integer register");
    if (ExpectedKind == RegKind::FPR && !RegIsFPR)
      return Error(StartLoc, "expected Alpha floating-point register");

    Reg = Matched;
    EndLoc = getParser().getTok().getEndLoc();
    getParser().Lex();
    return false;
  }

  bool parseRegisterOperand(OperandVector &Operands,
                            RegKind ExpectedKind = RegKind::GPR) {
    MCRegister Reg;
    SMLoc StartLoc;
    SMLoc EndLoc;
    if (parseReg(Reg, StartLoc, EndLoc, ExpectedKind))
      return true;
    Operands.push_back(AlphaOperand::createReg(Reg, StartLoc, EndLoc));
    return false;
  }

  bool parseImmediateOperand(OperandVector &Operands) {
    SMLoc StartLoc = getParser().getTok().getLoc();
    // Stop before a trailing ELF relocation suffix ('!lituse_...').
    if (getLexer().is(AsmToken::Integer) &&
        getLexer().peekTok().is(AsmToken::Exclaim)) {
      int64_t Imm = getParser().getTok().getIntVal();
      SMLoc EndLoc = getParser().getTok().getEndLoc();
      getParser().Lex();
      Operands.push_back(AlphaOperand::createImm(Imm, StartLoc, EndLoc));
      return false;
    }
    int64_t Imm;
    if (getParser().parseAbsoluteExpression(Imm))
      return true;
    SMLoc EndLoc = getParser().getTok().getLoc();
    Operands.push_back(AlphaOperand::createImm(Imm, StartLoc, EndLoc));
    return false;
  }

  bool parseImmediateOrExpression(OperandVector &Operands,
                                  bool AllowDollarPrefix = false) {
    SMLoc StartLoc = getParser().getTok().getLoc();
    bool IsCOFF = getContext().getTargetTriple().isOSBinFormatCOFF();

    if (AllowDollarPrefix && IsCOFF && getLexer().is(AsmToken::Dollar) &&
        ((getLexer().peekTok().is(AsmToken::Identifier) &&
          getLexer().peekTok().getString().ends_with("..ng")) ||
         getLexer().peekTok().is(AsmToken::String)))
      getParser().Lex();

    // ASAXP supports multi-digit directional labels (1 through 255).
    if (getLexer().is(AsmToken::Integer) &&
        getLexer().peekTok().is(AsmToken::Identifier)) {
      AsmToken Label = getParser().getTok();
      StringRef Direction = getLexer().peekTok().getString();
      if (Direction == "f" || Direction == "b") {
        int64_t Number = Label.getIntVal();
        if (Number < 1 || Number > 255)
          return Error(StartLoc, "directional label must be between 1 and 255");
        getParser().Lex();
        MCSymbol *Symbol = getContext().getDirectionalLocalSymbol(
            Number, Direction == "b");
        const MCExpr *Expr = MCSymbolRefExpr::create(Symbol, getContext());
        SMLoc EndLoc = getParser().getTok().getEndLoc();
        getParser().Lex();
        Operands.push_back(AlphaOperand::createExpr(Expr, StartLoc, EndLoc));
        return false;
      }
    }

    // Numeric branch operands in the established GNU-style syntax are encoded
    // instruction displacements, not byte-address expressions.
    if (getLexer().is(AsmToken::Integer) || getLexer().is(AsmToken::Plus) ||
        getLexer().is(AsmToken::Minus))
      return parseImmediateOperand(Operands);

    // Alpha's canonical call spelling uses symbol..ng. BRADDR already carries
    // the non-GP call semantics in COFF, so the suffix is not part of the name.
    if (IsCOFF && getLexer().is(AsmToken::Identifier) &&
        getParser().getTok().getString().ends_with("..ng")) {
      StringRef Name = getParser().getTok().getString().drop_back(4);
      const MCExpr *Expr =
          MCSymbolRefExpr::create(getContext().getOrCreateSymbol(Name),
                                  getContext());
      SMLoc EndLoc = getParser().getTok().getEndLoc();
      getParser().Lex();
      Operands.push_back(AlphaOperand::createExpr(Expr, StartLoc, EndLoc));
      return false;
    }

    // Stop before a following relocation suffix. The generic expression
    // parser treats '!' as an operator and would consume it. Parse the common
    // symbol-plus-constant form here; otherwise use the generic parser.
    if (getLexer().is(AsmToken::Identifier)) {
      AsmToken::TokenKind NextKind = getLexer().peekTok().getKind();
      if (NextKind == AsmToken::Exclaim || NextKind == AsmToken::Plus ||
          NextKind == AsmToken::Minus) {
        StringRef Name = getParser().getTok().getString();
        const MCExpr *Expr = MCSymbolRefExpr::create(
            getContext().getOrCreateSymbol(Name), getContext());
        SMLoc EndLoc = getParser().getTok().getEndLoc();
        getParser().Lex();
        if (getLexer().is(AsmToken::Plus) || getLexer().is(AsmToken::Minus)) {
          bool IsSub = getLexer().is(AsmToken::Minus);
          getParser().Lex();
          if (getLexer().isNot(AsmToken::Integer))
            return Error(getParser().getTok().getLoc(),
                         "expected integer symbol addend");
          const MCExpr *Addend = MCConstantExpr::create(
              getParser().getTok().getIntVal(), getContext());
          EndLoc = getParser().getTok().getEndLoc();
          getParser().Lex();
          Expr = IsSub ? MCBinaryExpr::createSub(Expr, Addend, getContext())
                       : MCBinaryExpr::createAdd(Expr, Addend, getContext());
        }
        Operands.push_back(AlphaOperand::createExpr(Expr, StartLoc, EndLoc));
        return false;
      }
    }

    const MCExpr *Expr;
    if (getParser().parseExpression(Expr))
      return true;
    SMLoc EndLoc = getParser().getTok().getLoc();
    if (IsCOFF && getLexer().is(AsmToken::Identifier) &&
        getParser().getTok().getString() == "..ng")
      getParser().Lex();
    Operands.push_back(AlphaOperand::createExpr(Expr, StartLoc, EndLoc));
    return false;
  }

  bool parseComma() {
    if (!parseOptionalToken(AsmToken::Comma))
      return Error(getParser().getTok().getLoc(), "expected ','");
    return false;
  }

  bool parseEndOfStatement() {
    if (getLexer().is(AsmToken::Exclaim)) {
      SMLoc SuffixLoc = getParser().getTok().getLoc();
      RelocLoc = SuffixLoc;
      getParser().Lex();
      if (getLexer().isNot(AsmToken::Identifier))
        return Error(SuffixLoc, "expected Alpha relocation suffix");

      StringRef Name = getParser().getTok().getString();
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
                           .Default(Alpha::S_None);
      if (RelocSpecifier == Alpha::S_None)
        return Error(SuffixLoc, "unknown Alpha relocation suffix");
      getParser().Lex();

      if (getLexer().is(AsmToken::Exclaim)) {
        getParser().Lex();
        if (getLexer().isNot(AsmToken::Integer))
          return Error(getParser().getTok().getLoc(),
                       "expected Alpha relocation sequence number");
        RelocSequence = getParser().getTok().getIntVal();
        getParser().Lex();
      }
    }
    if (getLexer().isNot(AsmToken::EndOfStatement))
      return Error(getParser().getTok().getLoc(), "unexpected token");
    getParser().Lex();
    return false;
  }

  bool parseEndOfInstruction() {
    if (parseEndOfStatement())
      return true;
    if (!getContext().getTargetTriple().isOSBinFormatELF())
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
      if (CurrentOpcode != Alpha::LDAH)
        return Error(CurrentInstructionLoc,
                     "explicit !gpdisp sequence must start with ldah");
      PendingGPDISPSequence = RelocSequence;
      PendingGPDISPLoc = RelocLoc;
      PendingGPDISPInterrupted = false;
      return false;
    }

    if (PendingGPDISPInterrupted) {
      PendingGPDISPSequence.reset();
      return Error(CurrentInstructionLoc,
                   "explicit !gpdisp sequence pairs must be adjacent");
    }
    if (RelocSpecifier != Alpha::S_GPDISP || !RelocSequence) {
      PendingGPDISPSequence.reset();
      return Error(CurrentInstructionLoc,
                   "expected adjacent lda with matching explicit !gpdisp "
                   "sequence");
    }
    if (RelocSequence != PendingGPDISPSequence) {
      PendingGPDISPSequence.reset();
      return Error(RelocLoc, "mismatched explicit !gpdisp sequence number");
    }
    if (CurrentOpcode != Alpha::LDA) {
      PendingGPDISPSequence.reset();
      return Error(CurrentInstructionLoc,
                   "explicit !gpdisp sequence must end with lda");
    }

    PendingGPDISPSequence.reset();
    PendingGPDISPInterrupted = false;
    return false;
  }

  //===--------------------------------------------------------------------===//
  // Instruction Format Parsers
  //===--------------------------------------------------------------------===//

  bool parseRetInstruction() {
    CurJumpRa = Alpha::R31;
    CurJumpRb = Alpha::R26;
    CurJumpHint = 1;
    if (getLexer().is(AsmToken::EndOfStatement) ||
        getLexer().is(AsmToken::Exclaim))
      return parseEndOfInstruction();

    bool IsCOFF = getContext().getTargetTriple().isOSBinFormatCOFF();
    MCRegister Ra = Alpha::R31, Rb = Alpha::R26;
    SMLoc StartLoc, EndLoc;
    if (getLexer().is(AsmToken::LParen) && IsCOFF) {
      // Shorthand `ret ($Rb)[, hint]`.
    } else {
      if (parseReg(Ra, StartLoc, EndLoc, RegKind::GPR))
        return true;
      if (!IsCOFF && Ra != Alpha::R31)
        return Error(StartLoc, "ret destination register must be $31");
      if (parseComma())
        return true;
    }
    if (!parseOptionalToken(AsmToken::LParen))
      return Error(getParser().getTok().getLoc(), "expected '('");
    if (parseReg(Rb, StartLoc, EndLoc, RegKind::GPR))
      return true;
    if (!IsCOFF && Rb != Alpha::R26)
      return Error(StartLoc, "ret return-address register must be $26");
    if (!parseOptionalToken(AsmToken::RParen))
      return Error(getParser().getTok().getLoc(), "expected ')'");

    int64_t Hint = 1;
    if (getLexer().is(AsmToken::Comma)) {
      getParser().Lex();
      SMLoc HintLoc = getParser().getTok().getLoc();
      if (getLexer().isNot(AsmToken::Integer) &&
          getLexer().isNot(AsmToken::Minus) && getLexer().isNot(AsmToken::Plus))
        return Error(HintLoc, "expected integer ret hint");
      if (getParser().parseAbsoluteExpression(Hint))
        return true;
      if (!IsCOFF && Hint != 1)
        return Error(HintLoc, "ret hint must be 1");
    }
    CurJumpRa = Ra;
    CurJumpRb = Rb;
    CurJumpHint = Hint;
    return parseEndOfInstruction();
  }

  bool parseJSRInstruction() {
    bool IsCOFF = getContext().getTargetTriple().isOSBinFormatCOFF();
    MCRegister Ra = Alpha::R26, Rb = Alpha::R27;
    SMLoc StartLoc, EndLoc;
    if (parseReg(Ra, StartLoc, EndLoc, RegKind::GPR))
      return true;
    if (!IsCOFF && Ra != Alpha::R26)
      return Error(StartLoc, "jsr destination register must be $26");
    if (parseComma())
      return true;
    if (!parseOptionalToken(AsmToken::LParen))
      return Error(getParser().getTok().getLoc(), "expected '('");
    if (parseReg(Rb, StartLoc, EndLoc, RegKind::GPR))
      return true;
    if (!IsCOFF && Rb != Alpha::R27)
      return Error(StartLoc, "jsr procedure-value register must be $27");
    if (!parseOptionalToken(AsmToken::RParen))
      return Error(getParser().getTok().getLoc(), "expected ')'");

    int64_t Hint = 0;
    if (getLexer().is(AsmToken::Comma)) {
      getParser().Lex();
      SMLoc HintLoc = getParser().getTok().getLoc();
      if (getLexer().isNot(AsmToken::Integer) &&
          getLexer().isNot(AsmToken::Minus) && getLexer().isNot(AsmToken::Plus))
        return Error(HintLoc, "expected integer jsr hint");
      if (getLexer().is(AsmToken::Integer) &&
          getLexer().peekTok().is(AsmToken::Exclaim)) {
        Hint = getParser().getTok().getIntVal();
        getParser().Lex();
      } else if (getParser().parseAbsoluteExpression(Hint)) {
        return true;
      }
      if (!IsCOFF && Hint != 0)
        return Error(HintLoc, "non-zero jsr hints are unsupported");
    }
    CurJumpRa = Ra;
    CurJumpRb = Rb;
    CurJumpHint = Hint;
    return parseEndOfInstruction();
  }

  bool parseJMPInstruction() {
    MCRegister Ra = Alpha::R31, Rb = Alpha::R26;
    SMLoc StartLoc, EndLoc;
    if (!getLexer().is(AsmToken::LParen)) {
      if (parseReg(Ra, StartLoc, EndLoc, RegKind::GPR))
        return true;
      if (parseComma())
        return true;
    }
    if (!parseOptionalToken(AsmToken::LParen))
      return Error(getParser().getTok().getLoc(), "expected '('");
    if (parseReg(Rb, StartLoc, EndLoc, RegKind::GPR))
      return true;
    if (!parseOptionalToken(AsmToken::RParen))
      return Error(getParser().getTok().getLoc(), "expected ')'");

    int64_t Hint = 0;
    if (getLexer().is(AsmToken::Comma)) {
      getParser().Lex();
      if (getParser().parseAbsoluteExpression(Hint))
        return true;
    }
    CurJumpRa = Ra;
    CurJumpRb = Rb;
    CurJumpHint = Hint;
    return parseEndOfInstruction();
  }

  bool parseJSRCoroutineInstruction() {
    MCRegister Ra, Rb;
    SMLoc StartLoc, EndLoc;
    if (parseReg(Ra, StartLoc, EndLoc, RegKind::GPR) || parseComma())
      return true;
    if (!parseOptionalToken(AsmToken::LParen))
      return Error(getParser().getTok().getLoc(), "expected '('");
    if (parseReg(Rb, StartLoc, EndLoc, RegKind::GPR))
      return true;
    if (!parseOptionalToken(AsmToken::RParen))
      return Error(getParser().getTok().getLoc(), "expected ')'");

    int64_t Hint = 0;
    if (getLexer().is(AsmToken::Comma)) {
      getParser().Lex();
      if (getParser().parseAbsoluteExpression(Hint))
        return true;
    }
    CurJumpRa = Ra;
    CurJumpRb = Rb;
    CurJumpHint = Hint;
    return parseEndOfInstruction();
  }

  bool parseSingleRegInstruction(OperandVector &Operands) {
    if (parseRegisterOperand(Operands, RegKind::GPR))
      return true;
    return parseEndOfInstruction();
  }

  bool parseAmaskInstruction(OperandVector &Operands) {
    if (getLexer().is(AsmToken::Hash)) {
      getParser().Lex();
      if (parseImmediateOperand(Operands))
        return true;
    } else if (isNextTokenGPR()) {
      if (parseRegisterOperand(Operands, RegKind::GPR))
        return true;
    } else {
      if (parseImmediateOperand(Operands))
        return true;
    }
    if (parseComma() || parseRegisterOperand(Operands, RegKind::GPR))
      return true;
    return parseEndOfInstruction();
  }

  bool parseRPCCInstruction(OperandVector &Operands) {
    if (parseRegisterOperand(Operands, RegKind::GPR))
      return true;
    if (parseOptionalToken(AsmToken::Comma)) {
      if (!parseOptionalToken(AsmToken::LParen))
        return Error(getParser().getTok().getLoc(), "expected '('");
      if (parseRegisterOperand(Operands, RegKind::GPR))
        return true;
      if (!parseOptionalToken(AsmToken::RParen))
        return Error(getParser().getTok().getLoc(), "expected ')'");
    }
    return parseEndOfInstruction();
  }

  bool parsePrefetchInstruction(OperandVector &Operands) {
    // Accept `op 0($Rb)` or `op ($Rb)`.
    if (getLexer().isNot(AsmToken::LParen)) {
      int64_t Disp = 0;
      if (getParser().parseAbsoluteExpression(Disp))
        return true;
    }
    if (!parseOptionalToken(AsmToken::LParen))
      return Error(getParser().getTok().getLoc(), "expected '('");
    if (parseRegisterOperand(Operands, RegKind::GPR))
      return true;
    if (!parseOptionalToken(AsmToken::RParen))
      return Error(getParser().getTok().getLoc(), "expected ')'");
    return parseEndOfInstruction();
  }

  bool parseUnaryOperateInstruction(OperandVector &Operands) {
    if (parseRegisterOperand(Operands, RegKind::GPR) || parseComma() ||
        parseRegisterOperand(Operands, RegKind::GPR))
      return true;
    return parseEndOfInstruction();
  }

  bool parseTwoFPRInstruction(OperandVector &Operands) {
    if (parseRegisterOperand(Operands, RegKind::FPR) || parseComma() ||
        parseRegisterOperand(Operands, RegKind::FPR))
      return true;
    return parseEndOfInstruction();
  }

  bool parseThreeFPRInstruction(OperandVector &Operands) {
    if (parseRegisterOperand(Operands, RegKind::FPR) || parseComma() ||
        parseRegisterOperand(Operands, RegKind::FPR) || parseComma() ||
        parseRegisterOperand(Operands, RegKind::FPR))
      return true;
    return parseEndOfInstruction();
  }

  bool parseFPCRInstruction(OperandVector &Operands) {
    if (parseRegisterOperand(Operands, RegKind::FPR))
      return true;
    if (parseOptionalToken(AsmToken::Comma)) {
      if (parseRegisterOperand(Operands, RegKind::FPR) || parseComma() ||
          parseRegisterOperand(Operands, RegKind::FPR))
        return true;
    }
    return parseEndOfInstruction();
  }

  bool parseOneOrTwoGPRInstruction(OperandVector &Operands) {
    MCRegister First;
    SMLoc StartLoc, EndLoc;
    if (parseReg(First, StartLoc, EndLoc, RegKind::GPR))
      return true;
    Operands.push_back(AlphaOperand::createReg(First, StartLoc, EndLoc));
    if (parseOptionalToken(AsmToken::Comma)) {
      if (parseRegisterOperand(Operands, RegKind::GPR))
        return true;
    } else {
      Operands.push_back(AlphaOperand::createReg(First, StartLoc, EndLoc));
    }
    return parseEndOfInstruction();
  }

  bool parseMovMacro(OperandVector &Operands) {
    if (isNextTokenGPR()) {
      if (parseRegisterOperand(Operands, RegKind::GPR))
        return true;
    } else {
      if (getLexer().is(AsmToken::Hash))
        getParser().Lex();
      if (parseImmediateOperand(Operands))
        return true;
    }
    if (parseComma() || parseRegisterOperand(Operands, RegKind::GPR))
      return true;
    return parseEndOfInstruction();
  }

  bool parseNegMacro(OperandVector &Operands) {
    if (isNextTokenGPR()) {
      MCRegister First;
      SMLoc StartLoc, EndLoc;
      if (parseReg(First, StartLoc, EndLoc, RegKind::GPR))
        return true;
      Operands.push_back(AlphaOperand::createReg(First, StartLoc, EndLoc));
      if (parseOptionalToken(AsmToken::Comma)) {
        if (parseRegisterOperand(Operands, RegKind::GPR))
          return true;
      } else {
        Operands.push_back(AlphaOperand::createReg(First, StartLoc, EndLoc));
      }
    } else {
      if (getLexer().is(AsmToken::Hash))
        getParser().Lex();
      if (parseImmediateOperand(Operands) || parseComma() ||
          parseRegisterOperand(Operands, RegKind::GPR))
        return true;
    }
    return parseEndOfInstruction();
  }

  bool parseLoadImmMacro(OperandVector &Operands) {
    if (parseRegisterOperand(Operands, RegKind::GPR) || parseComma())
      return true;
    if (getLexer().is(AsmToken::Hash))
      getParser().Lex();
    if (parseImmediateOperand(Operands))
      return true;
    return parseEndOfInstruction();
  }

  bool parseOperateInstruction(OperandVector &Operands) {
    if (parseRegisterOperand(Operands, RegKind::GPR) || parseComma())
      return true;

    if (getLexer().is(AsmToken::Hash)) {
      getParser().Lex();
      if (parseImmediateOperand(Operands))
        return true;
    } else if (isNextTokenGPR()) {
      if (parseRegisterOperand(Operands, RegKind::GPR))
        return true;
    } else {
      if (parseImmediateOperand(Operands))
        return true;
    }

    if (parseComma() || parseRegisterOperand(Operands, RegKind::GPR))
      return true;
    return parseEndOfInstruction();
  }

  bool parseMemoryInstruction(OperandVector &Operands, bool IsFP,
                              bool AllowImplicitBase) {
    if (parseRegisterOperand(Operands, IsFP ? RegKind::FPR : RegKind::GPR) ||
        parseComma())
      return true;

    if (getLexer().is(AsmToken::LParen)) {
      SMLoc Loc = getParser().getTok().getLoc();
      Operands.push_back(AlphaOperand::createImm(0, Loc, Loc));
      getParser().Lex();
      if (parseRegisterOperand(Operands, RegKind::GPR))
        return true;
      if (!parseOptionalToken(AsmToken::RParen))
        return Error(getParser().getTok().getLoc(), "expected ')'");
      return parseEndOfInstruction();
    }

    if (parseImmediateOrExpression(Operands))
      return true;

    if (parseOptionalToken(AsmToken::LParen)) {
      if (parseRegisterOperand(Operands, RegKind::GPR))
        return true;
      if (!parseOptionalToken(AsmToken::RParen))
        return Error(getParser().getTok().getLoc(), "expected ')'");
    } else if (AllowImplicitBase) {
      SMLoc Loc = getParser().getTok().getLoc();
      Operands.push_back(AlphaOperand::createReg(Alpha::R31, Loc, Loc));
      CurLDAImplicitBase = true;
    } else {
      return Error(getParser().getTok().getLoc(), "expected '('");
    }
    return parseEndOfInstruction();
  }

  bool parsePALInstruction(OperandVector &Operands) {
    SMLoc StartLoc = getParser().getTok().getLoc();
    bool IsCOFF = getContext().getTargetTriple().isOSBinFormatCOFF();

    if (getLexer().is(AsmToken::Identifier)) {
      StringRef Ident = getParser().getTok().getString();
      if (auto Code = lookupPALCode(Ident, IsCOFF)) {
        SMLoc EndLoc = getParser().getTok().getEndLoc();
        getParser().Lex();
        Operands.push_back(AlphaOperand::createImm(*Code, StartLoc, EndLoc));
        return parseEndOfInstruction();
      }
    }

    if (parseImmediateOperand(Operands))
      return true;
    return parseEndOfInstruction();
  }

  bool parseConditionalBranchInstruction(OperandVector &Operands, bool IsFP) {
    if (parseRegisterOperand(Operands, IsFP ? RegKind::FPR : RegKind::GPR) ||
        parseComma() || parseImmediateOrExpression(Operands, true))
      return true;
    return parseEndOfInstruction();
  }

  bool parseUnconditionalBranchInstruction(OperandVector &Operands) {
    bool IsCOFF = getContext().getTargetTriple().isOSBinFormatCOFF();
    MCRegister Expected = CurrentOpcode == Alpha::BR ? Alpha::R31 : Alpha::R26;
    CurBranchLinkReg = Expected;

    // The canonical printer includes the link register ($31 for br, $26 for
    // bsr), while the compact form omits it. Accept both spellings; preserve
    // strict link-register validation on ELF while allowing arbitrary link
    // registers on COFF/ASAXP.
    bool HasLinkReg = false;
    if (getLexer().is(AsmToken::Dollar)) {
      AsmToken Peek[2];
      if (getLexer().peekTokens(Peek) == 2 && Peek[1].is(AsmToken::Comma))
        HasLinkReg = true;
    } else if (getLexer().is(AsmToken::Identifier) &&
               getLexer().peekTok().is(AsmToken::Comma)) {
      HasLinkReg = true;
    }

    if (HasLinkReg) {
      MCRegister Reg;
      SMLoc StartLoc, EndLoc;
      if (parseReg(Reg, StartLoc, EndLoc, RegKind::GPR))
        return true;
      if (!IsCOFF && Reg != Expected)
        return Error(StartLoc, CurrentOpcode == Alpha::BR
                                   ? "br link register must be $31"
                                   : "bsr link register must be $26");
      CurBranchLinkReg = Reg;
      if (parseComma())
        return true;
    }
    if (parseImmediateOrExpression(Operands, true))
      return true;
    return parseEndOfInstruction();
  }
};

} // end anonymous namespace

extern "C" LLVM_ABI LLVM_EXTERNAL_VISIBILITY void
LLVMInitializeAlphaAsmParser() {
  RegisterMCAsmParser<AlphaAsmParser> X(getTheAlphaTarget());
}
