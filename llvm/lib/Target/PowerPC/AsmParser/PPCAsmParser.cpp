//===-- PPCAsmParser.cpp - Parse PowerPC asm to MCInst instructions -------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "MCTargetDesc/PPCMCAsmInfo.h"
#include "MCTargetDesc/PPCMCTargetDesc.h"
#include "MCTargetDesc/PPCTargetStreamer.h"
#include "PPCInstrInfo.h"
#include "TargetInfo/PowerPCTargetInfo.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/Twine.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/MC/MCContext.h"
#include "llvm/MC/MCExpr.h"
#include "llvm/MC/MCInst.h"
#include "llvm/MC/MCInstrInfo.h"
#include "llvm/MC/MCParser/AsmLexer.h"
#include "llvm/MC/MCParser/MCAsmParser.h"
#include "llvm/MC/MCParser/MCParsedAsmOperand.h"
#include "llvm/MC/MCParser/MCTargetAsmParser.h"
#include "llvm/MC/MCSection.h"
#include "llvm/MC/MCStreamer.h"
#include "llvm/MC/MCSubtargetInfo.h"
#include "llvm/MC/MCSymbolELF.h"
#include "llvm/MC/MCValue.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Support/Compiler.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/raw_ostream.h"

using namespace llvm;

DEFINE_PPC_REGCLASSES

// Evaluate an expression containing condition register
// or condition register field symbols.  Returns positive
// value on success, or -1 on error.
static int64_t
EvaluateCRExpr(const MCExpr *E) {
  switch (E->getKind()) {
  case MCExpr::Constant: {
    int64_t Res = cast<MCConstantExpr>(E)->getValue();
    return Res < 0 ? -1 : Res;
  }

  case MCExpr::SymbolRef: {
    const MCSymbolRefExpr *SRE = cast<MCSymbolRefExpr>(E);
    StringRef Name = SRE->getSymbol().getName();

    if (Name == "lt") return 0;
    if (Name == "gt") return 1;
    if (Name == "eq") return 2;
    if (Name == "so") return 3;
    if (Name == "un") return 3;

    if (Name == "cr0") return 0;
    if (Name == "cr1") return 1;
    if (Name == "cr2") return 2;
    if (Name == "cr3") return 3;
    if (Name == "cr4") return 4;
    if (Name == "cr5") return 5;
    if (Name == "cr6") return 6;
    if (Name == "cr7") return 7;

    return -1;
  }

  case MCExpr::Unary:
    return -1;

  case MCExpr::Binary: {
    const MCBinaryExpr *BE = cast<MCBinaryExpr>(E);
    int64_t LHSVal = EvaluateCRExpr(BE->getLHS());
    int64_t RHSVal = EvaluateCRExpr(BE->getRHS());
    int64_t Res;

    if (LHSVal < 0 || RHSVal < 0)
      return -1;

    switch (BE->getOpcode()) {
    default: return -1;
    case MCBinaryExpr::Add: Res = LHSVal + RHSVal; break;
    case MCBinaryExpr::Mul: Res = LHSVal * RHSVal; break;
    }

    return Res < 0 ? -1 : Res;
  }
  case MCExpr::Specifier:
    return -1;
  case MCExpr::Target:
    llvm_unreachable("unused by this backend");
  }

  llvm_unreachable("Invalid expression kind!");
}

static void addNegOperand(MCInst &Inst, MCOperand &Op, MCContext &Ctx);

namespace {

struct PPCOperand;

class PPCAsmParser : public MCTargetAsmParser {
  enum class PASMBranchHint { None, Minus, Plus };

  const bool IsPPC64;
  const bool IsPPCWinCOFF;
  bool PASMIsLittleEndian = true;
  PASMBranchHint CurrentPASMBranchHint = PASMBranchHint::None;
  std::string CurrentPASMBranchMnemonic;
  const MCSymbol *CurrentPCSymbol = nullptr;

  void Warning(SMLoc L, const Twine &Msg) { getParser().Warning(L, Msg); }

  bool isPPC64() const { return IsPPC64; }

  MCRegister matchRegisterName(int64_t &IntVal);

  bool parseRegister(MCRegister &Reg, SMLoc &StartLoc, SMLoc &EndLoc) override;
  ParseStatus tryParseRegister(MCRegister &Reg, SMLoc &StartLoc,
                               SMLoc &EndLoc) override;

  const MCExpr *extractSpecifier(const MCExpr *E,
                                 PPCMCExpr::Specifier &Variant);
  bool parsePrimaryExpr(const MCExpr *&Res, SMLoc &EndLoc) override;
  bool parseExpression(const MCExpr *&EVal);
  ParseStatus tryParseDataDirectiveOperand(StringRef Directive,
                                           unsigned Size) override;
  ParseStatus tryEmitDataDirectiveValue(const MCExpr *Value, unsigned Size,
                                        SMLoc Loc) override;

  bool parseOperand(OperandVector &Operands);

  bool parseDirectiveWord(unsigned Size, AsmToken ID);
  bool parseDirectiveAsciiZ();
  bool parseDirectiveUnicode(bool NullTerminate);
  bool parseDirectiveVByte(AsmToken ID);
  bool parseDirectiveLwi(SMLoc L);
  ParseStatus tryParsePASMDataRelocOperand(unsigned Size);
  bool parseDirectiveFunction(SMLoc L);
  bool parseDirectiveZnop(SMLoc L);
  bool parseDirectiveEndian(StringRef Directive, SMLoc L);
  bool parseDirectiveTC(unsigned Size, AsmToken ID);
  bool parseDirectiveMachine(SMLoc L);
  bool parseDirectiveAbiVersion(SMLoc L);
  bool parseDirectiveLocalEntry(SMLoc L);
  bool parseGNUAttribute(SMLoc L);

  bool matchAndEmitInstruction(SMLoc IDLoc, unsigned &Opcode,
                               OperandVector &Operands, MCStreamer &Out,
                               uint64_t &ErrorInfo,
                               bool MatchingInlineAsm) override;

  void processInstruction(MCInst &Inst, const OperandVector &Ops,
                          MCStreamer &Out);
  void applyPASMBranchHint(MCInst &Inst, MCStreamer &Out);

  /// @name Auto-generated Match Functions
  /// {

#define GET_ASSEMBLER_HEADER
#include "PPCGenAsmMatcher.inc"

  /// }


public:
  PPCAsmParser(const MCSubtargetInfo &STI, MCAsmParser &,
               const MCInstrInfo &MII)
      : MCTargetAsmParser(STI, MII), IsPPC64(STI.getTargetTriple().isPPC64()),
        IsPPCWinCOFF(STI.getTargetTriple().getArch() == Triple::ppcle &&
                     STI.getTargetTriple().isOSBinFormatCOFF()) {
    // Initialize the set of available features.
    setAvailableFeatures(ComputeAvailableFeatures(STI.getFeatureBits()));
  }

  bool useSingleAngleBracketShiftOperators() const override {
    return IsPPCWinCOFF;
  }

  bool usePASMAlignDirective() const override { return IsPPCWinCOFF; }

  bool parseInstruction(ParseInstructionInfo &Info, StringRef Name,
                        SMLoc NameLoc, OperandVector &Operands) override;

  bool ParseDirective(AsmToken DirectiveID) override;

  unsigned validateTargetOperandClass(const MCParsedAsmOperand &Op,
                                      unsigned Kind) override;

  const MCExpr *applySpecifier(const MCExpr *E, uint32_t,
                               MCContext &Ctx) override;
};

/// PPCOperand - Instances of this class represent a parsed PowerPC machine
/// instruction.
struct PPCOperand : public MCParsedAsmOperand {
  enum KindTy {
    Token,
    Immediate,
    ContextImmediate,
    Expression,
    TLSRegister
  } Kind;

  SMLoc StartLoc, EndLoc;
  bool IsPPC64;

  // Keep the MCContext around as the MCExprs may need manipulated during
  // the add<>Operands() calls.
  MCContext &Ctx;

  struct TokOp {
    const char *Data;
    unsigned Length;
  };

  struct ImmOp {
    int64_t Val;
    bool IsMemOpBase;
  };

  struct ExprOp {
    const MCExpr *Val;
    int64_t CRVal;     // Cached result of EvaluateCRExpr(Val)
  };

  struct TLSRegOp {
    const MCSymbolRefExpr *Sym;
  };

  union {
    struct TokOp Tok;
    struct ImmOp Imm;
    struct ExprOp Expr;
    struct TLSRegOp TLSReg;
  };

  PPCOperand(KindTy K, MCContext &Ctx) : Kind(K), Ctx(Ctx) {}

public:
  PPCOperand(const PPCOperand &o) : MCParsedAsmOperand(), Ctx(o.Ctx) {
    Kind = o.Kind;
    StartLoc = o.StartLoc;
    EndLoc = o.EndLoc;
    IsPPC64 = o.IsPPC64;
    switch (Kind) {
    case Token:
      Tok = o.Tok;
      break;
    case Immediate:
    case ContextImmediate:
      Imm = o.Imm;
      break;
    case Expression:
      Expr = o.Expr;
      break;
    case TLSRegister:
      TLSReg = o.TLSReg;
      break;
    }
  }

  // Disable use of sized deallocation due to overallocation of PPCOperand
  // objects in CreateTokenWithStringCopy.
  void operator delete(void *p) { ::operator delete(p); }

  /// getStartLoc - Get the location of the first token of this operand.
  SMLoc getStartLoc() const override { return StartLoc; }

  /// getEndLoc - Get the location of the last token of this operand.
  SMLoc getEndLoc() const override { return EndLoc; }

  /// getLocRange - Get the range between the first and last token of this
  /// operand.
  SMRange getLocRange() const { return SMRange(StartLoc, EndLoc); }

  /// isPPC64 - True if this operand is for an instruction in 64-bit mode.
  bool isPPC64() const { return IsPPC64; }

  /// isMemOpBase - True if this operand is the base of a memory operand.
  bool isMemOpBase() const { return Kind == Immediate && Imm.IsMemOpBase; }

  int64_t getImm() const {
    assert(Kind == Immediate && "Invalid access!");
    return Imm.Val;
  }
  int64_t getImmS16Context() const {
    assert((Kind == Immediate || Kind == ContextImmediate) &&
           "Invalid access!");
    if (Kind == ContextImmediate)
      return static_cast<int16_t>(Imm.Val);
    // In 32-bit mode, an unsigned spelling of a negative 32-bit value has the
    // same signed immediate interpretation. This also matches isDirectBr().
    if (!IsPPC64 && isUInt<32>(Imm.Val))
      return static_cast<int32_t>(Imm.Val);
    return Imm.Val;
  }
  int64_t getImmU16Context() const {
    assert((Kind == Immediate || Kind == ContextImmediate) &&
           "Invalid access!");
    return Imm.Val;
  }

  const MCExpr *getExpr() const {
    assert(Kind == Expression && "Invalid access!");
    return Expr.Val;
  }

  int64_t getExprCRVal() const {
    assert(Kind == Expression && "Invalid access!");
    return Expr.CRVal;
  }

  const MCExpr *getTLSReg() const {
    assert(Kind == TLSRegister && "Invalid access!");
    return TLSReg.Sym;
  }

  MCRegister getReg() const override { llvm_unreachable("Not implemented"); }

  unsigned getRegNum() const {
    assert(isRegNumber() && "Invalid access!");
    return (unsigned)Imm.Val;
  }

  unsigned getFpReg() const {
    assert(isEvenRegNumber() && "Invalid access!");
    return (unsigned)(Imm.Val >> 1);
  }

  unsigned getVSReg() const {
    assert(isVSRegNumber() && "Invalid access!");
    return (unsigned) Imm.Val;
  }

  unsigned getACCReg() const {
    assert(isACCRegNumber() && "Invalid access!");
    return (unsigned) Imm.Val;
  }

  unsigned getDMRROWReg() const {
    assert(isDMRROWRegNumber() && "Invalid access!");
    return (unsigned)Imm.Val;
  }

  unsigned getDMRROWpReg() const {
    assert(isDMRROWpRegNumber() && "Invalid access!");
    return (unsigned)Imm.Val;
  }

  unsigned getDMRReg() const {
    assert(isDMRRegNumber() && "Invalid access!");
    return (unsigned)Imm.Val;
  }

  unsigned getDMRpReg() const {
    assert(isDMRpRegNumber() && "Invalid access!");
    return (unsigned)Imm.Val;
  }

  unsigned getVSRpEvenReg() const {
    assert(isVSRpEvenRegNumber() && "Invalid access!");
    return (unsigned) Imm.Val >> 1;
  }

  unsigned getG8pReg() const {
    assert(isEvenRegNumber() && "Invalid access!");
    return (unsigned)Imm.Val;
  }

  unsigned getCCReg() const {
    assert(isCCRegNumber() && "Invalid access!");
    return (unsigned) (Kind == Immediate ? Imm.Val : Expr.CRVal);
  }

  unsigned getCRBit() const {
    assert(isCRBitNumber() && "Invalid access!");
    return (unsigned) (Kind == Immediate ? Imm.Val : Expr.CRVal);
  }

  unsigned getCRBitMask() const {
    assert(isCRBitMask() && "Invalid access!");
    return 7 - llvm::countr_zero<uint64_t>(Imm.Val);
  }

  bool isToken() const override { return Kind == Token; }
  bool isImm() const override {
    return Kind == Immediate || Kind == Expression;
  }

  template <uint64_t N> bool isUImm() const {
    return Kind == Immediate && isUInt<N>(getImm());
  }
  template <uint64_t N> bool isSImm() const {
    return Kind == Immediate && isInt<N>(getImm());
  }
  bool isU6ImmX2() const { return isUImm<6>() && (getImm() & 1) == 0; }
  bool isU7ImmX4() const { return isUImm<7>() && (getImm() & 3) == 0; }
  bool isU8ImmX8() const { return isUImm<8>() && (getImm() & 7) == 0; }

  bool isU16Imm() const { return isExtImm<16>(/*Signed*/ false, 1); }
  bool isS16Imm() const { return isExtImm<16>(/*Signed*/ true, 1); }
  bool isS16ImmX4() const { return isExtImm<16>(/*Signed*/ true, 4); }
  bool isS16ImmX16() const { return isExtImm<16>(/*Signed*/ true, 16); }
  bool isS17Imm() const { return isExtImm<17>(/*Signed*/ true, 1); }
  bool isS32Imm() const {
    // TODO: Is ContextImmediate needed?
    return Kind == Expression || isSImm<32>();
  }
  bool isS34Imm() const {
    // Once the PC-Rel ABI is finalized, evaluate whether a 34-bit
    // ContextImmediate is needed.
    return Kind == Expression || isSImm<34>();
  }
  bool isS34ImmX16() const {
    return Kind == Expression || (isSImm<34>() && (getImm() & 15) == 0);
  }

  bool isHashImmX8() const {
    // The Hash Imm form is used for instructions that check or store a hash.
    // These instructions have a small immediate range that spans between
    // -8 and -512.
    return (Kind == Immediate && getImm() <= -8 && getImm() >= -512 &&
            (getImm() & 7) == 0);
  }

  bool isTLSReg() const { return Kind == TLSRegister; }
  bool isDirectBr() const {
    if (Kind == Expression)
      return true;
    if (Kind != Immediate)
      return false;
    // Operand must be 64-bit aligned, signed 27-bit immediate.
    if ((getImm() & 3) != 0)
      return false;
    if (isInt<26>(getImm()))
      return true;
    if (!IsPPC64) {
      // In 32-bit mode, large 32-bit quantities wrap around.
      if (isUInt<32>(getImm()) && isInt<26>(static_cast<int32_t>(getImm())))
        return true;
    }
    return false;
  }
  bool isCondBr() const { return Kind == Expression ||
                                 (Kind == Immediate && isInt<16>(getImm()) &&
                                  (getImm() & 3) == 0); }
  bool isImmZero() const { return Kind == Immediate && getImm() == 0; }
  bool isRegNumber() const { return Kind == Immediate && isUInt<5>(getImm()); }
  bool isACCRegNumber() const {
    return Kind == Immediate && isUInt<3>(getImm());
  }
  bool isDMRROWRegNumber() const {
    return Kind == Immediate && isUInt<6>(getImm());
  }
  bool isDMRROWpRegNumber() const {
    return Kind == Immediate && isUInt<5>(getImm());
  }
  bool isDMRRegNumber() const {
    return Kind == Immediate && isUInt<3>(getImm());
  }
  bool isDMRpRegNumber() const {
    return Kind == Immediate && isUInt<2>(getImm());
  }
  bool isVSRpEvenRegNumber() const {
    return Kind == Immediate && isUInt<6>(getImm()) && ((getImm() & 1) == 0);
  }
  bool isVSRegNumber() const {
    return Kind == Immediate && isUInt<6>(getImm());
  }
  bool isCCRegNumber() const { return (Kind == Expression
                                       && isUInt<3>(getExprCRVal())) ||
                                      (Kind == Immediate
                                       && isUInt<3>(getImm())); }
  bool isCRBitNumber() const { return (Kind == Expression
                                       && isUInt<5>(getExprCRVal())) ||
                                      (Kind == Immediate
                                       && isUInt<5>(getImm())); }

  bool isEvenRegNumber() const { return isRegNumber() && (getImm() & 1) == 0; }

  bool isCRBitMask() const {
    return Kind == Immediate && isUInt<8>(getImm()) &&
           llvm::has_single_bit<uint32_t>(getImm());
  }
  bool isATBitsAsHint() const { return false; }
  bool isMem() const override { return false; }
  bool isReg() const override { return false; }

  void addRegOperands(MCInst &Inst, unsigned N) const {
    llvm_unreachable("addRegOperands");
  }

  void addRegGPRCOperands(MCInst &Inst, unsigned N) const {
    assert(N == 1 && "Invalid number of operands!");
    Inst.addOperand(MCOperand::createReg(RRegs[getRegNum()]));
  }

  void addRegGPRC_NOR0Operands(MCInst &Inst, unsigned N) const {
    assert(N == 1 && "Invalid number of operands!");
    Inst.addOperand(MCOperand::createReg(RRegsNoR0[getRegNum()]));
  }

  void addRegG8RCOperands(MCInst &Inst, unsigned N) const {
    assert(N == 1 && "Invalid number of operands!");
    Inst.addOperand(MCOperand::createReg(XRegs[getRegNum()]));
  }

  void addRegG8RC_NOX0Operands(MCInst &Inst, unsigned N) const {
    assert(N == 1 && "Invalid number of operands!");
    Inst.addOperand(MCOperand::createReg(XRegsNoX0[getRegNum()]));
  }

  void addRegG8pRCOperands(MCInst &Inst, unsigned N) const {
    assert(N == 1 && "Invalid number of operands!");
    Inst.addOperand(MCOperand::createReg(XRegs[getG8pReg()]));
  }

  void addRegGxRCOperands(MCInst &Inst, unsigned N) const {
    if (isPPC64())
      addRegG8RCOperands(Inst, N);
    else
      addRegGPRCOperands(Inst, N);
  }

  void addRegGxRCNoR0Operands(MCInst &Inst, unsigned N) const {
    if (isPPC64())
      addRegG8RC_NOX0Operands(Inst, N);
    else
      addRegGPRC_NOR0Operands(Inst, N);
  }

  void addRegF4RCOperands(MCInst &Inst, unsigned N) const {
    assert(N == 1 && "Invalid number of operands!");
    Inst.addOperand(MCOperand::createReg(FRegs[getRegNum()]));
  }

  void addRegF8RCOperands(MCInst &Inst, unsigned N) const {
    assert(N == 1 && "Invalid number of operands!");
    Inst.addOperand(MCOperand::createReg(FRegs[getRegNum()]));
  }

  void addRegFpRCOperands(MCInst &Inst, unsigned N) const {
    assert(N == 1 && "Invalid number of operands!");
    Inst.addOperand(MCOperand::createReg(FpRegs[getFpReg()]));
  }

  void addRegVFRCOperands(MCInst &Inst, unsigned N) const {
    assert(N == 1 && "Invalid number of operands!");
    Inst.addOperand(MCOperand::createReg(VFRegs[getRegNum()]));
  }

  void addRegVRRCOperands(MCInst &Inst, unsigned N) const {
    assert(N == 1 && "Invalid number of operands!");
    Inst.addOperand(MCOperand::createReg(VRegs[getRegNum()]));
  }

  void addRegVSRCOperands(MCInst &Inst, unsigned N) const {
    assert(N == 1 && "Invalid number of operands!");
    Inst.addOperand(MCOperand::createReg(VSRegs[getVSReg()]));
  }

  void addRegVSFRCOperands(MCInst &Inst, unsigned N) const {
    assert(N == 1 && "Invalid number of operands!");
    Inst.addOperand(MCOperand::createReg(VSFRegs[getVSReg()]));
  }

  void addRegVSSRCOperands(MCInst &Inst, unsigned N) const {
    assert(N == 1 && "Invalid number of operands!");
    Inst.addOperand(MCOperand::createReg(VSSRegs[getVSReg()]));
  }

  void addRegSPE4RCOperands(MCInst &Inst, unsigned N) const {
    assert(N == 1 && "Invalid number of operands!");
    Inst.addOperand(MCOperand::createReg(RRegs[getRegNum()]));
  }

  void addRegSPERCOperands(MCInst &Inst, unsigned N) const {
    assert(N == 1 && "Invalid number of operands!");
    Inst.addOperand(MCOperand::createReg(SPERegs[getRegNum()]));
  }

  void addRegACCRCOperands(MCInst &Inst, unsigned N) const {
    assert(N == 1 && "Invalid number of operands!");
    Inst.addOperand(MCOperand::createReg(ACCRegs[getACCReg()]));
  }

  void addRegDMRROWRCOperands(MCInst &Inst, unsigned N) const {
    assert(N == 1 && "Invalid number of operands!");
    Inst.addOperand(MCOperand::createReg(DMRROWRegs[getDMRROWReg()]));
  }

  void addRegDMRROWpRCOperands(MCInst &Inst, unsigned N) const {
    assert(N == 1 && "Invalid number of operands!");
    Inst.addOperand(MCOperand::createReg(DMRROWpRegs[getDMRROWpReg()]));
  }

  void addRegDMRRCOperands(MCInst &Inst, unsigned N) const {
    assert(N == 1 && "Invalid number of operands!");
    Inst.addOperand(MCOperand::createReg(DMRRegs[getDMRReg()]));
  }

  void addRegDMRpRCOperands(MCInst &Inst, unsigned N) const {
    assert(N == 1 && "Invalid number of operands!");
    Inst.addOperand(MCOperand::createReg(DMRpRegs[getDMRpReg()]));
  }

  void addRegWACCRCOperands(MCInst &Inst, unsigned N) const {
    assert(N == 1 && "Invalid number of operands!");
    Inst.addOperand(MCOperand::createReg(WACCRegs[getACCReg()]));
  }

  void addRegWACC_HIRCOperands(MCInst &Inst, unsigned N) const {
    assert(N == 1 && "Invalid number of operands!");
    Inst.addOperand(MCOperand::createReg(WACC_HIRegs[getACCReg()]));
  }

  void addRegVSRpRCOperands(MCInst &Inst, unsigned N) const {
    assert(N == 1 && "Invalid number of operands!");
    Inst.addOperand(MCOperand::createReg(VSRpRegs[getVSRpEvenReg()]));
  }

  void addRegVSRpEvenRCOperands(MCInst &Inst, unsigned N) const {
    assert(N == 1 && "Invalid number of operands!");
    Inst.addOperand(MCOperand::createReg(VSRpRegs[getVSRpEvenReg()]));
  }

  void addRegCRBITRCOperands(MCInst &Inst, unsigned N) const {
    assert(N == 1 && "Invalid number of operands!");
    Inst.addOperand(MCOperand::createReg(CRBITRegs[getCRBit()]));
  }

  void addRegCRRCOperands(MCInst &Inst, unsigned N) const {
    assert(N == 1 && "Invalid number of operands!");
    Inst.addOperand(MCOperand::createReg(CRRegs[getCCReg()]));
  }

  void addCRBitMaskOperands(MCInst &Inst, unsigned N) const {
    assert(N == 1 && "Invalid number of operands!");
    Inst.addOperand(MCOperand::createReg(CRRegs[getCRBitMask()]));
  }

  void addImmOperands(MCInst &Inst, unsigned N) const {
    assert(N == 1 && "Invalid number of operands!");
    if (Kind == Immediate)
      Inst.addOperand(MCOperand::createImm(getImm()));
    else
      Inst.addOperand(MCOperand::createExpr(getExpr()));
  }

  void addS16ImmOperands(MCInst &Inst, unsigned N) const {
    assert(N == 1 && "Invalid number of operands!");
    switch (Kind) {
      case Immediate:
        Inst.addOperand(MCOperand::createImm(getImm()));
        break;
      case ContextImmediate:
        Inst.addOperand(MCOperand::createImm(getImmS16Context()));
        break;
      default:
        Inst.addOperand(MCOperand::createExpr(getExpr()));
        break;
    }
  }

  void addU16ImmOperands(MCInst &Inst, unsigned N) const {
    assert(N == 1 && "Invalid number of operands!");
    switch (Kind) {
      case Immediate:
        Inst.addOperand(MCOperand::createImm(getImm()));
        break;
      case ContextImmediate:
        Inst.addOperand(MCOperand::createImm(getImmU16Context()));
        break;
      default:
        Inst.addOperand(MCOperand::createExpr(getExpr()));
        break;
    }
  }

  void addNegImmOperands(MCInst &Inst, unsigned N) const {
    assert(N == 1 && "Invalid number of operands!");

    if (Kind == Immediate) {
      Inst.addOperand(MCOperand::createImm(-getImm()));
      return;
    }

    // Create an MCOperand using the static helper function.
    MCOperand Op = MCOperand::createExpr(getExpr());
    addNegOperand(Inst, Op, Ctx);
  }

  void addBranchTargetOperands(MCInst &Inst, unsigned N) const {
    assert(N == 1 && "Invalid number of operands!");
    if (Kind == Immediate)
      Inst.addOperand(MCOperand::createImm(getImm() / 4));
    else
      Inst.addOperand(MCOperand::createExpr(getExpr()));
  }

  void addTLSRegOperands(MCInst &Inst, unsigned N) const {
    assert(N == 1 && "Invalid number of operands!");
    Inst.addOperand(MCOperand::createExpr(getTLSReg()));
  }

  StringRef getToken() const {
    assert(Kind == Token && "Invalid access!");
    return StringRef(Tok.Data, Tok.Length);
  }

  void print(raw_ostream &OS, const MCAsmInfo &MAI) const override;

  static std::unique_ptr<PPCOperand>
  CreateToken(StringRef Str, SMLoc S, bool IsPPC64, MCContext &Ctx) {
    auto Op = std::make_unique<PPCOperand>(Token, Ctx);
    Op->Tok.Data = Str.data();
    Op->Tok.Length = Str.size();
    Op->StartLoc = S;
    Op->EndLoc = S;
    Op->IsPPC64 = IsPPC64;
    return Op;
  }

  static std::unique_ptr<PPCOperand>
  CreateTokenWithStringCopy(StringRef Str, SMLoc S, bool IsPPC64,
                            MCContext &Ctx) {
    // Allocate extra memory for the string and copy it.
    // FIXME: This is incorrect, Operands are owned by unique_ptr with a default
    // deleter which will destroy them by simply using "delete", not correctly
    // calling operator delete on this extra memory after calling the dtor
    // explicitly.
    void *Mem = ::operator new(sizeof(PPCOperand) + Str.size());
    std::unique_ptr<PPCOperand> Op(new (Mem) PPCOperand(Token, Ctx));
    Op->Tok.Data = reinterpret_cast<const char *>(Op.get() + 1);
    Op->Tok.Length = Str.size();
    std::memcpy(const_cast<char *>(Op->Tok.Data), Str.data(), Str.size());
    Op->StartLoc = S;
    Op->EndLoc = S;
    Op->IsPPC64 = IsPPC64;
    return Op;
  }

  static std::unique_ptr<PPCOperand> CreateImm(int64_t Val, SMLoc S, SMLoc E,
                                               bool IsPPC64, MCContext &Ctx,
                                               bool IsMemOpBase = false) {
    auto Op = std::make_unique<PPCOperand>(Immediate, Ctx);
    Op->Imm.Val = Val;
    Op->Imm.IsMemOpBase = IsMemOpBase;
    Op->StartLoc = S;
    Op->EndLoc = E;
    Op->IsPPC64 = IsPPC64;
    return Op;
  }

  static std::unique_ptr<PPCOperand> CreateExpr(const MCExpr *Val, SMLoc S,
                                                SMLoc E, bool IsPPC64,
                                                MCContext &Ctx) {
    auto Op = std::make_unique<PPCOperand>(Expression, Ctx);
    Op->Expr.Val = Val;
    Op->Expr.CRVal = EvaluateCRExpr(Val);
    Op->StartLoc = S;
    Op->EndLoc = E;
    Op->IsPPC64 = IsPPC64;
    return Op;
  }

  static std::unique_ptr<PPCOperand> CreateTLSReg(const MCSymbolRefExpr *Sym,
                                                  SMLoc S, SMLoc E,
                                                  bool IsPPC64,
                                                  MCContext &Ctx) {
    auto Op = std::make_unique<PPCOperand>(TLSRegister, Ctx);
    Op->TLSReg.Sym = Sym;
    Op->StartLoc = S;
    Op->EndLoc = E;
    Op->IsPPC64 = IsPPC64;
    return Op;
  }

  static std::unique_ptr<PPCOperand>
  CreateContextImm(int64_t Val, SMLoc S, SMLoc E, bool IsPPC64,
                   MCContext &Ctx) {
    auto Op = std::make_unique<PPCOperand>(ContextImmediate, Ctx);
    Op->Imm.Val = Val;
    Op->StartLoc = S;
    Op->EndLoc = E;
    Op->IsPPC64 = IsPPC64;
    return Op;
  }

  static std::unique_ptr<PPCOperand>
  CreateFromMCExpr(const MCExpr *Val, SMLoc S, SMLoc E, bool IsPPC64,
                   MCContext &Ctx) {
    if (const MCConstantExpr *CE = dyn_cast<MCConstantExpr>(Val))
      return CreateImm(CE->getValue(), S, E, IsPPC64, Ctx);

    if (const MCSymbolRefExpr *SRE = dyn_cast<MCSymbolRefExpr>(Val))
      if (getSpecifier(SRE) == PPC::S_TLS ||
          getSpecifier(SRE) == PPC::S_TLS_PCREL)
        return CreateTLSReg(SRE, S, E, IsPPC64, Ctx);

    if (const auto *SE = dyn_cast<MCSpecifierExpr>(Val)) {
      int64_t Res;
      if (PPC::evaluateAsConstant(*SE, Res))
        return CreateContextImm(Res, S, E, IsPPC64, Ctx);
    }

    return CreateExpr(Val, S, E, IsPPC64, Ctx);
  }

private:
  template <unsigned Width>
  bool isExtImm(bool Signed, unsigned Multiple) const {
    switch (Kind) {
    default:
      return false;
    case Expression:
      return true;
    case Immediate:
    case ContextImmediate:
      if (Signed)
        return isInt<Width>(getImmS16Context()) &&
               (getImmS16Context() & (Multiple - 1)) == 0;
      else
        return isUInt<Width>(getImmU16Context()) &&
               (getImmU16Context() & (Multiple - 1)) == 0;
    }
  }
};

} // end anonymous namespace.

void PPCOperand::print(raw_ostream &OS, const MCAsmInfo &MAI) const {
  switch (Kind) {
  case Token:
    OS << "'" << getToken() << "'";
    break;
  case Immediate:
  case ContextImmediate:
    OS << getImm();
    break;
  case Expression:
    MAI.printExpr(OS, *getExpr());
    break;
  case TLSRegister:
    MAI.printExpr(OS, *getTLSReg());
    break;
  }
}

static void
addNegOperand(MCInst &Inst, MCOperand &Op, MCContext &Ctx) {
  if (Op.isImm()) {
    Inst.addOperand(MCOperand::createImm(-Op.getImm()));
    return;
  }
  const MCExpr *Expr = Op.getExpr();
  if (const MCUnaryExpr *UnExpr = dyn_cast<MCUnaryExpr>(Expr)) {
    // For unary-minus expression (i.e. -E), the inner sub-expression E
    // is added, effectively cancelling the double negation.
    if (UnExpr->getOpcode() == MCUnaryExpr::Minus) {
      Inst.addOperand(MCOperand::createExpr(UnExpr->getSubExpr()));
      return;
    }
  } else if (const MCBinaryExpr *BinExpr = dyn_cast<MCBinaryExpr>(Expr)) {
    // For binary-subtraction expression (i.e. LHS-RHS), the operands
    // are swapped to produce RHS-LHS.
    if (BinExpr->getOpcode() == MCBinaryExpr::Sub) {
      const MCExpr *NE = MCBinaryExpr::createSub(BinExpr->getRHS(),
                                                 BinExpr->getLHS(), Ctx);
      Inst.addOperand(MCOperand::createExpr(NE));
      return;
    }
  }
  Inst.addOperand(MCOperand::createExpr(MCUnaryExpr::createMinus(Expr, Ctx)));
}

static bool isPASMBackwardBranch(const MCInst &Inst, MCStreamer &Out,
                                 const MCSymbol *CurrentPCSymbol) {
  if (Inst.getNumOperands()) {
    const MCOperand &Target = Inst.getOperand(Inst.getNumOperands() - 1);
    if (Target.isImm() && Target.getImm() < 0)
      return true;
  }

  for (const MCOperand &Op : llvm::reverse(Inst)) {
    if (!Op.isExpr())
      continue;

    MCValue Value;
    if (!Op.getExpr()->evaluateAsRelocatable(Value, nullptr))
      return false;
    if (Value.isAbsolute())
      return Value.getConstant() < 0;
    if (!Value.getAddSym())
      return false;
    const MCSymbol &Symbol = *Value.getAddSym();
    if (&Symbol == CurrentPCSymbol)
      return Value.getConstant() < 0;
    MCSection *Section = Out.getCurrentSectionOnly();
    return Symbol.isInSection() && Section && &Symbol.getSection() == Section;
  }
  return false;
}

void PPCAsmParser::applyPASMBranchHint(MCInst &Inst, MCStreamer &Out) {
  if (!IsPPCWinCOFF || CurrentPASMBranchHint == PASMBranchHint::None)
    return;

  bool HintIsPlus = CurrentPASMBranchHint == PASMBranchHint::Plus;
  bool IsBackward = isPASMBackwardBranch(Inst, Out, CurrentPCSymbol);
  bool Toggle = HintIsPlus ^ IsBackward;
  StringRef Mnemonic = CurrentPASMBranchMnemonic;

  auto notifyBranchHint = [&](const MCInst &I) {
    switch (I.getOpcode()) {
    case PPC::PASM_BC:
    case PPC::PASM_BCA:
    case PPC::PASM_BCL:
    case PPC::PASM_BCLA:
      if (I.getNumOperands() >= 3 && I.getOperand(2).isExpr())
        if (auto *TS =
                static_cast<PPCTargetStreamer *>(Out.getTargetStreamer()))
          TS->setPendingPASMBranchHint(HintIsPlus);
      break;
    default:
      break;
    }
  };

  // The 601-era BO hint used by PASM is the low BO bit. Its interpretation is
  // reversed for backward branches, so '+' and '-' cannot be represented by
  // LLVM's direction-independent extended branch aliases.
  StringRef Suffix = Mnemonic;
  unsigned BaseBO;
  if (Suffix.consume_front("bdnz"))
    BaseBO = 16;
  else if (Suffix.consume_front("bdz"))
    BaseBO = 18;
  else
    BaseBO = 0;

  unsigned GenericOpcode = 0;
  bool IsRegisterBranch = false;
  if (BaseBO) {
    if (Suffix.empty())
      GenericOpcode = PPC::PASM_BC;
    else if (Suffix == "a")
      GenericOpcode = PPC::PASM_BCA;
    else if (Suffix == "l")
      GenericOpcode = PPC::PASM_BCL;
    else if (Suffix == "la")
      GenericOpcode = PPC::PASM_BCLA;
    else if (Suffix == "lr") {
      GenericOpcode = PPC::PASM_BCLR;
      IsRegisterBranch = true;
    } else if (Suffix == "lrl") {
      GenericOpcode = PPC::PASM_BCLRL;
      IsRegisterBranch = true;
    }
  }

  if (GenericOpcode) {
    MCInst TmpInst;
    TmpInst.setOpcode(GenericOpcode);
    TmpInst.addOperand(MCOperand::createImm(BaseBO | Toggle));
    TmpInst.addOperand(MCOperand::createReg(CRBITRegs[0]));
    if (IsRegisterBranch)
      TmpInst.addOperand(MCOperand::createImm(0));
    else
      TmpInst.addOperand(Inst.getOperand(0));
    Inst = TmpInst;
    notifyBranchHint(Inst);
    return;
  }

  switch (Inst.getOpcode()) {
  case PPC::BCC:
    GenericOpcode = PPC::PASM_BC;
    break;
  case PPC::BCCA:
    GenericOpcode = PPC::PASM_BCA;
    break;
  case PPC::BCCL:
    GenericOpcode = PPC::PASM_BCL;
    break;
  case PPC::BCCLA:
    GenericOpcode = PPC::PASM_BCLA;
    break;
  case PPC::BCCLR:
    GenericOpcode = PPC::PASM_BCLR;
    IsRegisterBranch = true;
    break;
  case PPC::BCCLRL:
    GenericOpcode = PPC::PASM_BCLRL;
    IsRegisterBranch = true;
    break;
  case PPC::BCCCTR:
    GenericOpcode = PPC::PASM_BCCTR;
    IsRegisterBranch = true;
    break;
  case PPC::BCCCTRL:
    GenericOpcode = PPC::PASM_BCCTRL;
    IsRegisterBranch = true;
    break;
  default:
    break;
  }

  if (GenericOpcode) {
    int64_t Predicate = Inst.getOperand(0).getImm();
    unsigned CRField = 0;
    while (CRField != 8 && CRRegs[CRField] != Inst.getOperand(1).getReg())
      ++CRField;
    assert(CRField != 8 && "expected a condition register field");

    unsigned BO = (Predicate & 31) & ~3U;
    unsigned BI = CRField * 4 + (Predicate >> 5);
    MCInst TmpInst;
    TmpInst.setOpcode(GenericOpcode);
    TmpInst.addOperand(MCOperand::createImm(BO | Toggle));
    TmpInst.addOperand(MCOperand::createReg(CRBITRegs[BI]));
    if (IsRegisterBranch)
      TmpInst.addOperand(MCOperand::createImm(0));
    else
      TmpInst.addOperand(Inst.getOperand(2));
    Inst = TmpInst;
    notifyBranchHint(Inst);
    return;
  }

  bool IsAtForm = false;
  switch (Inst.getOpcode()) {
  case PPC::gBC:
    GenericOpcode = PPC::PASM_BC;
    break;
  case PPC::gBCA:
    GenericOpcode = PPC::PASM_BCA;
    break;
  case PPC::gBCL:
    GenericOpcode = PPC::PASM_BCL;
    break;
  case PPC::gBCLA:
    GenericOpcode = PPC::PASM_BCLA;
    break;
  case PPC::gBCLR:
    GenericOpcode = PPC::PASM_BCLR;
    break;
  case PPC::gBCLRL:
    GenericOpcode = PPC::PASM_BCLRL;
    break;
  case PPC::gBCCTR:
    GenericOpcode = PPC::PASM_BCCTR;
    break;
  case PPC::gBCCTRL:
    GenericOpcode = PPC::PASM_BCCTRL;
    break;
  case PPC::gBCat:
    GenericOpcode = PPC::PASM_BC;
    IsAtForm = true;
    break;
  case PPC::gBCAat:
    GenericOpcode = PPC::PASM_BCA;
    IsAtForm = true;
    break;
  case PPC::gBCLat:
    GenericOpcode = PPC::PASM_BCL;
    IsAtForm = true;
    break;
  case PPC::gBCLAat:
    GenericOpcode = PPC::PASM_BCLA;
    IsAtForm = true;
    break;
  default:
    return;
  }
  unsigned RawBO = Inst.getOperand(0).getImm();
  // No-CTR-decrement forms (BO bit 2 = 0x04 set, e.g. bt/bf) encode ISA 2.00
  // 'at' hints in the low two bits; clear both before applying the 601 y bit.
  // CTR-decrement forms (BO bit 2 clear, e.g. bdnzt/bdzt) use bit 1 to select
  // dz vs dnz, so clear only bit 0.
  BaseBO = (RawBO & 4) ? (RawBO & ~3U) : (RawBO & ~1U);
  if (IsAtForm) {
    MCInst TmpInst;
    TmpInst.setOpcode(GenericOpcode);
    TmpInst.addOperand(MCOperand::createImm(BaseBO | Toggle));
    TmpInst.addOperand(Inst.getOperand(2));
    TmpInst.addOperand(Inst.getOperand(3));
    Inst = TmpInst;
  } else {
    Inst.setOpcode(GenericOpcode);
    Inst.getOperand(0).setImm(BaseBO | Toggle);
  }
  notifyBranchHint(Inst);
}

void PPCAsmParser::processInstruction(MCInst &Inst,
                                      const OperandVector &Operands,
                                      MCStreamer &Out) {
  int Opcode = Inst.getOpcode();
  switch (Opcode) {
  case PPC::DCBTx:
  case PPC::DCBTT:
  case PPC::DCBTSTx:
  case PPC::DCBTSTT: {
    MCInst TmpInst;
    TmpInst.setOpcode((Opcode == PPC::DCBTx || Opcode == PPC::DCBTT) ?
                      PPC::DCBT : PPC::DCBTST);
    TmpInst.addOperand(MCOperand::createImm(
      (Opcode == PPC::DCBTx || Opcode == PPC::DCBTSTx) ? 0 : 16));
    TmpInst.addOperand(Inst.getOperand(0));
    TmpInst.addOperand(Inst.getOperand(1));
    Inst = TmpInst;
    break;
  }
  case PPC::DCBTCT:
  case PPC::DCBTDS: {
    MCInst TmpInst;
    TmpInst.setOpcode(PPC::DCBT);
    TmpInst.addOperand(Inst.getOperand(2));
    TmpInst.addOperand(Inst.getOperand(0));
    TmpInst.addOperand(Inst.getOperand(1));
    Inst = TmpInst;
    break;
  }
  case PPC::DCBTSTCT:
  case PPC::DCBTSTDS: {
    MCInst TmpInst;
    TmpInst.setOpcode(PPC::DCBTST);
    TmpInst.addOperand(Inst.getOperand(2));
    TmpInst.addOperand(Inst.getOperand(0));
    TmpInst.addOperand(Inst.getOperand(1));
    Inst = TmpInst;
    break;
  }
  case PPC::DCBFx:
  case PPC::DCBFL:
  case PPC::DCBFLP:
  case PPC::DCBFPS:
  case PPC::DCBSTPS: {
    int L = 0;
    if (Opcode == PPC::DCBFL)
      L = 1;
    else if (Opcode == PPC::DCBFLP)
      L = 3;
    else if (Opcode == PPC::DCBFPS)
      L = 4;
    else if (Opcode == PPC::DCBSTPS)
      L = 6;

    MCInst TmpInst;
    TmpInst.setOpcode(PPC::DCBF);
    TmpInst.addOperand(MCOperand::createImm(L));
    TmpInst.addOperand(Inst.getOperand(0));
    TmpInst.addOperand(Inst.getOperand(1));
    Inst = TmpInst;
    break;
  }
  case PPC::LAx: {
    MCInst TmpInst;
    TmpInst.setOpcode(PPC::LA);
    TmpInst.addOperand(Inst.getOperand(0));
    TmpInst.addOperand(Inst.getOperand(2));
    TmpInst.addOperand(Inst.getOperand(1));
    Inst = TmpInst;
    break;
  }
  case PPC::PLA8:
  case PPC::PLA: {
    MCInst TmpInst;
    TmpInst.setOpcode(Opcode == PPC::PLA ? PPC::PADDI : PPC::PADDI8);
    TmpInst.addOperand(Inst.getOperand(0));
    TmpInst.addOperand(Inst.getOperand(1));
    TmpInst.addOperand(Inst.getOperand(2));
    Inst = TmpInst;
    break;
  }
  case PPC::PLA8pc:
  case PPC::PLApc: {
    MCInst TmpInst;
    TmpInst.setOpcode(Opcode == PPC::PLApc ? PPC::PADDIpc : PPC::PADDI8pc);
    TmpInst.addOperand(Inst.getOperand(0));
    TmpInst.addOperand(MCOperand::createImm(0));
    TmpInst.addOperand(Inst.getOperand(1));
    Inst = TmpInst;
    break;
  }
  case PPC::SUBI: {
    MCInst TmpInst;
    TmpInst.setOpcode(PPC::ADDI);
    TmpInst.addOperand(Inst.getOperand(0));
    TmpInst.addOperand(Inst.getOperand(1));
    addNegOperand(TmpInst, Inst.getOperand(2), getContext());
    Inst = TmpInst;
    break;
  }
  case PPC::PSUBI: {
    MCInst TmpInst;
    TmpInst.setOpcode(PPC::PADDI);
    TmpInst.addOperand(Inst.getOperand(0));
    TmpInst.addOperand(Inst.getOperand(1));
    addNegOperand(TmpInst, Inst.getOperand(2), getContext());
    Inst = TmpInst;
    break;
  }
  case PPC::SUBIS: {
    MCInst TmpInst;
    TmpInst.setOpcode(PPC::ADDIS);
    TmpInst.addOperand(Inst.getOperand(0));
    TmpInst.addOperand(Inst.getOperand(1));
    addNegOperand(TmpInst, Inst.getOperand(2), getContext());
    Inst = TmpInst;
    break;
  }
  case PPC::SUBIC: {
    MCInst TmpInst;
    TmpInst.setOpcode(PPC::ADDIC);
    TmpInst.addOperand(Inst.getOperand(0));
    TmpInst.addOperand(Inst.getOperand(1));
    addNegOperand(TmpInst, Inst.getOperand(2), getContext());
    Inst = TmpInst;
    break;
  }
  case PPC::SUBIC_rec: {
    MCInst TmpInst;
    TmpInst.setOpcode(PPC::ADDIC_rec);
    TmpInst.addOperand(Inst.getOperand(0));
    TmpInst.addOperand(Inst.getOperand(1));
    addNegOperand(TmpInst, Inst.getOperand(2), getContext());
    Inst = TmpInst;
    break;
  }
  case PPC::EXTLWI:
  case PPC::EXTLWI_rec: {
    MCInst TmpInst;
    int64_t N = Inst.getOperand(2).getImm();
    int64_t B = Inst.getOperand(3).getImm();
    TmpInst.setOpcode(Opcode == PPC::EXTLWI ? PPC::RLWINM : PPC::RLWINM_rec);
    TmpInst.addOperand(Inst.getOperand(0));
    TmpInst.addOperand(Inst.getOperand(1));
    TmpInst.addOperand(MCOperand::createImm(B));
    TmpInst.addOperand(MCOperand::createImm(0));
    TmpInst.addOperand(MCOperand::createImm(N - 1));
    Inst = TmpInst;
    break;
  }
  case PPC::EXTRWI:
  case PPC::EXTRWI_rec: {
    MCInst TmpInst;
    int64_t N = Inst.getOperand(2).getImm();
    int64_t B = Inst.getOperand(3).getImm();
    TmpInst.setOpcode(Opcode == PPC::EXTRWI ? PPC::RLWINM : PPC::RLWINM_rec);
    TmpInst.addOperand(Inst.getOperand(0));
    TmpInst.addOperand(Inst.getOperand(1));
    TmpInst.addOperand(MCOperand::createImm(B + N));
    TmpInst.addOperand(MCOperand::createImm(32 - N));
    TmpInst.addOperand(MCOperand::createImm(31));
    Inst = TmpInst;
    break;
  }
  case PPC::INSLWI:
  case PPC::INSLWI_rec: {
    MCInst TmpInst;
    int64_t N = Inst.getOperand(2).getImm();
    int64_t B = Inst.getOperand(3).getImm();
    TmpInst.setOpcode(Opcode == PPC::INSLWI ? PPC::RLWIMI : PPC::RLWIMI_rec);
    TmpInst.addOperand(Inst.getOperand(0));
    TmpInst.addOperand(Inst.getOperand(0));
    TmpInst.addOperand(Inst.getOperand(1));
    TmpInst.addOperand(MCOperand::createImm(32 - B));
    TmpInst.addOperand(MCOperand::createImm(B));
    TmpInst.addOperand(MCOperand::createImm((B + N) - 1));
    Inst = TmpInst;
    break;
  }
  case PPC::INSRWI:
  case PPC::INSRWI_rec: {
    MCInst TmpInst;
    int64_t N = Inst.getOperand(2).getImm();
    int64_t B = Inst.getOperand(3).getImm();
    TmpInst.setOpcode(Opcode == PPC::INSRWI ? PPC::RLWIMI : PPC::RLWIMI_rec);
    TmpInst.addOperand(Inst.getOperand(0));
    TmpInst.addOperand(Inst.getOperand(0));
    TmpInst.addOperand(Inst.getOperand(1));
    TmpInst.addOperand(MCOperand::createImm(32 - (B + N)));
    TmpInst.addOperand(MCOperand::createImm(B));
    TmpInst.addOperand(MCOperand::createImm((B + N) - 1));
    Inst = TmpInst;
    break;
  }
  case PPC::ROTRWI:
  case PPC::ROTRWI_rec: {
    MCInst TmpInst;
    int64_t N = Inst.getOperand(2).getImm();
    TmpInst.setOpcode(Opcode == PPC::ROTRWI ? PPC::RLWINM : PPC::RLWINM_rec);
    TmpInst.addOperand(Inst.getOperand(0));
    TmpInst.addOperand(Inst.getOperand(1));
    TmpInst.addOperand(MCOperand::createImm(32 - N));
    TmpInst.addOperand(MCOperand::createImm(0));
    TmpInst.addOperand(MCOperand::createImm(31));
    Inst = TmpInst;
    break;
  }
  case PPC::SLWI:
  case PPC::SLWI_rec: {
    MCInst TmpInst;
    int64_t N = Inst.getOperand(2).getImm();
    TmpInst.setOpcode(Opcode == PPC::SLWI ? PPC::RLWINM : PPC::RLWINM_rec);
    TmpInst.addOperand(Inst.getOperand(0));
    TmpInst.addOperand(Inst.getOperand(1));
    TmpInst.addOperand(MCOperand::createImm(N));
    TmpInst.addOperand(MCOperand::createImm(0));
    TmpInst.addOperand(MCOperand::createImm(31 - N));
    Inst = TmpInst;
    break;
  }
  case PPC::SRWI:
  case PPC::SRWI_rec: {
    MCInst TmpInst;
    int64_t N = Inst.getOperand(2).getImm();
    TmpInst.setOpcode(Opcode == PPC::SRWI ? PPC::RLWINM : PPC::RLWINM_rec);
    TmpInst.addOperand(Inst.getOperand(0));
    TmpInst.addOperand(Inst.getOperand(1));
    TmpInst.addOperand(MCOperand::createImm(32 - N));
    TmpInst.addOperand(MCOperand::createImm(N));
    TmpInst.addOperand(MCOperand::createImm(31));
    Inst = TmpInst;
    break;
  }
  case PPC::CLRRWI:
  case PPC::CLRRWI_rec: {
    MCInst TmpInst;
    int64_t N = Inst.getOperand(2).getImm();
    TmpInst.setOpcode(Opcode == PPC::CLRRWI ? PPC::RLWINM : PPC::RLWINM_rec);
    TmpInst.addOperand(Inst.getOperand(0));
    TmpInst.addOperand(Inst.getOperand(1));
    TmpInst.addOperand(MCOperand::createImm(0));
    TmpInst.addOperand(MCOperand::createImm(0));
    TmpInst.addOperand(MCOperand::createImm(31 - N));
    Inst = TmpInst;
    break;
  }
  case PPC::CLRLSLWI:
  case PPC::CLRLSLWI_rec: {
    MCInst TmpInst;
    int64_t B = Inst.getOperand(2).getImm();
    int64_t N = Inst.getOperand(3).getImm();
    TmpInst.setOpcode(Opcode == PPC::CLRLSLWI ? PPC::RLWINM : PPC::RLWINM_rec);
    TmpInst.addOperand(Inst.getOperand(0));
    TmpInst.addOperand(Inst.getOperand(1));
    TmpInst.addOperand(MCOperand::createImm(N));
    TmpInst.addOperand(MCOperand::createImm(B - N));
    TmpInst.addOperand(MCOperand::createImm(31 - N));
    Inst = TmpInst;
    break;
  }
  case PPC::EXTLDI:
  case PPC::EXTLDI_rec: {
    MCInst TmpInst;
    int64_t N = Inst.getOperand(2).getImm();
    int64_t B = Inst.getOperand(3).getImm();
    TmpInst.setOpcode(Opcode == PPC::EXTLDI ? PPC::RLDICR : PPC::RLDICR_rec);
    TmpInst.addOperand(Inst.getOperand(0));
    TmpInst.addOperand(Inst.getOperand(1));
    TmpInst.addOperand(MCOperand::createImm(B));
    TmpInst.addOperand(MCOperand::createImm(N - 1));
    Inst = TmpInst;
    break;
  }
  case PPC::EXTRDI:
  case PPC::EXTRDI_rec: {
    MCInst TmpInst;
    int64_t N = Inst.getOperand(2).getImm();
    int64_t B = Inst.getOperand(3).getImm();
    TmpInst.setOpcode(Opcode == PPC::EXTRDI ? PPC::RLDICL : PPC::RLDICL_rec);
    TmpInst.addOperand(Inst.getOperand(0));
    TmpInst.addOperand(Inst.getOperand(1));
    TmpInst.addOperand(MCOperand::createImm(B + N));
    TmpInst.addOperand(MCOperand::createImm(64 - N));
    Inst = TmpInst;
    break;
  }
  case PPC::INSRDI:
  case PPC::INSRDI_rec: {
    MCInst TmpInst;
    int64_t N = Inst.getOperand(2).getImm();
    int64_t B = Inst.getOperand(3).getImm();
    TmpInst.setOpcode(Opcode == PPC::INSRDI ? PPC::RLDIMI : PPC::RLDIMI_rec);
    TmpInst.addOperand(Inst.getOperand(0));
    TmpInst.addOperand(Inst.getOperand(0));
    TmpInst.addOperand(Inst.getOperand(1));
    TmpInst.addOperand(MCOperand::createImm(64 - (B + N)));
    TmpInst.addOperand(MCOperand::createImm(B));
    Inst = TmpInst;
    break;
  }
  case PPC::ROTRDI:
  case PPC::ROTRDI_rec: {
    MCInst TmpInst;
    int64_t N = Inst.getOperand(2).getImm();
    TmpInst.setOpcode(Opcode == PPC::ROTRDI ? PPC::RLDICL : PPC::RLDICL_rec);
    TmpInst.addOperand(Inst.getOperand(0));
    TmpInst.addOperand(Inst.getOperand(1));
    TmpInst.addOperand(MCOperand::createImm(64 - N));
    TmpInst.addOperand(MCOperand::createImm(0));
    Inst = TmpInst;
    break;
  }
  case PPC::SLDI:
  case PPC::SLDI_rec: {
    MCInst TmpInst;
    int64_t N = Inst.getOperand(2).getImm();
    TmpInst.setOpcode(Opcode == PPC::SLDI ? PPC::RLDICR : PPC::RLDICR_rec);
    TmpInst.addOperand(Inst.getOperand(0));
    TmpInst.addOperand(Inst.getOperand(1));
    TmpInst.addOperand(MCOperand::createImm(N));
    TmpInst.addOperand(MCOperand::createImm(63 - N));
    Inst = TmpInst;
    break;
  }
  case PPC::SUBPCIS: {
    MCInst TmpInst;
    int64_t N = Inst.getOperand(1).getImm();
    TmpInst.setOpcode(PPC::ADDPCIS);
    TmpInst.addOperand(Inst.getOperand(0));
    TmpInst.addOperand(MCOperand::createImm(-N));
    Inst = TmpInst;
    break;
  }
  case PPC::SRDI:
  case PPC::SRDI_rec: {
    MCInst TmpInst;
    int64_t N = Inst.getOperand(2).getImm();
    TmpInst.setOpcode(Opcode == PPC::SRDI ? PPC::RLDICL : PPC::RLDICL_rec);
    TmpInst.addOperand(Inst.getOperand(0));
    TmpInst.addOperand(Inst.getOperand(1));
    TmpInst.addOperand(MCOperand::createImm(64 - N));
    TmpInst.addOperand(MCOperand::createImm(N));
    Inst = TmpInst;
    break;
  }
  case PPC::CLRRDI:
  case PPC::CLRRDI_rec: {
    MCInst TmpInst;
    int64_t N = Inst.getOperand(2).getImm();
    TmpInst.setOpcode(Opcode == PPC::CLRRDI ? PPC::RLDICR : PPC::RLDICR_rec);
    TmpInst.addOperand(Inst.getOperand(0));
    TmpInst.addOperand(Inst.getOperand(1));
    TmpInst.addOperand(MCOperand::createImm(0));
    TmpInst.addOperand(MCOperand::createImm(63 - N));
    Inst = TmpInst;
    break;
  }
  case PPC::CLRLSLDI:
  case PPC::CLRLSLDI_rec: {
    MCInst TmpInst;
    int64_t B = Inst.getOperand(2).getImm();
    int64_t N = Inst.getOperand(3).getImm();
    TmpInst.setOpcode(Opcode == PPC::CLRLSLDI ? PPC::RLDIC : PPC::RLDIC_rec);
    TmpInst.addOperand(Inst.getOperand(0));
    TmpInst.addOperand(Inst.getOperand(1));
    TmpInst.addOperand(MCOperand::createImm(N));
    TmpInst.addOperand(MCOperand::createImm(B - N));
    Inst = TmpInst;
    break;
  }
  case PPC::RLWINMbm:
  case PPC::RLWINMbm_rec: {
    unsigned MB, ME;
    int64_t BM = Inst.getOperand(3).getImm();
    if (!isRunOfOnes(BM, MB, ME))
      break;

    MCInst TmpInst;
    TmpInst.setOpcode(Opcode == PPC::RLWINMbm ? PPC::RLWINM : PPC::RLWINM_rec);
    TmpInst.addOperand(Inst.getOperand(0));
    TmpInst.addOperand(Inst.getOperand(1));
    TmpInst.addOperand(Inst.getOperand(2));
    TmpInst.addOperand(MCOperand::createImm(MB));
    TmpInst.addOperand(MCOperand::createImm(ME));
    Inst = TmpInst;
    break;
  }
  case PPC::RLWIMIbm:
  case PPC::RLWIMIbm_rec: {
    unsigned MB, ME;
    int64_t BM = Inst.getOperand(3).getImm();
    if (!isRunOfOnes(BM, MB, ME))
      break;

    MCInst TmpInst;
    TmpInst.setOpcode(Opcode == PPC::RLWIMIbm ? PPC::RLWIMI : PPC::RLWIMI_rec);
    TmpInst.addOperand(Inst.getOperand(0));
    TmpInst.addOperand(Inst.getOperand(0)); // The tied operand.
    TmpInst.addOperand(Inst.getOperand(1));
    TmpInst.addOperand(Inst.getOperand(2));
    TmpInst.addOperand(MCOperand::createImm(MB));
    TmpInst.addOperand(MCOperand::createImm(ME));
    Inst = TmpInst;
    break;
  }
  case PPC::RLWNMbm:
  case PPC::RLWNMbm_rec: {
    unsigned MB, ME;
    int64_t BM = Inst.getOperand(3).getImm();
    if (!isRunOfOnes(BM, MB, ME))
      break;

    MCInst TmpInst;
    TmpInst.setOpcode(Opcode == PPC::RLWNMbm ? PPC::RLWNM : PPC::RLWNM_rec);
    TmpInst.addOperand(Inst.getOperand(0));
    TmpInst.addOperand(Inst.getOperand(1));
    TmpInst.addOperand(Inst.getOperand(2));
    TmpInst.addOperand(MCOperand::createImm(MB));
    TmpInst.addOperand(MCOperand::createImm(ME));
    Inst = TmpInst;
    break;
  }
  case PPC::MFTB: {
    if (getSTI().hasFeature(PPC::FeatureMFTB)) {
      assert(Inst.getNumOperands() == 2 && "Expecting two operands");
      Inst.setOpcode(PPC::MFSPR);
    }
    break;
  }
  }

  applyPASMBranchHint(Inst, Out);
}

static std::string PPCMnemonicSpellCheck(StringRef S, const FeatureBitset &FBS,
                                         unsigned VariantID = 0);

// Check that the register+immediate memory operand is in the right position and
// is expected by the instruction. Returns true if the memory operand syntax is
// valid; otherwise, returns false.
static bool validateMemOp(const OperandVector &Operands, bool isMemriOp) {
  for (size_t idx = 0; idx < Operands.size(); ++idx) {
    const PPCOperand &Op = static_cast<const PPCOperand &>(*Operands[idx]);
    if (Op.isMemOpBase() != (idx == 3 && isMemriOp))
      return false;
  }
  return true;
}

bool PPCAsmParser::matchAndEmitInstruction(SMLoc IDLoc, unsigned &Opcode,
                                           OperandVector &Operands,
                                           MCStreamer &Out, uint64_t &ErrorInfo,
                                           bool MatchingInlineAsm) {
  MCInst Inst;
  const PPCInstrInfo *TII = static_cast<const PPCInstrInfo *>(&MII);

  switch (MatchInstructionImpl(Operands, Inst, ErrorInfo, MatchingInlineAsm)) {
  case Match_Success:
    if (!validateMemOp(Operands, TII->isMemriOp(Inst.getOpcode())))
      return Error(IDLoc, "invalid operand for instruction");
    // Post-process instructions (typically extended mnemonics)
    processInstruction(Inst, Operands, Out);
    Inst.setLoc(IDLoc);
    if (IsPPCWinCOFF && Out.getAssemblerPtr()) {
      if (MCSection *Section = Out.getCurrentSectionOnly()) {
        Align SectionAlignment = Section->getAlign();
        Out.emitValueToAlignment(Align(4));
        Section->setAlignment(SectionAlignment);
      }
    }
    Out.emitInstruction(Inst, getSTI());
    return false;
  case Match_MissingFeature:
    return Error(IDLoc, "instruction use requires an option to be enabled");
  case Match_MnemonicFail: {
    FeatureBitset FBS = ComputeAvailableFeatures(getSTI().getFeatureBits());
    std::string Suggestion = PPCMnemonicSpellCheck(
        ((PPCOperand &)*Operands[0]).getToken(), FBS);
    return Error(IDLoc, "invalid instruction" + Suggestion,
                 ((PPCOperand &)*Operands[0]).getLocRange());
  }
  case Match_InvalidOperand: {
    SMLoc ErrorLoc = IDLoc;
    if (ErrorInfo != ~0ULL) {
      if (ErrorInfo >= Operands.size())
        return Error(IDLoc, "too few operands for instruction");

      ErrorLoc = ((PPCOperand &)*Operands[ErrorInfo]).getStartLoc();
      if (ErrorLoc == SMLoc()) ErrorLoc = IDLoc;
    }

    return Error(ErrorLoc, "invalid operand for instruction");
  }
  }

  llvm_unreachable("Implement any new match types added!");
}

#define GET_REGISTER_MATCHER
#include "PPCGenAsmMatcher.inc"

static bool isPASMRegNum(StringRef Num, unsigned Max) {
  unsigned V;
  return !Num.empty() && !Num.getAsInteger(10, V) && V <= Max &&
         (Num.size() == 1 || Num[0] != '0');
}

static bool isPASMGPRName(StringRef Name) {
  std::string Lower = Name.lower();
  StringRef S(Lower);
  if (S == "sp" || S == "r.sp" || S == "rtoc" || S == "r.toc")
    return true;
  if (S.consume_front("r.") || S.consume_front("r"))
    return isPASMRegNum(S, 31);
  return false;
}

static bool isPASMRegisterName(StringRef Name) {
  if (isPASMGPRName(Name))
    return true;
  std::string Lower = Name.lower();
  StringRef S(Lower);
  if (S == "lr" || S == "ctr" || S == "xer")
    return true;
  if (S.consume_front("f.") || S.consume_front("f"))
    return isPASMRegNum(S, 31);
  if (S.consume_front("cr.") || S.consume_front("cr"))
    return isPASMRegNum(S, 7);
  return false;
}

MCRegister PPCAsmParser::matchRegisterName(int64_t &IntVal) {
  IntVal = 0;
  if (getParser().getTok().is(AsmToken::Percent))
    getParser().Lex(); // Eat the '%'.

  if (!getParser().getTok().is(AsmToken::Identifier))
    return MCRegister();

  // MatchRegisterName() expects lower-case registers, but we want to support
  // case-insensitive spelling.
  std::string NameBuf = getParser().getTok().getString().lower();
  if (IsPPCWinCOFF) {
    if (NameBuf == "r.sp" || NameBuf == "sp")
      NameBuf = "r1";
    else if (NameBuf == "r.toc" || NameBuf == "rtoc")
      NameBuf = "r2";
    else if (StringRef(NameBuf).starts_with("r.") ||
             StringRef(NameBuf).starts_with("f.") ||
             StringRef(NameBuf).starts_with("cr."))
      NameBuf.erase(NameBuf.find('.'), 1);
  }
  StringRef Name(NameBuf);
  MCRegister RegNo = MatchRegisterName(Name);
  if (!RegNo)
    return RegNo;

  Name.substr(Name.find_first_of("1234567890")).getAsInteger(10, IntVal);

  // MatchRegisterName doesn't seem to have special handling for 64bit vs 32bit
  // register types.
  if (Name == "lr") {
    RegNo = isPPC64() ? PPC::LR8 : PPC::LR;
    IntVal = 8;
  } else if (Name == "ctr") {
    RegNo = isPPC64() ? PPC::CTR8 : PPC::CTR;
    IntVal = 9;
  } else if (Name == "xer") {
    IntVal = 1;
  } else if (Name == "spefscr") {
    IntVal = 512;
  } else if (Name == "vrsave")
    IntVal = 256;
  else if (Name.starts_with("r"))
    RegNo = isPPC64() ? XRegs[IntVal] : RRegs[IntVal];

  getParser().Lex();
  return RegNo;
}

bool PPCAsmParser::parseRegister(MCRegister &Reg, SMLoc &StartLoc,
                                 SMLoc &EndLoc) {
  if (!tryParseRegister(Reg, StartLoc, EndLoc).isSuccess())
    return TokError("invalid register name");
  return false;
}

ParseStatus PPCAsmParser::tryParseRegister(MCRegister &Reg, SMLoc &StartLoc,
                                           SMLoc &EndLoc) {
  const AsmToken &Tok = getParser().getTok();
  StartLoc = Tok.getLoc();
  EndLoc = Tok.getEndLoc();
  int64_t IntVal;
  if (!(Reg = matchRegisterName(IntVal)))
    return ParseStatus::NoMatch;
  return ParseStatus::Success;
}

// Extract the @l or @ha specifier from the expression, returning a modified
// expression with the specifier removed. Stores the extracted specifier in
// `Spec`. Reports an error if multiple specifiers are detected.
const MCExpr *PPCAsmParser::extractSpecifier(const MCExpr *E,
                                             PPCMCExpr::Specifier &Spec) {
  MCContext &Context = getParser().getContext();
  switch (E->getKind()) {
  case MCExpr::Constant:
    break;
  case MCExpr::Specifier: {
    // Detect error but do not return a modified expression.
    auto *TE = cast<MCSpecifierExpr>(E);
    Spec = TE->getSpecifier();
    (void)extractSpecifier(TE->getSubExpr(), Spec);
    Spec = PPC::S_None;
  } break;

  case MCExpr::SymbolRef: {
    const auto *SRE = cast<MCSymbolRefExpr>(E);
    switch (getSpecifier(SRE)) {
    case PPC::S_None:
    default:
      break;
    case PPC::S_LO:
    case PPC::S_HI:
    case PPC::S_HA:
    case PPC::S_HIGH:
    case PPC::S_HIGHA:
    case PPC::S_HIGHER:
    case PPC::S_HIGHERA:
    case PPC::S_HIGHEST:
    case PPC::S_HIGHESTA:
      if (Spec == PPC::S_None)
        Spec = getSpecifier(SRE);
      else
        Error(E->getLoc(), "cannot contain more than one relocation specifier");
      return MCSymbolRefExpr::create(&SRE->getSymbol(), Context);
    }
    break;
  }

  case MCExpr::Unary: {
    const MCUnaryExpr *UE = cast<MCUnaryExpr>(E);
    const MCExpr *Sub = extractSpecifier(UE->getSubExpr(), Spec);
    if (Spec != PPC::S_None)
      return MCUnaryExpr::create(UE->getOpcode(), Sub, Context);
    break;
  }

  case MCExpr::Binary: {
    const MCBinaryExpr *BE = cast<MCBinaryExpr>(E);
    const MCExpr *LHS = extractSpecifier(BE->getLHS(), Spec);
    const MCExpr *RHS = extractSpecifier(BE->getRHS(), Spec);
    if (Spec != PPC::S_None)
      return MCBinaryExpr::create(BE->getOpcode(), LHS, RHS, Context);
    break;
  }
  case MCExpr::Target:
    llvm_unreachable("unused by this backend");
  }

  return E;
}

bool PPCAsmParser::parsePrimaryExpr(const MCExpr *&Res, SMLoc &EndLoc) {
  if (IsPPCWinCOFF && getLexer().is(AsmToken::LBrac)) {
    SMLoc ModifierLoc = getParser().getTok().getLoc();
    getParser().Lex();
    if (getLexer().isNot(AsmToken::Identifier))
      return Error(ModifierLoc, "expected PASM relocation modifier");

    StringRef Modifier = getParser().getTok().getIdentifier();
    PPCMCExpr::Specifier Specifier;
    if (Modifier.equals_insensitive("toc"))
      Specifier = PPC::S_TOC;
    else if (Modifier.equals_insensitive("tocv"))
      Specifier = PPC::S_TOCV;
    else if (Modifier.equals_insensitive("hia"))
      Specifier = PPC::S_HA;
    else if (Modifier.equals_insensitive("lo"))
      Specifier = PPC::S_LO;
    else
      return Error(ModifierLoc,
                   "unknown PASM relocation modifier '" + Modifier + "'");
    getParser().Lex();
    if (parseToken(AsmToken::RBrac, "expected ']'"))
      return true;

    MCSymbol *Symbol;
    if (getParser().parseSymbol(Symbol))
      return Error(getParser().getTok().getLoc(),
                   "expected symbol after '[" + Modifier + "]'");

    Res = MCSymbolRefExpr::create(Symbol, Specifier, getContext());
    EndLoc = SMLoc::getFromPointer(getParser().getTok().getLoc().getPointer() -
                                   1);
    return false;
  }

  if (IsPPCWinCOFF && getLexer().is(AsmToken::Identifier)) {
    StringRef Name = getLexer().getTok().getIdentifier();
    int64_t RegisterNumber;
    if (!getContext().lookupSymbol(Name) && isPASMRegisterName(Name) &&
        matchRegisterName(RegisterNumber)) {
      Res = MCConstantExpr::create(RegisterNumber, getContext());
      EndLoc =
          SMLoc::getFromPointer(getParser().getTok().getLoc().getPointer() - 1);
      return false;
    }
  }
  bool IsDollar = IsPPCWinCOFF && getLexer().is(AsmToken::Dollar);
  if (getParser().parsePrimaryExpr(Res, EndLoc, nullptr))
    return true;
  if (IsDollar) {
    if (const auto *SRE = dyn_cast<MCSymbolRefExpr>(Res))
      CurrentPCSymbol = &SRE->getSymbol();
  }
  return false;
}

/// This differs from the default "parseExpression" in that it handles
/// specifiers.
bool PPCAsmParser::parseExpression(const MCExpr *&EVal) {
  // (ELF Platforms)
  // Handle \code @l/@ha \endcode
  if (getParser().parseExpression(EVal))
    return true;

  uint16_t Spec = PPC::S_None;
  const MCExpr *E = extractSpecifier(EVal, Spec);
  if (Spec != PPC::S_None)
    EVal = MCSpecifierExpr::create(E, Spec, getParser().getContext());

  return false;
}

/// This handles registers in the form 'NN', '%rNN' for ELF platforms and
/// rNN for MachO.
bool PPCAsmParser::parseOperand(OperandVector &Operands) {
  MCAsmParser &Parser = getParser();
  SMLoc S = Parser.getTok().getLoc();
  SMLoc E = SMLoc::getFromPointer(Parser.getTok().getLoc().getPointer() - 1);
  const MCExpr *EVal;

  // Attempt to parse the next token as an immediate
  switch (getLexer().getKind()) {
  // Special handling for register names.  These are interpreted
  // as immediates corresponding to the register number.
  case AsmToken::Percent: {
    int64_t IntVal;
    if (!matchRegisterName(IntVal))
      return Error(S, "invalid register name");

    Operands.push_back(
        PPCOperand::CreateImm(IntVal, S, E, isPPC64(), getContext()));
    return false;
  }
  case AsmToken::Identifier:
    // parsePrimaryExpr handles Microsoft register spellings as integer
    // primaries, which also permits forms such as "cr.0 + LT". Parsing the
    // complete expression here is important for D-form memory suffixes.
    [[fallthrough]];
  case AsmToken::String:
  case AsmToken::LBrac:
  case AsmToken::LParen:
  case AsmToken::Plus:
  case AsmToken::Minus:
  case AsmToken::Integer:
  case AsmToken::Dot:
  case AsmToken::Dollar:
  case AsmToken::Exclaim:
  case AsmToken::Tilde:
    if (!parseExpression(EVal))
      break;
    // Fall-through
    [[fallthrough]];
  default:
    return Error(S, "unknown operand");
  }

  // PASM folds absolute .set symbols before matching operands. This permits
  // aliases for GPR/FPR/CR operands and named SPR numbers such as HID0.
  // Preserve MCSpecifierExpr (such as 0xffff@l) so ContextImmediate applies
  // context-dependent signedness.
  int64_t AbsoluteValue;
  if (IsPPCWinCOFF && !isa<MCSpecifierExpr>(EVal) &&
      EVal->evaluateAsAbsolute(AbsoluteValue))
    Operands.push_back(
        PPCOperand::CreateImm(AbsoluteValue, S, E, isPPC64(), getContext()));
  else
    Operands.push_back(
        PPCOperand::CreateFromMCExpr(EVal, S, E, isPPC64(), getContext()));

  // Check whether this is a TLS call expression
  const char TlsGetAddr[] = "__tls_get_addr";
  bool TlsCall = false;
  const MCExpr *TlsCallAddend = nullptr;
  if (auto *Ref = dyn_cast<MCSymbolRefExpr>(EVal)) {
    TlsCall = Ref->getSymbol().getName() == TlsGetAddr;
  } else if (auto *Bin = dyn_cast<MCBinaryExpr>(EVal);
             Bin && Bin->getOpcode() == MCBinaryExpr::Add) {
    if (auto *Ref = dyn_cast<MCSymbolRefExpr>(Bin->getLHS())) {
      TlsCall = Ref->getSymbol().getName() == TlsGetAddr;
      TlsCallAddend = Bin->getRHS();
    }
  }

  if (TlsCall && parseOptionalToken(AsmToken::LParen)) {
    const MCExpr *TLSSym;
    const SMLoc S2 = Parser.getTok().getLoc();
    if (parseExpression(TLSSym))
      return Error(S2, "invalid TLS call expression");
    E = Parser.getTok().getLoc();
    if (parseToken(AsmToken::RParen, "expected ')'"))
      return true;
    // PPC32 allows bl __tls_get_addr[+a](x@tlsgd)@plt+b. Parse "@plt[+b]".
    if (!isPPC64() && parseOptionalToken(AsmToken::At)) {
      AsmToken Tok = getTok();
      if (!(parseOptionalToken(AsmToken::Identifier) &&
            Tok.getString().compare_insensitive("plt") == 0))
        return Error(Tok.getLoc(), "expected 'plt'");
      EVal = MCSymbolRefExpr::create(getContext().getOrCreateSymbol(TlsGetAddr),
                                     PPC::S_PLT, getContext());
      if (parseOptionalToken(AsmToken::Plus)) {
        const MCExpr *Addend = nullptr;
        SMLoc EndLoc;
        if (parsePrimaryExpr(Addend, EndLoc))
          return true;
        if (TlsCallAddend) // __tls_get_addr+a(x@tlsgd)@plt+b
          TlsCallAddend =
              MCBinaryExpr::createAdd(TlsCallAddend, Addend, getContext());
        else // __tls_get_addr(x@tlsgd)@plt+b
          TlsCallAddend = Addend;
      }
      if (TlsCallAddend)
        EVal = MCBinaryExpr::createAdd(EVal, TlsCallAddend, getContext());
      // Add a __tls_get_addr operand with addend a, b, or a+b.
      Operands.back() = PPCOperand::CreateFromMCExpr(
          EVal, S, Parser.getTok().getLoc(), false, getContext());
    }

    Operands.push_back(
        PPCOperand::CreateFromMCExpr(TLSSym, S, E, isPPC64(), getContext()));
  }

  // Otherwise, check for D-form memory operands
  if (!TlsCall && parseOptionalToken(AsmToken::LParen)) {
    S = Parser.getTok().getLoc();

    int64_t IntVal;
    bool RParenConsumed = false;
    switch (getLexer().getKind()) {
    case AsmToken::Percent: {
      if (!matchRegisterName(IntVal))
        return Error(S, "invalid register name");
      break;
    }
    case AsmToken::Integer:
      if (getParser().parseAbsoluteExpression(IntVal) || IntVal < 0 ||
          IntVal > 31)
        return Error(S, "invalid register number");
      break;
    case AsmToken::Identifier:
      if (IsPPCWinCOFF) {
        StringRef TokName = getLexer().getTok().getIdentifier();
        if (!getContext().lookupSymbol(TokName) &&
            isPASMRegisterName(TokName) && !isPASMGPRName(TokName))
          return Error(S, "invalid memory operand");
        const MCExpr *BaseExpr;
        if (parseExpression(BaseExpr) ||
            !BaseExpr->evaluateAsAbsolute(IntVal) || IntVal < 0 || IntVal > 31)
          return Error(S, "invalid memory operand");
        break;
      }
      if (getParser().parseParenExpression(EVal, E))
        return Error(S, "identifier does not expand to register number");
      if (!EVal->evaluateAsAbsolute(IntVal) || IntVal < 0 || IntVal > 31)
        return Error(S, "identifier expands to invalid register number");
      RParenConsumed = true;
      break;
    default:
      return Error(S, "invalid memory operand");
    }

    E = Parser.getTok().getLoc();
    if (!RParenConsumed && parseToken(AsmToken::RParen, "missing ')'"))
      return true;
    Operands.push_back(PPCOperand::CreateImm(
        IntVal, S, E, isPPC64(), getContext(), /*IsMemOpBase=*/true));
  }

  return false;
}

/// Parse an instruction mnemonic followed by its operands.
bool PPCAsmParser::parseInstruction(ParseInstructionInfo &Info, StringRef Name,
                                    SMLoc NameLoc, OperandVector &Operands) {
  CurrentPASMBranchHint = PASMBranchHint::None;
  CurrentPASMBranchMnemonic.clear();
  CurrentPCSymbol = nullptr;

  // The first operand is the token for the instruction name.
  // If the next character is a '+' or '-', we need to add it to the
  // instruction name, to match what TableGen is doing.
  std::string NewOpcode;
  if (parseOptionalToken(AsmToken::Plus)) {
    NewOpcode = std::string(Name);
    NewOpcode += '+';
    Name = NewOpcode;
  } else if (parseOptionalToken(AsmToken::Minus)) {
    NewOpcode = std::string(Name);
    NewOpcode += '-';
    Name = NewOpcode;
  }
  if (IsPPCWinCOFF && (Name.ends_with('+') || Name.ends_with('-'))) {
    CurrentPASMBranchHint =
        Name.ends_with('+') ? PASMBranchHint::Plus : PASMBranchHint::Minus;
    StringRef BaseMnemonic = Name.drop_back();
    CurrentPASMBranchMnemonic = BaseMnemonic.str();

    // LLVM has no aliases for these redundant '-' spellings. Normalize them
    // for matching and recover PASM's direction-sensitive BO value later.
    if (CurrentPASMBranchHint == PASMBranchHint::Minus) {
      StringRef Stem = BaseMnemonic;
      if ((Stem.consume_front("bdnzt") || Stem.consume_front("bdnzf") ||
           Stem.consume_front("bdzt") || Stem.consume_front("bdzf")) &&
          (Stem.empty() || Stem == "a" || Stem == "l" || Stem == "la" ||
           Stem == "lr" || Stem == "lrl")) {
        NewOpcode = BaseMnemonic.str();
        Name = NewOpcode;
      }
    }
  }
  // If the instruction ends in a '.', we need to create a separate
  // token for it, to match what TableGen is doing.
  size_t Dot = Name.find('.');
  StringRef Mnemonic = Name.slice(0, Dot);
  if (!NewOpcode.empty()) // Underlying memory for Name is volatile.
    Operands.push_back(PPCOperand::CreateTokenWithStringCopy(
        Mnemonic, NameLoc, isPPC64(), getContext()));
  else
    Operands.push_back(
        PPCOperand::CreateToken(Mnemonic, NameLoc, isPPC64(), getContext()));
  if (Dot != StringRef::npos) {
    SMLoc DotLoc = SMLoc::getFromPointer(NameLoc.getPointer() + Dot);
    StringRef DotStr = Name.substr(Dot);
    if (!NewOpcode.empty()) // Underlying memory for Name is volatile.
      Operands.push_back(PPCOperand::CreateTokenWithStringCopy(
          DotStr, DotLoc, isPPC64(), getContext()));
    else
      Operands.push_back(
          PPCOperand::CreateToken(DotStr, DotLoc, isPPC64(), getContext()));
  }

  // If there are no more operands then finish
  if (parseOptionalToken(AsmToken::EndOfStatement))
    return false;

  // Parse the first operand
  if (parseOperand(Operands))
    return true;

  while (!parseOptionalToken(AsmToken::EndOfStatement)) {
    if (parseToken(AsmToken::Comma) || parseOperand(Operands))
      return true;
  }

  // We'll now deal with an unfortunate special case: the syntax for the dcbt
  // and dcbtst instructions differs for server vs. embedded cores.
  //  The syntax for dcbt is:
  //    dcbt ra, rb, th [server]
  //    dcbt th, ra, rb [embedded]
  //  where th can be omitted when it is 0. dcbtst is the same. We take the
  //  server form to be the default, so swap the operands if we're parsing for
  //  an embedded core (they'll be swapped again upon printing).
  if (getSTI().hasFeature(PPC::FeatureBookE) &&
      Operands.size() == 4 &&
      (Name == "dcbt" || Name == "dcbtst")) {
    std::swap(Operands[1], Operands[3]);
    std::swap(Operands[2], Operands[1]);
  }

  // Handle base mnemonic for atomic loads where the EH bit is zero.
  if (Name == "lqarx" || Name == "ldarx" || Name == "lwarx" ||
      Name == "lharx" || Name == "lbarx") {
    if (Operands.size() != 5)
      return false;
    PPCOperand &EHOp = (PPCOperand &)*Operands[4];
    if (EHOp.isUImm<1>() && EHOp.getImm() == 0)
      Operands.pop_back();
  }

  return false;
}

/// Parses the PPC specific directives
bool PPCAsmParser::ParseDirective(AsmToken DirectiveID) {
  StringRef IDVal = DirectiveID.getIdentifier();
  if (IDVal == ".word")
    parseDirectiveWord(IsPPCWinCOFF ? 4 : 2, DirectiveID);
  else if (IsPPCWinCOFF && (IDVal == ".half" || IDVal == ".uahalf" ||
                            IDVal == ".uashort"))
    parseDirectiveWord(2, DirectiveID);
  else if (IsPPCWinCOFF && (IDVal == ".ualong" || IDVal == ".uaword"))
    parseDirectiveWord(4, DirectiveID);
  else if (IsPPCWinCOFF && (IDVal == ".dword" || IDVal == ".uadword"))
    parseDirectiveWord(8, DirectiveID);
  else if (IsPPCWinCOFF && IDVal == ".unicode")
    parseDirectiveUnicode(/*NullTerminate=*/false);
  else if (IsPPCWinCOFF && IDVal == ".unicodez")
    parseDirectiveUnicode(/*NullTerminate=*/true);
  else if (IsPPCWinCOFF && IDVal == ".vbyte")
    parseDirectiveVByte(DirectiveID);
  else if (IsPPCWinCOFF && IDVal == ".lwi")
    parseDirectiveLwi(DirectiveID.getLoc());
  else if (IsPPCWinCOFF && IDVal == ".function")
    parseDirectiveFunction(DirectiveID.getLoc());
  else if (IsPPCWinCOFF && IDVal == ".znop")
    parseDirectiveZnop(DirectiveID.getLoc());
  else if (IsPPCWinCOFF &&
           (IDVal == ".big_endian" || IDVal == ".little_endian"))
    parseDirectiveEndian(IDVal, DirectiveID.getLoc());
  else if (IsPPCWinCOFF && IDVal == ".asciiz")
    parseDirectiveAsciiZ();
  else if (IDVal == ".llong")
    parseDirectiveWord(8, DirectiveID);
  else if (IDVal == ".tc")
    parseDirectiveTC(isPPC64() ? 8 : 4, DirectiveID);
  else if (IDVal == ".machine")
    parseDirectiveMachine(DirectiveID.getLoc());
  else if (getContext().isELF() && IDVal == ".abiversion")
    parseDirectiveAbiVersion(DirectiveID.getLoc());
  else if (getContext().isELF() && IDVal == ".localentry")
    parseDirectiveLocalEntry(DirectiveID.getLoc());
  else if (getContext().isELF() && IDVal.starts_with(".gnu_attribute"))
    parseGNUAttribute(DirectiveID.getLoc());
  else
    return true;
  return false;
}

bool PPCAsmParser::parseDirectiveAsciiZ() {
  auto parseOp = [&]() -> bool {
    std::string Data;
    if (getParser().parseEscapedString(Data))
      return true;
    getStreamer().emitBytes(Data);
    getStreamer().emitIntValue(0, 1);
    return false;
  };

  if (parseMany(parseOp))
    return addErrorSuffix(" in '.asciiz' directive");
  return false;
}

bool PPCAsmParser::parseDirectiveUnicode(bool NullTerminate) {
  auto emitCodeUnit = [&](uint16_t Unit) {
    if (PASMIsLittleEndian) {
      getStreamer().emitIntValue(Unit, 2);
    } else {
      char Bytes[2] = {static_cast<char>((Unit >> 8) & 0xff),
                       static_cast<char>(Unit & 0xff)};
      getStreamer().emitBytes(StringRef(Bytes, 2));
    }
  };
  auto parseOp = [&]() -> bool {
    if (getLexer().is(AsmToken::String)) {
      std::string Data;
      if (getParser().parseEscapedString(Data))
        return true;
      for (unsigned char C : Data)
        emitCodeUnit(C);
      if (NullTerminate)
        emitCodeUnit(0);
      return false;
    }
    int64_t Val;
    SMLoc ExprLoc = getParser().getTok().getLoc();
    if (getParser().parseAbsoluteExpression(Val))
      return true;
    if (!isUIntN(16, Val) && !isIntN(16, Val))
      return Error(ExprLoc, "literal value out of range for unicode directive");
    emitCodeUnit(static_cast<uint16_t>(Val));
    return false;
  };

  if (parseMany(parseOp))
    return addErrorSuffix(NullTerminate ? " in '.unicodez' directive"
                                        : " in '.unicode' directive");
  return false;
}

bool PPCAsmParser::parseDirectiveVByte(AsmToken ID) {
  SMLoc SizeLoc = getParser().getTok().getLoc();
  int64_t Size;
  if (getParser().parseAbsoluteExpression(Size))
    return true;
  if (Size != 1 && Size != 2 && Size != 4 && Size != 8)
    return Error(SizeLoc, "'.vbyte' size must be 1, 2, 4, or 8");
  if (parseToken(AsmToken::Comma, "expected ',' in '.vbyte' directive"))
    return true;
  return parseDirectiveWord(static_cast<unsigned>(Size), ID);
}

bool PPCAsmParser::parseDirectiveLwi(SMLoc L) {
  SMLoc RegLoc = getParser().getTok().getLoc();
  const MCExpr *RegExpr;
  if (getParser().parseExpression(RegExpr))
    return true;
  int64_t RegNum;
  if (!RegExpr->evaluateAsAbsolute(RegNum) || RegNum < 0 || RegNum > 31)
    return Error(RegLoc, "expected general-purpose register in '.lwi' directive");
  if (parseToken(AsmToken::Comma, "expected ',' in '.lwi' directive"))
    return true;

  const MCExpr *ValExpr;
  if (parseExpression(ValExpr))
    return true;
  if (parseToken(AsmToken::EndOfStatement))
    return addErrorSuffix(" in '.lwi' directive");

  MCRegister Reg = RRegs[RegNum];
  MCStreamer &Out = getStreamer();
  int64_t ImmVal;
  if (ValExpr->evaluateAsAbsolute(ImmVal)) {
    if (isInt<16>(ImmVal)) {
      MCInst Inst;
      Inst.setOpcode(PPC::LI);
      Inst.addOperand(MCOperand::createReg(Reg));
      Inst.addOperand(MCOperand::createImm(ImmVal));
      Out.emitInstruction(Inst, getSTI());
    } else {
      int64_t Hi = SignExtend64<16>((ImmVal >> 16) & 0xffff);
      int64_t Lo = ImmVal & 0xffff;
      MCInst LisInst;
      LisInst.setOpcode(PPC::LIS);
      LisInst.addOperand(MCOperand::createReg(Reg));
      LisInst.addOperand(MCOperand::createImm(Hi));
      Out.emitInstruction(LisInst, getSTI());
      if (Lo != 0) {
        MCInst OriInst;
        OriInst.setOpcode(PPC::ORI);
        OriInst.addOperand(MCOperand::createReg(Reg));
        OriInst.addOperand(MCOperand::createReg(Reg));
        OriInst.addOperand(MCOperand::createImm(Lo));
        Out.emitInstruction(OriInst, getSTI());
      }
    }
    return false;
  }

  if (Reg == PPC::R0)
    return Error(RegLoc, "cannot use r0 as target of relocatable '.lwi'");

  const MCExpr *HiExpr =
      MCSpecifierExpr::create(ValExpr, PPC::S_HA, getContext());
  const MCExpr *LoExpr =
      MCSpecifierExpr::create(ValExpr, PPC::S_LO, getContext());
  MCInst LisInst;
  LisInst.setOpcode(PPC::LIS);
  LisInst.addOperand(MCOperand::createReg(Reg));
  LisInst.addOperand(MCOperand::createExpr(HiExpr));
  Out.emitInstruction(LisInst, getSTI());

  MCInst AddiInst;
  AddiInst.setOpcode(PPC::ADDI);
  AddiInst.addOperand(MCOperand::createReg(Reg));
  AddiInst.addOperand(MCOperand::createReg(Reg));
  AddiInst.addOperand(MCOperand::createExpr(LoExpr));
  Out.emitInstruction(AddiInst, getSTI());
  return false;
}

ParseStatus PPCAsmParser::tryParsePASMDataRelocOperand(unsigned Size) {
  if (!IsPPCWinCOFF || getLexer().isNot(AsmToken::LBrac))
    return ParseStatus::NoMatch;

  SMLoc BracketLoc = getParser().getTok().getLoc();
  getParser().Lex();

  if (getLexer().isNot(AsmToken::Identifier)) {
    Error(getParser().getTok().getLoc(), "expected PASM relocation modifier");
    return ParseStatus::Failure;
  }

  StringRef Modifier = getParser().getTok().getIdentifier();
  bool IsSecOff = Modifier.equals_insensitive("secoff");
  bool IsSecNum = Modifier.equals_insensitive("secnum");
  if (!IsSecOff && !IsSecNum) {
    Error(getParser().getTok().getLoc(),
          "unknown PASM relocation modifier '" + Modifier + "'");
    return ParseStatus::Failure;
  }
  getParser().Lex();

  if (parseToken(AsmToken::RBrac, "expected ']'"))
    return ParseStatus::Failure;

  MCSymbol *Symbol;
  if (getParser().parseSymbol(Symbol)) {
    Error(getParser().getTok().getLoc(),
          "expected symbol after PASM relocation modifier");
    return ParseStatus::Failure;
  }

  if (IsSecOff) {
    if (Size != 4) {
      Error(BracketLoc, "'[secoff]' requires a 4-byte directive");
      return ParseStatus::Failure;
    }
    int64_t Offset = 0;
    if (getLexer().is(AsmToken::Plus) || getLexer().is(AsmToken::Minus)) {
      if (getParser().parseAbsoluteExpression(Offset))
        return ParseStatus::Failure;
    }
    getStreamer().emitCOFFSecRel32(Symbol, Offset);
  } else {
    if (Size != 2) {
      Error(BracketLoc, "'[secnum]' requires a 2-byte directive");
      return ParseStatus::Failure;
    }
    getStreamer().emitCOFFSectionIndex(Symbol);
  }
  return ParseStatus::Success;
}

///  ::= .word [ expression (, expression)* ]
bool PPCAsmParser::parseDirectiveWord(unsigned Size, AsmToken ID) {
  auto parseOp = [&]() -> bool {
    ParseStatus RelocRes = tryParsePASMDataRelocOperand(Size);
    if (RelocRes.isSuccess())
      return false;
    if (RelocRes.isFailure())
      return true;

    const MCExpr *Value;
    SMLoc ExprLoc = getParser().getTok().getLoc();
    if (getParser().parseExpression(Value))
      return true;
    if (const auto *MCE = dyn_cast<MCConstantExpr>(Value)) {
      assert(Size <= 8 && "Invalid size");
      uint64_t IntValue = MCE->getValue();
      if (!isUIntN(8 * Size, IntValue) && !isIntN(8 * Size, IntValue))
        return Error(ExprLoc, "literal value out of range for '" +
                                  ID.getIdentifier() + "' directive");
      if (PASMIsLittleEndian) {
        getStreamer().emitIntValue(IntValue, Size);
      } else {
        SmallString<8> Bytes;
        for (unsigned I = Size; I != 0; --I)
          Bytes.push_back(static_cast<char>(IntValue >> (8 * (I - 1))));
        getStreamer().emitBytes(Bytes);
      }
    } else {
      getStreamer().emitValue(Value, Size, ExprLoc);
    }
    return false;
  };

  if (parseMany(parseOp))
    return addErrorSuffix(" in '" + ID.getIdentifier() + "' directive");
  return false;
}

ParseStatus PPCAsmParser::tryParseDataDirectiveOperand(StringRef Directive,
                                                       unsigned Size) {
  if (!IsPPCWinCOFF)
    return ParseStatus::NoMatch;

  if (Size == 2 || Size == 4) {
    ParseStatus RelocRes = tryParsePASMDataRelocOperand(Size);
    if (!RelocRes.isNoMatch())
      return RelocRes;
  }

  if (Directive != ".byte" || Size != 1 ||
      getLexer().isNot(AsmToken::String))
    return ParseStatus::NoMatch;

  std::string Data;
  if (getParser().parseEscapedString(Data))
    return ParseStatus::Failure;
  getStreamer().emitBytes(Data);
  return ParseStatus::Success;
}

ParseStatus PPCAsmParser::tryEmitDataDirectiveValue(const MCExpr *Value,
                                                    unsigned Size, SMLoc Loc) {
  if (!IsPPCWinCOFF || PASMIsLittleEndian)
    return ParseStatus::NoMatch;

  if (const auto *MCE = dyn_cast<MCConstantExpr>(Value)) {
    assert(Size <= 8 && "Invalid size");
    uint64_t IntValue = MCE->getValue();
    if (!isUIntN(8 * Size, IntValue) && !isIntN(8 * Size, IntValue)) {
      Error(Loc, "out of range literal value");
      return ParseStatus::Failure;
    }
    SmallString<8> Bytes;
    for (unsigned I = Size; I != 0; --I)
      Bytes.push_back(static_cast<char>(IntValue >> (8 * (I - 1))));
    getStreamer().emitBytes(Bytes);
  } else {
    getStreamer().emitValue(Value, Size, Loc);
  }
  return ParseStatus::Success;
}

///  ::= .function symbol
bool PPCAsmParser::parseDirectiveFunction(SMLoc L) {
  MCSymbol *Symbol;
  if (getParser().parseSymbol(Symbol))
    return Error(L, "expected identifier in '.function' directive");
  if (parseToken(AsmToken::EndOfStatement))
    return addErrorSuffix(" in '.function' directive");

  MCStreamer &Streamer = getParser().getStreamer();
  Streamer.beginCOFFSymbolDef(Symbol);
  Streamer.emitCOFFSymbolType(COFF::IMAGE_SYM_DTYPE_FUNCTION
                              << COFF::SCT_COMPLEX_TYPE_SHIFT);
  Streamer.endCOFFSymbolDef();
  return false;
}

///  ::= .znop symbol
bool PPCAsmParser::parseDirectiveZnop(SMLoc L) {
  MCSymbol *Symbol;
  if (getParser().parseSymbol(Symbol))
    return Error(L, "expected identifier in '.znop' directive");
  if (parseToken(AsmToken::EndOfStatement))
    return addErrorSuffix(" in '.znop' directive");

  MCStreamer &Out = getStreamer();
  if (Out.getAssemblerPtr()) {
    if (MCSection *Section = Out.getCurrentSectionOnly()) {
      Align SectionAlignment = Section->getAlign();
      Out.emitValueToAlignment(Align(4));
      Section->setAlignment(SectionAlignment);
    }
  }
  if (auto *TStreamer =
          static_cast<PPCTargetStreamer *>(Out.getTargetStreamer()))
    TStreamer->emitIFGlueNop(*Symbol);
  return false;
}

bool PPCAsmParser::parseDirectiveEndian(StringRef Directive, SMLoc) {
  if (parseToken(AsmToken::EndOfStatement))
    return addErrorSuffix(" in '" + Directive + "' directive");

  PASMIsLittleEndian = Directive == ".little_endian";
  auto *TStreamer = static_cast<PPCTargetStreamer *>(
      getParser().getStreamer().getTargetStreamer());
  if (TStreamer)
    TStreamer->emitDirectiveEndian(PASMIsLittleEndian);
  return false;
}

///  ::= .tc [ symbol (, expression)* ]
bool PPCAsmParser::parseDirectiveTC(unsigned Size, AsmToken ID) {
  MCAsmParser &Parser = getParser();
  // Skip TC symbol, which is only used with XCOFF.
  while (getLexer().isNot(AsmToken::EndOfStatement)
         && getLexer().isNot(AsmToken::Comma))
    Parser.Lex();
  if (parseToken(AsmToken::Comma))
    return addErrorSuffix(" in '.tc' directive");

  // Align to word size.
  getParser().getStreamer().emitValueToAlignment(Align(Size));

  // Emit expressions.
  return parseDirectiveWord(Size, ID);
}

/// ELF platforms.
///  ::= .machine [ cpu | "push" | "pop" ]
bool PPCAsmParser::parseDirectiveMachine(SMLoc L) {
  MCAsmParser &Parser = getParser();
  if (Parser.getTok().isNot(AsmToken::Identifier) &&
      Parser.getTok().isNot(AsmToken::String))
    return Error(L, "unexpected token in '.machine' directive");

  StringRef CPU = Parser.getTok().getIdentifier();

  // FIXME: Right now, the parser always allows any available
  // instruction, so the .machine directive is not useful.
  // In the wild, any/push/pop/ppc64/altivec/power[4-9] are seen.

  Parser.Lex();

  if (parseToken(AsmToken::EndOfStatement))
    return addErrorSuffix(" in '.machine' directive");

  PPCTargetStreamer *TStreamer = static_cast<PPCTargetStreamer *>(
      getParser().getStreamer().getTargetStreamer());
  if (TStreamer != nullptr)
    TStreamer->emitMachine(CPU);

  return false;
}

///  ::= .abiversion constant-expression
bool PPCAsmParser::parseDirectiveAbiVersion(SMLoc L) {
  int64_t AbiVersion;
  if (check(getParser().parseAbsoluteExpression(AbiVersion), L,
            "expected constant expression") ||
      parseToken(AsmToken::EndOfStatement))
    return addErrorSuffix(" in '.abiversion' directive");

  PPCTargetStreamer *TStreamer = static_cast<PPCTargetStreamer *>(
      getParser().getStreamer().getTargetStreamer());
  if (TStreamer != nullptr)
    TStreamer->emitAbiVersion(AbiVersion);

  return false;
}

///  ::= .localentry symbol, expression
bool PPCAsmParser::parseDirectiveLocalEntry(SMLoc L) {
  StringRef Name;
  if (getParser().parseIdentifier(Name))
    return Error(L, "expected identifier in '.localentry' directive");

  auto *Sym = static_cast<MCSymbolELF *>(getContext().getOrCreateSymbol(Name));
  const MCExpr *Expr;

  if (parseToken(AsmToken::Comma) ||
      check(getParser().parseExpression(Expr), L, "expected expression") ||
      parseToken(AsmToken::EndOfStatement))
    return addErrorSuffix(" in '.localentry' directive");

  PPCTargetStreamer *TStreamer = static_cast<PPCTargetStreamer *>(
      getParser().getStreamer().getTargetStreamer());
  if (TStreamer != nullptr)
    TStreamer->emitLocalEntry(Sym, Expr);

  return false;
}

bool PPCAsmParser::parseGNUAttribute(SMLoc L) {
  int64_t Tag;
  int64_t IntegerValue;
  if (!getParser().parseGNUAttribute(L, Tag, IntegerValue))
    return false;

  getParser().getStreamer().emitGNUAttribute(Tag, IntegerValue);

  return true;
}

/// Force static initialization.
extern "C" LLVM_ABI LLVM_EXTERNAL_VISIBILITY void
LLVMInitializePowerPCAsmParser() {
  RegisterMCAsmParser<PPCAsmParser> A(getThePPC32Target());
  RegisterMCAsmParser<PPCAsmParser> B(getThePPC32LETarget());
  RegisterMCAsmParser<PPCAsmParser> C(getThePPC64Target());
  RegisterMCAsmParser<PPCAsmParser> D(getThePPC64LETarget());
}

#define GET_MATCHER_IMPLEMENTATION
#define GET_MNEMONIC_SPELL_CHECKER
#include "PPCGenAsmMatcher.inc"

// Define this matcher function after the auto-generated include so we
// have the match class enum definitions.
unsigned
PPCAsmParser::validateTargetOperandClass(const MCParsedAsmOperand &AsmOp,
                                         unsigned Kind) {
  // If the kind is a token for a literal immediate, check if our asm
  // operand matches. This is for InstAliases which have a fixed-value
  // immediate in the syntax.
  int64_t ImmVal;
  switch (Kind) {
    case MCK_0: ImmVal = 0; break;
    case MCK_1: ImmVal = 1; break;
    case MCK_2: ImmVal = 2; break;
    case MCK_3: ImmVal = 3; break;
    case MCK_4: ImmVal = 4; break;
    case MCK_5: ImmVal = 5; break;
    case MCK_6: ImmVal = 6; break;
    case MCK_7: ImmVal = 7; break;
    default: return Match_InvalidOperand;
  }

  const PPCOperand &Op = static_cast<const PPCOperand &>(AsmOp);
  if (Op.isUImm<3>() && Op.getImm() == ImmVal)
    return Match_Success;

  return Match_InvalidOperand;
}

const MCExpr *PPCAsmParser::applySpecifier(const MCExpr *E, uint32_t Spec,
                                           MCContext &Ctx) {
  if (isa<MCConstantExpr>(E)) {
    switch (PPCMCExpr::Specifier(Spec)) {
    case PPC::S_LO:
    case PPC::S_HI:
    case PPC::S_HA:
    case PPC::S_HIGH:
    case PPC::S_HIGHA:
    case PPC::S_HIGHER:
    case PPC::S_HIGHERA:
    case PPC::S_HIGHEST:
    case PPC::S_HIGHESTA:
      break;
    default:
      return nullptr;
    }
  }

  return MCSpecifierExpr::create(E, Spec, Ctx);
}
