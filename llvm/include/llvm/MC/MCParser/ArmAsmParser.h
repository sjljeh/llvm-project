//===- llvm/MC/MCParser/ArmAsmParser.h - ARMASM Parser Interface *- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_MC_MCPARSER_ARMASMPARSER_H
#define LLVM_MC_MCPARSER_ARMASMPARSER_H

#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/MC/MCParser/MCAsmParser.h"
#include "llvm/Support/Casting.h"
#include "llvm/Support/Compiler.h"
#include <cstdint>
#include <optional>
#include <string>

namespace llvm {

class MCInstrInfo;

/// Target COFF machine selected for Microsoft ARMASM assembly.
enum class ArmAsmMachine {
  ARM,
  THUMB,
  ARMCE,
  ARM64,
  ARM64EC,
};

/// Checksum algorithm used in CodeView debug info (-gh:).
enum class ArmAsmDebugHash {
  SHA256,
  SHA1,
  MD5,
};

/// Options controlling Microsoft ARMASM parser behavior.
struct ArmAsmParserOptions {
  ArmAsmMachine Machine = ArmAsmMachine::ARM;
  bool Is64Bit = false;
  bool UseArmMode = false;      // -32 on ARM32 (default is Thumb-2 / -16)
  bool OldIT = false;           // -oldit on ARM32
  bool CoffThumb2Only = false;  // -coff_thumb2_only on ARM32
  bool NoEsc = false;           // -noesc
  bool NoWarn = false;          // -nowarn
  bool WarningsAsErrors = false;// -WX / --fatal-warnings
  bool DebugInfo = false;       // -g
  ArmAsmDebugHash DebugHash = ArmAsmDebugHash::SHA256;
  bool GuardEHCont = false;     // -guard:ehcont
  SmallVector<unsigned, 4> IgnoredWarnings; // -ignore
  SmallVector<std::string, 4> IncludeDirs;  // -I
  SmallVector<std::string, 4> Predefines;   // -predefine
  SmallVector<std::string, 4> FuncOverrides;// -funcOverride:
  std::string SourceLinkFile;               // -sourcelink:
  std::string InputFilename;
  std::string ObjectFilename;
  std::string CommandLine;
  std::string ErrorFile;                    // -errors
  uint64_t ArmAsmVersion = 144000000;
};

/// Register alias defined via RN/SN/DN/QN/VN/CN/CP.
struct ArmAsmRegisterAlias {
  char Class = 0; // 'r', 's', 'd', 'q', 'v', 'c', 'p'
  unsigned Number = 0;
};

/// Register-based storage map field defined via MAP/FIELD.
struct ArmAsmBasedField {
  StringRef BaseRegister;
  int64_t Offset = 0;
};

/// Microsoft ARMASM assembly parser interface extending MCAsmParser.
class MCArmAsmParser : public MCAsmParser {
protected:
  using MCAsmParser::MCAsmParser;

public:
  LLVM_ABI ~MCArmAsmParser() override;

  bool isParsingArmAsm() const override { return true; }

  static bool classof(const MCAsmParser *P) { return P->isParsingArmAsm(); }

  /// Return parser configuration options.
  virtual const ArmAsmParserOptions &getOptions() const = 0;

  /// Look up an ARMASM register alias (RN/SN/DN/QN/VN/CN/CP).
  virtual std::optional<ArmAsmRegisterAlias>
  lookUpRegisterAlias(StringRef Name) const = 0;

  /// Look up a register-based MAP/FIELD symbol.
  virtual std::optional<ArmAsmBasedField>
  lookUpBasedField(StringRef Name) const = 0;

  /// Emit a numbered Microsoft ARMASM warning (Axxxx), respecting -nowarn,
  /// -ignore, and warnings-as-errors.
  virtual bool emitArmWarning(unsigned Code, const Twine &Msg) = 0;

  /// Strip outer vertical-bar quoting (`|foo|` -> `foo`) if present.
  LLVM_ABI static StringRef unquoteIdentifier(StringRef Name);
};

/// Create an MCArmAsmParser instance for parsing Microsoft armasm/armasm64.
LLVM_ABI MCArmAsmParser *
createMCArmAsmParser(SourceMgr &SM, MCContext &Ctx, MCStreamer &Out,
                     const MCAsmInfo &MAI, const ArmAsmParserOptions &Opts,
                     const MCInstrInfo *MCII = nullptr);

} // end namespace llvm

#endif // LLVM_MC_MCPARSER_ARMASMPARSER_H
