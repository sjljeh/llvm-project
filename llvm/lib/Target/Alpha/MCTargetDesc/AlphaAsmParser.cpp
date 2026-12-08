//===-- AlphaAsmParser.cpp - Minimal Alpha Assembly Parser ----------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "AlphaMCTargetDesc.h"
#include "TargetInfo/AlphaTargetInfo.h"
#include "llvm/ADT/StringSwitch.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/MC/MCInst.h"
#include "llvm/MC/MCInstrInfo.h"
#include "llvm/MC/MCParser/AsmLexer.h"
#include "llvm/MC/MCParser/MCAsmParser.h"
#include "llvm/MC/MCParser/MCParsedAsmOperand.h"
#include "llvm/MC/MCParser/MCTargetAsmParser.h"
#include "llvm/MC/MCRegister.h"
#include "llvm/MC/MCStreamer.h"
#include "llvm/MC/MCSubtargetInfo.h"
#include "llvm/MC/MCSymbolELF.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Support/raw_ostream.h"
#include <optional>

using namespace llvm;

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
  Alpha::Specifier RelocSpecifier = Alpha::S_None;
  std::optional<int64_t> RelocSequence;
  std::optional<int64_t> ActiveLiteralSequence;
  std::optional<int64_t> PendingGPDISPSequence;
  SMLoc CurrentInstructionLoc;
  SMLoc RelocLoc;
  SMLoc PendingGPDISPLoc;
  unsigned CurrentOpcode = 0;
  bool PendingGPDISPInterrupted = false;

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
    if (Directive == ".gprel32") {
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

    if (Directive == ".usepv") {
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
      unsigned Other;
      if (Kind.equals_insensitive("no"))
        Other = ELF::STO_ALPHA_NOPV;
      else if (Kind.equals_insensitive("std"))
        Other = ELF::STO_ALPHA_STD_GPLOAD;
      else {
        Error(getParser().getTok().getLoc(),
              "expected 'no' or 'std' after .usepv symbol");
        getParser().eatToEndOfStatement();
        return false;
      }
      getParser().Lex();
      auto *ELFSym = cast<MCSymbolELF>(Symbol);
      ELFSym->setOther((ELFSym->getOther() & 0x3) | Other);
      if (parseEndOfStatement())
        getParser().eatToEndOfStatement();
      return false;
    }

    bool IsProcedureMetadata =
        StringSwitch<bool>(Directive.lower())
            .Cases({".aent", ".ent", ".end", ".edata"}, true)
            .Cases({".eflag", ".fmask", ".frame", ".livereg"}, true)
            .Cases({".mask", ".prologue", ".save_ra"}, true)
            .Default(false);
    if (!IsProcedureMetadata)
      return true;

    // The 32-bit NT object streamer derives runtime-function records from
    // .seh directives. Accept legacy ASAXP procedure metadata for source
    // compatibility until its Alpha64 procedure-descriptor form is modeled.
    getParser().eatToEndOfStatement();
    return false;
  }

  static unsigned lookupOpcode(StringRef LowerName) {
    return StringSwitch<unsigned>(LowerName)
        .Case("unop", Alpha::UNOP)
        .Case("mb", Alpha::MB)
        .Case("wmb", Alpha::WMB)
        .Case("rpcc", Alpha::RPCC)
        .Case("call_pal", Alpha::CALL_PAL)
        .Case("addl", Alpha::ADDLr)
        .Case("addq", Alpha::ADDQr)
        .Case("subl", Alpha::SUBLr)
        .Case("subq", Alpha::SUBQr)
        .Case("mull", Alpha::MULLr)
        .Case("mulq", Alpha::MULQr)
        .Case("and", Alpha::ANDr)
        .Case("bic", Alpha::BICr)
        .Case("bis", Alpha::BISr)
        .Case("xor", Alpha::XORr)
        .Case("sll", Alpha::SLr)
        .Case("sra", Alpha::SRAr)
        .Case("srl", Alpha::SRLr)
        .Case("zapnot", Alpha::ZAPNOTi)
        .Case("cmpbge", Alpha::CMPBGE)
        .Case("cmpeq", Alpha::CMPEQ)
        .Case("cmple", Alpha::CMPLE)
        .Case("cmplt", Alpha::CMPLT)
        .Case("cmpule", Alpha::CMPULE)
        .Case("cmpult", Alpha::CMPULT)
        .Case("cmoveq", Alpha::CMOVEQr)
        .Case("extwl", Alpha::EXTWL)
        .Case("ctpop", Alpha::CTPOP)
        .Case("ctlz", Alpha::CTLZ)
        .Case("cttz", Alpha::CTTZ)
        .Case("beq", Alpha::BEQ)
        .Case("bne", Alpha::BNE)
        .Case("bge", Alpha::BGE)
        .Case("bgt", Alpha::BGT)
        .Case("ble", Alpha::BLE)
        .Case("blt", Alpha::BLT)
        .Case("blbc", Alpha::BLBC)
        .Case("blbs", Alpha::BLBS)
        .Case("br", Alpha::BR)
        .Case("bsr", Alpha::BSR)
        .Case("jsr", Alpha::JSR)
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
        .Case("sts", Alpha::STS)
        .Case("stt", Alpha::STT)
        .Case("ret", Alpha::RETDAG)
        .Default(0);
  }

  static bool isOperateOpcode(unsigned Opcode) {
    switch (Opcode) {
    case Alpha::ADDLr:
    case Alpha::ADDQr:
    case Alpha::SUBLr:
    case Alpha::SUBQr:
    case Alpha::MULLr:
    case Alpha::MULQr:
    case Alpha::ANDr:
    case Alpha::BICr:
    case Alpha::BISr:
    case Alpha::XORr:
    case Alpha::SLr:
    case Alpha::SRAr:
    case Alpha::SRLr:
    case Alpha::ZAPNOTi:
    case Alpha::CMPBGE:
    case Alpha::CMPEQ:
    case Alpha::CMPLE:
    case Alpha::CMPLT:
    case Alpha::CMPULE:
    case Alpha::CMPULT:
    case Alpha::CMOVEQr:
    case Alpha::EXTWL:
      return true;
    default:
      return false;
    }
  }

  static bool isUnaryOperateOpcode(unsigned Opcode) {
    return Opcode == Alpha::CTPOP || Opcode == Alpha::CTLZ ||
           Opcode == Alpha::CTTZ;
  }

  static bool isConditionalBranchOpcode(unsigned Opcode) {
    switch (Opcode) {
    case Alpha::BEQ:
    case Alpha::BNE:
    case Alpha::BGE:
    case Alpha::BGT:
    case Alpha::BLE:
    case Alpha::BLT:
    case Alpha::BLBC:
    case Alpha::BLBS:
      return true;
    default:
      return false;
    }
  }

  static bool isFPMemoryOpcode(unsigned Opcode) {
    return Opcode == Alpha::LDS || Opcode == Alpha::LDT ||
           Opcode == Alpha::STS || Opcode == Alpha::STT;
  }

  bool parseInstruction(ParseInstructionInfo &Info, StringRef Name,
                        SMLoc NameLoc, OperandVector &Operands) override {
    RelocSpecifier = Alpha::S_None;
    RelocSequence.reset();
    CurrentInstructionLoc = NameLoc;
    Operands.push_back(AlphaOperand::createToken(Name, NameLoc));

    std::string LowerName = Name.lower();
    unsigned Opcode = lookupOpcode(LowerName);

    if (!Opcode)
      return Error(NameLoc, "Alpha instruction parsing is not implemented");
    CurrentOpcode = Opcode;

    if (Opcode == Alpha::UNOP || Opcode == Alpha::MB || Opcode == Alpha::WMB)
      return parseEndOfInstruction();

    if (Opcode == Alpha::RETDAG)
      return parseRetInstruction();

    if (Opcode == Alpha::RPCC)
      return parseSingleRegInstruction(Operands);

    if (Opcode == Alpha::CALL_PAL)
      return parsePALInstruction(Operands);

    if (Opcode == Alpha::JSR)
      return parseJSRInstruction();

    if (Opcode == Alpha::BR || Opcode == Alpha::BSR)
      return parseUnconditionalBranchInstruction(Operands);

    if (isConditionalBranchOpcode(Opcode))
      return parseConditionalBranchInstruction(Operands);

    if (isUnaryOperateOpcode(Opcode))
      return parseUnaryOperateInstruction(Operands);

    if (isOperateOpcode(Opcode))
      return parseOperateInstruction(Operands);

    return parseMemoryInstruction(Operands, isFPMemoryOpcode(Opcode));
  }

  bool matchAndEmitInstruction(SMLoc IDLoc, unsigned &Opcode,
                               OperandVector &Operands, MCStreamer &Out,
                               uint64_t &ErrorInfo,
                               bool MatchingInlineAsm) override {
    auto &Mnemonic = static_cast<AlphaOperand &>(*Operands[0]);
    MCInst Inst;
    Inst.setLoc(IDLoc);

    std::string LowerName = Mnemonic.getToken().lower();
    StringRef Name = LowerName;
    unsigned BaseOpcode = lookupOpcode(Name);
    unsigned InstOpcode = BaseOpcode;

    bool IsOperate = isOperateOpcode(BaseOpcode);
    if (IsOperate) {
      auto &Src2 = static_cast<AlphaOperand &>(*Operands[2]);
      if (Name == "addl")
        InstOpcode = Src2.isReg() ? Alpha::ADDLr : Alpha::ADDLi;
      else if (Name == "addq")
        InstOpcode = Src2.isReg() ? Alpha::ADDQr : Alpha::ADDQi;
      else if (Name == "subl")
        InstOpcode = Src2.isReg() ? Alpha::SUBLr : Alpha::SUBLi;
      else if (Name == "subq")
        InstOpcode = Src2.isReg() ? Alpha::SUBQr : Alpha::SUBQi;
      else if (Name == "mull")
        InstOpcode = Src2.isReg() ? Alpha::MULLr : Alpha::MULLi;
      else if (Name == "mulq")
        InstOpcode = Src2.isReg() ? Alpha::MULQr : Alpha::MULQi;
      else if (Name == "and")
        InstOpcode = Src2.isReg() ? Alpha::ANDr : Alpha::ANDi;
      else if (Name == "bic")
        InstOpcode = Src2.isReg() ? Alpha::BICr : Alpha::BICi;
      else if (Name == "bis")
        InstOpcode = Src2.isReg() ? Alpha::BISr : Alpha::BISi;
      else if (Name == "xor")
        InstOpcode = Src2.isReg() ? Alpha::XORr : Alpha::XORi;
      else if (Name == "sll")
        InstOpcode = Src2.isReg() ? Alpha::SLr : Alpha::SLi;
      else if (Name == "sra")
        InstOpcode = Src2.isReg() ? Alpha::SRAr : Alpha::SRAi;
      else if (Name == "srl")
        InstOpcode = Src2.isReg() ? Alpha::SRLr : Alpha::SRLi;
      else if (Name == "zapnot")
        InstOpcode = Alpha::ZAPNOTi;
      else if (Name == "cmpbge")
        InstOpcode = Src2.isReg() ? Alpha::CMPBGE : Alpha::CMPBGEi;
      else if (Name == "cmpeq")
        InstOpcode = Src2.isReg() ? Alpha::CMPEQ : Alpha::CMPEQi;
      else if (Name == "cmple")
        InstOpcode = Src2.isReg() ? Alpha::CMPLE : Alpha::CMPLEi;
      else if (Name == "cmplt")
        InstOpcode = Src2.isReg() ? Alpha::CMPLT : Alpha::CMPLTi;
      else if (Name == "cmpule")
        InstOpcode = Src2.isReg() ? Alpha::CMPULE : Alpha::CMPULEi;
      else if (Name == "cmpult")
        InstOpcode = Src2.isReg() ? Alpha::CMPULT : Alpha::CMPULTi;
      else if (Name == "cmoveq")
        InstOpcode = Src2.isReg() ? Alpha::CMOVEQr : Alpha::CMOVEQi;
      else if (Name == "extwl")
        InstOpcode = Src2.isReg() ? Alpha::EXTWL : Alpha::EXTWLi;
    }

    if (Name == "ldah" &&
        static_cast<AlphaOperand &>(*Operands[2]).isExpr())
      InstOpcode = Alpha::LDAHr;

    if (!InstOpcode)
      return Error(IDLoc, "Alpha instruction parsing is not implemented");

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
    if (IsOperate) {
      AddOperand(3);
      AddOperand(1);
      AddOperand(2);
    } else if (isUnaryOperateOpcode(BaseOpcode)) {
      AddOperand(2);
      AddOperand(1);
    } else if (InstOpcode == Alpha::STL_C || InstOpcode == Alpha::STQ_C) {
      // STL_C/STQ_C have a tied output $RR = $RA before $RA, $DISP, $RB.
      AddOperand(1);
      AddOperand(1);
      AddOperand(2);
      AddOperand(3);
    } else {
      for (unsigned I = 1, E = Operands.size(); I != E; ++I)
        AddOperand(I);
    }
    if (RelocSpecifier != Alpha::S_None && !SpecifierApplied) {
      const MCExpr *Zero = MCConstantExpr::create(0, getContext());
      Inst.addOperand(MCOperand::createExpr(
          MCSpecifierExpr::create(Zero, RelocSpecifier, getContext())));
    }

    Out.emitInstruction(Inst, getSTI());
    return false;
  }

  void convertToMapAndConstraints(unsigned Kind,
                                   const OperandVector &Operands) override {}

  void onEndOfFile() override {
    if (PendingGPDISPSequence)
      Error(PendingGPDISPLoc, "unpaired explicit !gpdisp sequence");
  }

private:
  enum class RegKind { Any, GPR, FPR };

  bool parseReg(MCRegister &Reg, SMLoc &StartLoc, SMLoc &EndLoc,
                RegKind ExpectedKind) {
    StartLoc = getParser().getTok().getLoc();

    if (getLexer().is(AsmToken::Dollar))
      getParser().Lex();

    bool IsFPR = false;
    int64_t RegNo = -1;
    if (getLexer().is(AsmToken::Integer)) {
      RegNo = getParser().getTok().getIntVal();
    } else if (getLexer().is(AsmToken::Identifier)) {
      std::string Lower = getParser().getTok().getString().lower();
      StringRef Name = Lower;
      if (StringRef Rest = Name;
          Rest.consume_front("f") && !Rest.getAsInteger(10, RegNo)) {
        IsFPR = true;
      } else if (StringRef Rest = Name;
                 Rest.consume_front("r") && !Rest.getAsInteger(10, RegNo)) {
        IsFPR = false;
      } else {
        RegNo = StringSwitch<int64_t>(Name)
                    .Case("v0", 0)
                    .Case("t0", 1)
                    .Case("t1", 2)
                    .Case("t2", 3)
                    .Case("t3", 4)
                    .Case("t4", 5)
                    .Case("t5", 6)
                    .Case("t6", 7)
                    .Case("t7", 8)
                    .Case("s0", 9)
                    .Case("s1", 10)
                    .Case("s2", 11)
                    .Case("s3", 12)
                    .Case("s4", 13)
                    .Case("s5", 14)
                    .Cases({"s6", "fp"}, 15)
                    .Case("a0", 16)
                    .Case("a1", 17)
                    .Case("a2", 18)
                    .Case("a3", 19)
                    .Case("a4", 20)
                    .Case("a5", 21)
                    .Case("t8", 22)
                    .Case("t9", 23)
                    .Case("t10", 24)
                    .Case("t11", 25)
                    .Case("ra", 26)
                    .Cases({"t12", "pv"}, 27)
                    .Case("at", 28)
                    .Case("gp", 29)
                    .Case("sp", 30)
                    .Case("zero", 31)
                    .Default(-1);
        if (RegNo < 0)
          return Error(StartLoc, "expected Alpha register");
      }
    } else {
      return Error(StartLoc, "expected Alpha register");
    }

    if (RegNo < 0 || RegNo > 31)
      return Error(StartLoc, "invalid Alpha register");
    if (ExpectedKind == RegKind::GPR && IsFPR)
      return Error(StartLoc, "expected Alpha integer register");
    if (ExpectedKind == RegKind::FPR && !IsFPR)
      return Error(StartLoc, "expected Alpha floating-point register");

    static const MCRegister GPRs[] = {
        Alpha::R0,  Alpha::R1,  Alpha::R2,  Alpha::R3,
        Alpha::R4,  Alpha::R5,  Alpha::R6,  Alpha::R7,
        Alpha::R8,  Alpha::R9,  Alpha::R10, Alpha::R11,
        Alpha::R12, Alpha::R13, Alpha::R14, Alpha::R15,
        Alpha::R16, Alpha::R17, Alpha::R18, Alpha::R19,
        Alpha::R20, Alpha::R21, Alpha::R22, Alpha::R23,
        Alpha::R24, Alpha::R25, Alpha::R26, Alpha::R27,
        Alpha::R28, Alpha::R29, Alpha::R30, Alpha::R31};
    static const MCRegister FPRs[] = {
        Alpha::F0,  Alpha::F1,  Alpha::F2,  Alpha::F3,
        Alpha::F4,  Alpha::F5,  Alpha::F6,  Alpha::F7,
        Alpha::F8,  Alpha::F9,  Alpha::F10, Alpha::F11,
        Alpha::F12, Alpha::F13, Alpha::F14, Alpha::F15,
        Alpha::F16, Alpha::F17, Alpha::F18, Alpha::F19,
        Alpha::F20, Alpha::F21, Alpha::F22, Alpha::F23,
        Alpha::F24, Alpha::F25, Alpha::F26, Alpha::F27,
        Alpha::F28, Alpha::F29, Alpha::F30, Alpha::F31};

    Reg = IsFPR ? FPRs[RegNo] : GPRs[RegNo];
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

  bool parseRetInstruction() {
    if (getLexer().is(AsmToken::EndOfStatement) ||
        getLexer().is(AsmToken::Exclaim))
      return parseEndOfInstruction();

    MCRegister Reg;
    SMLoc StartLoc;
    SMLoc EndLoc;
    if (parseReg(Reg, StartLoc, EndLoc, RegKind::GPR))
      return true;
    if (Reg != Alpha::R31)
      return Error(StartLoc, "ret destination register must be $31");
    if (parseComma())
      return true;
    if (!parseOptionalToken(AsmToken::LParen))
      return Error(getParser().getTok().getLoc(), "expected '('");
    if (parseReg(Reg, StartLoc, EndLoc, RegKind::GPR))
      return true;
    if (Reg != Alpha::R26)
      return Error(StartLoc, "ret return-address register must be $26");
    if (!parseOptionalToken(AsmToken::RParen))
      return Error(getParser().getTok().getLoc(), "expected ')'");
    if (getLexer().is(AsmToken::Comma)) {
      getParser().Lex();
      SMLoc HintLoc = getParser().getTok().getLoc();
      if (getLexer().isNot(AsmToken::Integer))
        return Error(HintLoc, "expected integer ret hint");
      int64_t Hint = getParser().getTok().getIntVal();
      getParser().Lex();
      if (Hint != 1)
        return Error(HintLoc, "ret hint must be 1");
    }
    return parseEndOfInstruction();
  }

  bool parseSingleRegInstruction(OperandVector &Operands) {
    if (parseRegisterOperand(Operands, RegKind::GPR))
      return true;
    return parseEndOfInstruction();
  }

  bool parseUnaryOperateInstruction(OperandVector &Operands) {
    if (parseRegisterOperand(Operands, RegKind::GPR) || parseComma() ||
        parseRegisterOperand(Operands, RegKind::GPR))
      return true;
    return parseEndOfInstruction();
  }

  bool parseJSRInstruction() {
    MCRegister Reg;
    SMLoc StartLoc;
    SMLoc EndLoc;
    if (parseReg(Reg, StartLoc, EndLoc, RegKind::GPR))
      return true;
    if (Reg != Alpha::R26)
      return Error(StartLoc, "jsr destination register must be $26");
    if (parseComma())
      return true;
    if (!parseOptionalToken(AsmToken::LParen))
      return Error(getParser().getTok().getLoc(), "expected '('");
    if (parseReg(Reg, StartLoc, EndLoc, RegKind::GPR))
      return true;
    if (Reg != Alpha::R27)
      return Error(StartLoc, "jsr procedure-value register must be $27");
    if (!parseOptionalToken(AsmToken::RParen))
      return Error(getParser().getTok().getLoc(), "expected ')'");
    if (getLexer().is(AsmToken::Comma)) {
      getParser().Lex();
      SMLoc HintLoc = getParser().getTok().getLoc();
      if (getLexer().isNot(AsmToken::Integer))
        return Error(HintLoc, "expected integer jsr hint");
      int64_t Hint = getParser().getTok().getIntVal();
      getParser().Lex();
      if (Hint != 0)
        return Error(HintLoc, "non-zero jsr hints are unsupported");
    }
    return parseEndOfInstruction();
  }

  bool parseOperateInstruction(OperandVector &Operands) {
    if (parseRegisterOperand(Operands, RegKind::GPR) || parseComma())
      return true;

    if (getLexer().is(AsmToken::Dollar)) {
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

  bool parseMemoryInstruction(OperandVector &Operands, bool IsFP) {
    if (parseRegisterOperand(Operands, IsFP ? RegKind::FPR : RegKind::GPR) ||
        parseComma() || parseImmediateOrExpression(Operands))
      return true;

    if (!parseOptionalToken(AsmToken::LParen))
      return Error(getParser().getTok().getLoc(), "expected '('");
    if (parseRegisterOperand(Operands, RegKind::GPR))
      return true;
    if (!parseOptionalToken(AsmToken::RParen))
      return Error(getParser().getTok().getLoc(), "expected ')'");
    return parseEndOfInstruction();
  }

  bool parsePALInstruction(OperandVector &Operands) {
    if (parseImmediateOperand(Operands))
      return true;
    return parseEndOfInstruction();
  }

  bool parseConditionalBranchInstruction(OperandVector &Operands) {
    if (parseRegisterOperand(Operands, RegKind::GPR) || parseComma() ||
        parseImmediateOrExpression(Operands, true))
      return true;
    return parseEndOfInstruction();
  }

  bool parseUnconditionalBranchInstruction(OperandVector &Operands) {
    // The canonical printer includes the fixed link register ($31 for br,
    // $26 for bsr), while the compact form historically accepted by this
    // parser omits it. Accept both spellings, but reject mismatched registers.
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
      MCRegister Expected =
          CurrentOpcode == Alpha::BR ? Alpha::R31 : Alpha::R26;
      if (Reg != Expected)
        return Error(StartLoc, CurrentOpcode == Alpha::BR
                                   ? "br link register must be $31"
                                   : "bsr link register must be $26");
      if (parseComma())
        return true;
    }
    if (parseImmediateOrExpression(Operands, true))
      return true;
    return parseEndOfInstruction();
  }
};

} // end anonymous namespace

void llvm::registerAlphaAsmParser() {
  RegisterMCAsmParser<AlphaAsmParser> X(getTheAlphaTarget());
}
