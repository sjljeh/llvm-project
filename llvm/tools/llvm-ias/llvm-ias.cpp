//===-- llvm-ias.cpp - Intel Itanium(R) Assembler (IAS) driver --*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Standalone Intel Itanium (IA-64) assembler driver compatible with the Intel
// Itanium Assembler (ias.exe) command-line interface, supporting ELF64, ELF32,
// COFF32_PLUS, and COFF32 object formats, IAS dependency-violation checking,
// errata workarounds, and NOP statistics.
//
//===----------------------------------------------------------------------===//

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Config/llvm-config.h"
#include "llvm/MC/MCAsmBackend.h"
#include "llvm/MC/MCAsmInfo.h"
#include "llvm/MC/MCCodeEmitter.h"
#include "llvm/MC/MCContext.h"
#include "llvm/MC/MCELFObjectWriter.h"
#include "llvm/MC/MCELFStreamer.h"
#include "llvm/MC/MCInstrInfo.h"
#include "llvm/MC/MCObjectFileInfo.h"
#include "llvm/MC/MCObjectWriter.h"
#include "llvm/MC/MCParser/MCAsmParser.h"
#include "llvm/MC/MCParser/MCTargetAsmParser.h"
#include "llvm/MC/MCRegisterInfo.h"
#include "llvm/MC/MCStreamer.h"
#include "llvm/MC/MCSubtargetInfo.h"
#include "llvm/MC/MCTargetOptions.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Support/Allocator.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/Driver.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/TargetSelect.h"
#include "llvm/Support/ToolOutputFile.h"
#include "llvm/Support/VirtualFileSystem.h"
#include "llvm/Support/WithColor.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/TargetParser/Triple.h"
#include <memory>
#include <string>
#include <vector>

using namespace llvm;

namespace {

enum class OMFKind {
  ELF32,
  ELF64,
  COFF32,
  COFF32_PLUS,
};

struct IASOptions {
#ifdef _WIN32
  OMFKind OMF = OMFKind::COFF32_PLUS;
#else
  OMFKind OMF = OMFKind::ELF64;
#endif
  std::string InputFilename;
  std::string OutputFilename;
  std::vector<std::string> IncludeDirs;

  // Diagnostics options.
  std::string ErrorFile;
  unsigned MaxErrors = 0; // 0 = unlimited
  unsigned WarningLevel = 2;
  bool WarningsAsErrors = false;
  bool SuppressW32 = false;

  // Compilation / ABI model options.
  std::string TargetArch;
  bool IsILP32 = false;
  bool IsBigEndian = false;
  bool ReducedFP = false;
  bool ConstGP = false;
  bool NoPlabel = false;
  bool EmitDebugInfo = false;

  // Miscellaneous options.
  bool ShowHelp = false;
  bool ShowSignon = false;
  bool SuppressSignon = false;
  bool ShowVersion = false;
  bool RejectPrivileged = false;
  bool AllowUnionImm = false;
  bool CloseFCalls = false;
  bool KeepTempLabels = false;
  bool SuppressReservedCR = false;
  bool EmitComment = false;
  std::string IndirectBranchMode;
  bool ErrataRFI = false;
  bool ErrataLdfCheck = false;

  // Extensions.
  bool StrictExplicit = false;
  bool VRALMode = false;
  bool AutoUnwind = false;

  // Statistics.
  bool PrintNopStats = false;

  bool isCOFF() const {
    return OMF == OMFKind::COFF32 || OMF == OMFKind::COFF32_PLUS;
  }
  bool isELF() const {
    return OMF == OMFKind::ELF32 || OMF == OMFKind::ELF64;
  }
};

struct DiagState {
  raw_ostream *OS = &errs();
  bool ShowColors = false;
  bool SuppressWarnings = false;
  bool WarningsAsErrors = false;
  unsigned MaxErrors = 0;
  unsigned ErrorCount = 0;
  bool HitErrorLimit = false;
  bool HadError = false;
};

static std::string getVersionString() {
  return std::string("LLVM Itanium(R) Assembler (llvm-ias), LLVM version ") +
         LLVM_VERSION_STRING;
}

static void printHelp(raw_ostream &OS, StringRef ProgName) {
  OS << getVersionString() << "\n\n";
  OS << "Usage: " << ProgName << " [options] <source_file>\n\n";
  OS << "File handling:\n"
     << "  -F <OMF>                Object module format: ELF32 | ELF64 | COFF32 | COFF32_PLUS\n"
#ifdef _WIN32
     << "                          (default: COFF32_PLUS)\n"
#else
     << "                          (default: ELF64)\n"
#endif
     << "  -o <fname>              Output object file name\n"
     << "  -I <dir>                Add directory to include search path (repeatable)\n\n"
     << "Errors / warnings handling:\n"
     << "  -e <fname>              Redirect diagnostics to file <fname>\n"
     << "  -E <max_num>            Stop emitting errors after <max_num> errors\n"
     << "  -W <0|1|2|3|4|x>        Warning level (0=off, 1..4=verbosity, x=warnings as errors)\n"
     << "  -N w32                  Suppress -M ilp32 overflow warnings\n\n"
     << "Compilation / ABI model:\n"
     << "  -A <arch>               Target processor: itanium, itanium1, merced, itanium2,\n"
     << "                          mckinley, madison, montecito, montvale, tukwila, poulson, kittson\n"
     << "  -M <model>              Data/ABI model (repeatable): ilp32, ilp64, lp64, p64,\n"
     << "                          le, be, rfp, const_gp, no_plabel\n"
     << "  -p 32                   Backward compatibility option\n"
     << "  -d debug                Emit DWARF debug information for executable code\n\n"
     << "Miscellaneous:\n"
     << "  -h, -H, --help          Print this help message and exit\n"
     << "  -V                      Print signon message\n"
     << "  -v, --version           Print version information and exit\n"
     << "  -N <opt>                Assembler behavior flags (repeatable): so, pi, us,\n"
     << "                          close_fcalls, keep_temp, rc, w32\n"
     << "  -Q <y|n>                Emit assembler version string to .comment section\n"
     << "  -a indirect=<exit|labels>\n"
     << "                          Indirect branch annotation mode for DV checking\n"
     << "  -f <rfi|ldf_check>      Processor errata workarounds\n\n"
     << "Extensions:\n"
     << "  -X <ext>                Extensions (repeatable): explicit, vral, unwind\n\n"
     << "Statistics:\n"
     << "  -S nops                 Print NOP insertion statistics on completion\n";
}

static void handleDiagnostic(const SMDiagnostic &Diag, void *Context) {
  auto &State = *static_cast<DiagState *>(Context);
  if (State.HitErrorLimit)
    return;

  SourceMgr::DiagKind Kind = Diag.getKind();
  if (Kind == SourceMgr::DK_Warning) {
    if (State.SuppressWarnings)
      return;
    if (State.WarningsAsErrors)
      Kind = SourceMgr::DK_Error;
  }

  if (Kind == SourceMgr::DK_Error) {
    State.HadError = true;
    if (State.MaxErrors > 0 && State.ErrorCount >= State.MaxErrors) {
      State.HitErrorLimit = true;
      *State.OS << "error: maximum error limit (" << State.MaxErrors
                << ") reached; suppressing further diagnostics\n";
      return;
    }
    ++State.ErrorCount;
  }

  if (Kind == SourceMgr::DK_Error && Diag.getKind() == SourceMgr::DK_Warning) {
    SMDiagnostic Promoted(Diag.getFilename(), SourceMgr::DK_Error,
                          Diag.getMessage());
    Promoted.print(nullptr, *State.OS, State.ShowColors);
    return;
  }
  Diag.print(nullptr, *State.OS, State.ShowColors);
}

static bool isValueTakingFlag(char Flag) {
  switch (Flag) {
  case 'F':
  case 'o':
  case 'I':
  case 'e':
  case 'E':
  case 'W':
  case 'M':
  case 'A':
  case 'p':
  case 'd':
  case 'N':
  case 'Q':
  case 'a':
  case 'f':
  case 'X':
  case 'S':
    return true;
  default:
    return false;
  }
}

static bool isSlashOption(StringRef Arg) {
  if (!Arg.starts_with("/") || Arg.size() < 2)
    return false;
  char Flag = Arg[1];
  // Separate single-letter slash flags (e.g. `/N so`, `/I dir`, `/A itanium2`,
  // `/d debug`, `/o out.obj`, `/F COFF32_PLUS`, `/V`, `/h`, `/?`).
  if (Arg.size() == 2) {
    return isValueTakingFlag(Flag) || Flag == '?' || Flag == 'h' ||
           Flag == 'H' || Flag == 'v' || Flag == 'V';
  }
  // Joined slash flags: validate enumerated flag values explicitly so POSIX
  // paths such as `/foo.s`, `/asm.s`, `/p.s`, or `/dev/stdin` are never
  // misclassified as options.
  StringRef Rest = Arg.drop_front(2);
  switch (Flag) {
  case 'F':
    return Rest.equals_insensitive("elf32") ||
           Rest.equals_insensitive("elf64") ||
           Rest.equals_insensitive("coff32") ||
           Rest.equals_insensitive("coff32_plus");
  case 'E':
    return !Rest.empty() &&
           llvm::all_of(Rest, [](char C) { return C >= '0' && C <= '9'; });
  case 'W':
    return Rest.size() == 1 && ((Rest[0] >= '0' && Rest[0] <= '4') ||
                                Rest[0] == 'x' || Rest[0] == 'X');
  case 'M':
    return Rest.equals_insensitive("ilp32") ||
           Rest.equals_insensitive("ilp64") ||
           Rest.equals_insensitive("lp64") || Rest.equals_insensitive("p64") ||
           Rest.equals_insensitive("le") || Rest.equals_insensitive("be") ||
           Rest.equals_insensitive("rfp") ||
           Rest.equals_insensitive("const_gp") ||
           Rest.equals_insensitive("no_plabel");
  case 'A':
    return Rest.equals_insensitive("itanium") ||
           Rest.equals_insensitive("itanium1") ||
           Rest.equals_insensitive("merced") ||
           Rest.equals_insensitive("itanium2") ||
           Rest.equals_insensitive("mckinley") ||
           Rest.equals_insensitive("madison") ||
           Rest.equals_insensitive("montecito") ||
           Rest.equals_insensitive("montvale") ||
           Rest.equals_insensitive("itanium2-p9000") ||
           Rest.equals_insensitive("tukwila") ||
           Rest.equals_insensitive("poulson") ||
           Rest.equals_insensitive("kittson") ||
           Rest.equals_insensitive("generic");
  case 'p':
    return Rest == "32";
  case 'd':
    return Rest.equals_insensitive("debug") ||
           Rest.equals_insensitive("line") || Rest.equals_insensitive("all");
  case 'N':
    return Rest.equals_insensitive("so") || Rest.equals_insensitive("pi") ||
           Rest.equals_insensitive("us") ||
           Rest.equals_insensitive("close_fcalls") ||
           Rest.equals_insensitive("keep_temp") ||
           Rest.equals_insensitive("rc") || Rest.equals_insensitive("w32");
  case 'Q':
    return Rest.equals_insensitive("y") || Rest.equals_insensitive("n");
  case 'a':
    return Rest.equals_insensitive("indirect=exit") ||
           Rest.equals_insensitive("indirect=labels");
  case 'f':
    return Rest.equals_insensitive("rfi") ||
           Rest.equals_insensitive("ldf_check");
  case 'X':
    return Rest.equals_insensitive("explicit") ||
           Rest.equals_insensitive("vral") || Rest.equals_insensitive("unwind");
  case 'S':
    return Rest.equals_insensitive("nops");
  case 'I':
  case 'o':
  case 'e':
#ifdef _WIN32
    return true;
#else
    if (sys::fs::exists(Arg) || Arg.ends_with_insensitive(".s") ||
        Arg.ends_with_insensitive(".asm"))
      return false;
    return true;
#endif
  default:
    return false;
  }
}

static std::string preScanErrorFile(ArrayRef<const char *> Args) {
  std::string ErrFile;
  for (size_t I = 0; I < Args.size(); ++I) {
    StringRef Arg = Args[I];
    if (Arg == "--")
      break;
    if ((Arg == "-e" || Arg == "/e") && I + 1 < Args.size()) {
      ErrFile = Args[++I];
      continue;
    }
    if (Arg.starts_with("-e") && Arg.size() > 2) {
      ErrFile = Arg.drop_front(2).str();
      continue;
    }
    if (isSlashOption(Arg) && Arg[1] == 'e' && Arg.size() > 2) {
      ErrFile = Arg.drop_front(2).str();
      continue;
    }
    // Skip separate values of other value-taking flags so `-o -e` or
    // `-o /efoo.obj` is never misinterpreted as an error file path.
    if (Arg.size() == 2 && (Arg[0] == '-' || Arg[0] == '/') &&
        isValueTakingFlag(Arg[1]) && I + 1 < Args.size()) {
      ++I;
    }
  }
  return ErrFile;
}

static bool extractOptValue(ArrayRef<const char *> Args, size_t &I,
                            StringRef Arg, size_t PrefixLen,
                            StringRef &OutVal, raw_ostream &ErrOS,
                            StringRef ProgName) {
  if (Arg.size() > PrefixLen) {
    OutVal = Arg.drop_front(PrefixLen);
    return true;
  }
  if (I + 1 >= Args.size()) {
    WithColor::error(ErrOS, ProgName)
        << "missing argument to '" << Arg << "'\n";
    return false;
  }
  OutVal = Args[++I];
  return true;
}

static bool parseCommandLine(ArrayRef<const char *> Args, StringRef ProgName,
                             IASOptions &Opts, raw_ostream &ErrOS) {
  bool PositionalOnly = false;
  for (size_t I = 0; I < Args.size(); ++I) {
    StringRef Arg = Args[I];
    bool IsOpt = !PositionalOnly &&
                 ((Arg.starts_with("-") && Arg != "-") || isSlashOption(Arg));
    if (!IsOpt) {
      if (!Opts.InputFilename.empty()) {
        WithColor::error(ErrOS, ProgName)
            << "multiple input files are not supported ('" << Arg << "')\n";
        return false;
      }
      Opts.InputFilename = Arg.str();
      continue;
    }

    if (Arg == "--") {
      PositionalOnly = true;
      continue;
    }
    if (Arg == "-h" || Arg == "-H" || Arg == "--help" || Arg == "-?" ||
        Arg == "/h" || Arg == "/H" || Arg == "/?") {
      Opts.ShowHelp = true;
      continue;
    }
    if (Arg == "-v" || Arg == "--version" || Arg == "/v") {
      Opts.ShowVersion = true;
      continue;
    }
    if (Arg == "-V" || Arg == "/V") {
      Opts.ShowSignon = true;
      continue;
    }

    char Flag = Arg[1];
    StringRef Val;
    switch (Flag) {
    case 'F': {
      if (!extractOptValue(Args, I, Arg, 2, Val, ErrOS, ProgName))
        return false;
      std::string Upper = Val.upper();
      if (Upper == "ELF32")
        Opts.OMF = OMFKind::ELF32;
      else if (Upper == "ELF64")
        Opts.OMF = OMFKind::ELF64;
      else if (Upper == "COFF32")
        Opts.OMF = OMFKind::COFF32;
      else if (Upper == "COFF32_PLUS")
        Opts.OMF = OMFKind::COFF32_PLUS;
      else {
        WithColor::error(ErrOS, ProgName)
            << "invalid object module format '" << Val
            << "' (expected ELF32, ELF64, COFF32, or COFF32_PLUS)\n";
        return false;
      }
      break;
    }
    case 'o':
      if (!extractOptValue(Args, I, Arg, 2, Val, ErrOS, ProgName))
        return false;
      Opts.OutputFilename = Val.str();
      break;
    case 'I':
      if (!extractOptValue(Args, I, Arg, 2, Val, ErrOS, ProgName))
        return false;
      Opts.IncludeDirs.push_back(Val.str());
      break;
    case 'e':
      if (!extractOptValue(Args, I, Arg, 2, Val, ErrOS, ProgName))
        return false;
      Opts.ErrorFile = Val.str();
      break;
    case 'E': {
      if (!extractOptValue(Args, I, Arg, 2, Val, ErrOS, ProgName))
        return false;
      unsigned Num = 0;
      if (Val.getAsInteger(10, Num) || Num == 0) {
        WithColor::error(ErrOS, ProgName)
            << "invalid error limit '" << Val << "' for '-E'\n";
        return false;
      }
      Opts.MaxErrors = Num;
      break;
    }
    case 'W': {
      if (!extractOptValue(Args, I, Arg, 2, Val, ErrOS, ProgName))
        return false;
      if (Val == "x" || Val == "X") {
        Opts.WarningsAsErrors = true;
      } else if (Val.size() == 1 && Val[0] >= '0' && Val[0] <= '4') {
        Opts.WarningLevel = static_cast<unsigned>(Val[0] - '0');
      } else {
        WithColor::error(ErrOS, ProgName)
            << "invalid warning level '" << Val
            << "' (expected 0, 1, 2, 3, 4, or x)\n";
        return false;
      }
      break;
    }
    case 'A': {
      if (!extractOptValue(Args, I, Arg, 2, Val, ErrOS, ProgName))
        return false;
      std::string Arch = Val.lower();
      if (Arch == "itanium" || Arch == "itanium1" || Arch == "merced" ||
          Arch == "itanium2" || Arch == "mckinley" || Arch == "madison" ||
          Arch == "montecito" || Arch == "montvale" ||
          Arch == "itanium2-p9000" || Arch == "tukwila" || Arch == "poulson" ||
          Arch == "kittson" || Arch == "generic") {
        Opts.TargetArch = Arch;
      } else {
        WithColor::error(ErrOS, ProgName)
            << "unknown target architecture '-A " << Val << "'\n";
        return false;
      }
      break;
    }
    case 'M': {
      if (!extractOptValue(Args, I, Arg, 2, Val, ErrOS, ProgName))
        return false;
      std::string Model = Val.lower();
      if (Model == "ilp32") {
        Opts.IsILP32 = true;
      } else if (Model == "ilp64" || Model == "lp64" || Model == "p64") {
        Opts.IsILP32 = false;
      } else if (Model == "le") {
        Opts.IsBigEndian = false;
      } else if (Model == "be") {
        Opts.IsBigEndian = true;
      } else if (Model == "rfp") {
        Opts.ReducedFP = true;
      } else if (Model == "const_gp") {
        Opts.ConstGP = true;
      } else if (Model == "no_plabel") {
        Opts.NoPlabel = true;
      } else {
        WithColor::error(ErrOS, ProgName)
            << "unknown compilation model '-M " << Val << "'\n";
        return false;
      }
      break;
    }
    case 'p': {
      if (!extractOptValue(Args, I, Arg, 2, Val, ErrOS, ProgName))
        return false;
      if (Val != "32") {
        WithColor::error(ErrOS, ProgName)
            << "unsupported '-p' argument '" << Val << "' (expected 32)\n";
        return false;
      }
      break;
    }
    case 'd': {
      if (!extractOptValue(Args, I, Arg, 2, Val, ErrOS, ProgName))
        return false;
      std::string Kind = Val.lower();
      if (Kind == "debug" || Kind == "line" || Kind == "all") {
        Opts.EmitDebugInfo = true;
      } else {
        WithColor::error(ErrOS, ProgName)
            << "invalid debug option '-d " << Val << "' (expected debug)\n";
        return false;
      }
      break;
    }
    case 'N': {
      if (!extractOptValue(Args, I, Arg, 2, Val, ErrOS, ProgName))
        return false;
      std::string Opt = Val.lower();
      if (Opt == "so")
        Opts.SuppressSignon = true;
      else if (Opt == "pi")
        Opts.RejectPrivileged = true;
      else if (Opt == "us")
        Opts.AllowUnionImm = true;
      else if (Opt == "close_fcalls")
        Opts.CloseFCalls = true;
      else if (Opt == "keep_temp")
        Opts.KeepTempLabels = true;
      else if (Opt == "rc")
        Opts.SuppressReservedCR = true;
      else if (Opt == "w32")
        Opts.SuppressW32 = true;
      else {
        WithColor::error(ErrOS, ProgName)
            << "unknown '-N' option '" << Val << "'\n";
        return false;
      }
      break;
    }
    case 'Q': {
      if (!extractOptValue(Args, I, Arg, 2, Val, ErrOS, ProgName))
        return false;
      if (Val == "y" || Val == "Y")
        Opts.EmitComment = true;
      else if (Val == "n" || Val == "N")
        Opts.EmitComment = false;
      else {
        WithColor::error(ErrOS, ProgName)
            << "invalid '-Q' argument '" << Val << "' (expected y or n)\n";
        return false;
      }
      break;
    }
    case 'a': {
      if (!extractOptValue(Args, I, Arg, 2, Val, ErrOS, ProgName))
        return false;
      std::string Lower = Val.lower();
      if (Lower == "indirect=exit")
        Opts.IndirectBranchMode = "exit";
      else if (Lower == "indirect=labels")
        Opts.IndirectBranchMode = "labels";
      else {
        WithColor::error(ErrOS, ProgName)
            << "invalid '-a' annotation '" << Val
            << "' (expected indirect=exit or indirect=labels)\n";
        return false;
      }
      break;
    }
    case 'f': {
      if (!extractOptValue(Args, I, Arg, 2, Val, ErrOS, ProgName))
        return false;
      std::string Kind = Val.lower();
      if (Kind == "rfi")
        Opts.ErrataRFI = true;
      else if (Kind == "ldf_check")
        Opts.ErrataLdfCheck = true;
      else {
        WithColor::error(ErrOS, ProgName)
            << "unknown errata workaround '-f " << Val
            << "' (expected rfi or ldf_check)\n";
        return false;
      }
      break;
    }
    case 'X': {
      if (!extractOptValue(Args, I, Arg, 2, Val, ErrOS, ProgName))
        return false;
      std::string Ext = Val.lower();
      if (Ext == "explicit")
        Opts.StrictExplicit = true;
      else if (Ext == "vral")
        Opts.VRALMode = true;
      else if (Ext == "unwind")
        Opts.AutoUnwind = true;
      else {
        WithColor::error(ErrOS, ProgName)
            << "unknown extension '-X " << Val
            << "' (expected explicit, vral, or unwind)\n";
        return false;
      }
      break;
    }
    case 'S': {
      if (!extractOptValue(Args, I, Arg, 2, Val, ErrOS, ProgName))
        return false;
      if (Val.equals_insensitive("nops")) {
        Opts.PrintNopStats = true;
      } else {
        WithColor::error(ErrOS, ProgName)
            << "unknown statistics option '-S " << Val << "' (expected nops)\n";
        return false;
      }
      break;
    }
    default:
      WithColor::error(ErrOS, ProgName)
          << "unknown option '" << Arg << "' (use -h for help)\n";
      return false;
    }
  }
  return true;
}

static std::string buildIASLanguageString(const IASOptions &Opts,
                                          bool OutputIsStdout) {
  SmallVector<std::string, 12> Flags;
  if (Opts.RejectPrivileged)
    Flags.push_back("reject_priv");
  if (Opts.StrictExplicit)
    Flags.push_back("strict_explicit");
  if (Opts.AllowUnionImm)
    Flags.push_back("union_imm");
  if (Opts.SuppressReservedCR)
    Flags.push_back("no_rc");
  if (Opts.CloseFCalls)
    Flags.push_back("close_fcalls");
  if (Opts.SuppressW32)
    Flags.push_back("no_w32");
  if (Opts.IsILP32 || Opts.OMF == OMFKind::ELF32 || Opts.OMF == OMFKind::COFF32)
    Flags.push_back("ilp32");
  if (Opts.AutoUnwind)
    Flags.push_back("auto_unwind");
  if (Opts.VRALMode)
    Flags.push_back("vral");
  if (Opts.ErrataRFI)
    Flags.push_back("errata_rfi");
  if (Opts.ErrataLdfCheck)
    Flags.push_back("errata_ldf");
  if (Opts.PrintNopStats)
    Flags.push_back(OutputIsStdout ? "stats_nops_err" : "stats_nops");
  if (!Opts.IndirectBranchMode.empty())
    Flags.push_back("indirect=" + Opts.IndirectBranchMode);

  if (Flags.empty())
    return "ias";
  std::string Result = "ias:";
  for (size_t I = 0; I < Flags.size(); ++I) {
    if (I != 0)
      Result.push_back(',');
    Result += Flags[I];
  }
  return Result;
}

} // end anonymous namespace

int llvm_ias_main(int Argc, char **Argv, const ToolContext &) {
  StringRef ProgName = sys::path::filename(Argv[0]);

  llvm::InitializeAllTargetInfos();
  llvm::InitializeAllTargetMCs();
  llvm::InitializeAllAsmParsers();

  // Expand @responsefile arguments if provided.
  BumpPtrAllocator Alloc;
  SmallVector<const char *, 24> ExpandedArgv(Argv, Argv + Argc);
#ifdef _WIN32
  cl::ExpansionContext ECtx(Alloc, cl::TokenizeWindowsCommandLine);
#else
  cl::ExpansionContext ECtx(Alloc, cl::TokenizeGNUCommandLine);
#endif
  if (Error E = ECtx.expandResponseFiles(ExpandedArgv)) {
    WithColor::error(errs(), ProgName) << toString(std::move(E)) << '\n';
    return 1;
  }

  ArrayRef<const char *> ParsedArgv = ArrayRef(ExpandedArgv).drop_front();

  // Open custom diagnostic output file (`-e <fname>`) early so CLI parsing
  // diagnostics are also captured there.
  std::unique_ptr<raw_fd_ostream> DiagFile;
  raw_ostream *DiagOS = &errs();
  std::string PreErrFile = preScanErrorFile(ParsedArgv);
  if (!PreErrFile.empty()) {
    std::error_code EC;
    DiagFile =
        std::make_unique<raw_fd_ostream>(PreErrFile, EC, sys::fs::OF_Text);
    if (EC) {
      WithColor::error(errs(), ProgName)
          << PreErrFile << ": " << EC.message() << '\n';
      return 1;
    }
    DiagOS = DiagFile.get();
  }

  IASOptions Opts;
  if (!parseCommandLine(ParsedArgv, ProgName, Opts, *DiagOS))
    return 1;

  if (Opts.ShowHelp) {
    printHelp(outs(), ProgName);
    return 0;
  }

  if (Opts.ShowVersion) {
    outs() << getVersionString() << '\n';
    return 0;
  }

  // Determine default output filename from input stem and OMF.
  std::string OutputFilename = Opts.OutputFilename;
  if (OutputFilename.empty() && !Opts.InputFilename.empty()) {
    if (Opts.InputFilename == "-") {
      OutputFilename = "-";
    } else {
      SmallString<256> DefaultOut = sys::path::filename(Opts.InputFilename);
      sys::path::replace_extension(DefaultOut, Opts.isCOFF() ? "obj" : "o");
      OutputFilename = DefaultOut.str().str();
    }
  }
  bool OutputIsStdout = (OutputFilename == "-");

  if (Opts.ShowSignon && !Opts.SuppressSignon) {
    raw_ostream &BannerOS = OutputIsStdout ? errs() : outs();
    BannerOS << getVersionString() << '\n';
  }

  if (Opts.InputFilename.empty()) {
    if (Opts.ShowSignon)
      return 0;
    WithColor::error(*DiagOS, ProgName)
        << "no input file specified (use -h for help)\n";
    return 1;
  }

  if (Opts.IsBigEndian) {
    WithColor::error(*DiagOS, ProgName)
        << "big-endian mode ('-M be') is not supported by the IA-64 target\n";
    return 1;
  }

  if (Opts.OMF == OMFKind::ELF32) {
    WithColor::error(*DiagOS, ProgName)
        << "32-bit ELF ('-F ELF32') is not supported by the IA-64 target "
           "(use '-F ELF64')\n";
    return 1;
  }

  Triple TheTriple(Opts.isCOFF() ? "ia64-pc-windows-msvc"
                                 : "ia64-unknown-linux-gnu");
  std::string LookupErr;
  const Target *TheTarget = TargetRegistry::lookupTarget(TheTriple, LookupErr);
  if (!TheTarget) {
    WithColor::error(*DiagOS, ProgName) << LookupErr << '\n';
    return 1;
  }

  ErrorOr<std::unique_ptr<MemoryBuffer>> BufferOrErr =
      MemoryBuffer::getFileOrSTDIN(Opts.InputFilename, /*IsText=*/true);
  if (std::error_code EC = BufferOrErr.getError()) {
    WithColor::error(*DiagOS, ProgName)
        << Opts.InputFilename << ": " << EC.message() << '\n';
    return 1;
  }
  MemoryBuffer *Buffer = BufferOrErr->get();

  DiagState Diag;
  Diag.OS = DiagOS;
  Diag.ShowColors = (!DiagFile && DiagOS->has_colors());
  Diag.SuppressWarnings = (Opts.WarningLevel == 0);
  Diag.WarningsAsErrors = Opts.WarningsAsErrors;
  Diag.MaxErrors = Opts.MaxErrors;

  SourceMgr SrcMgr;
  SrcMgr.setDiagHandler(handleDiagnostic, &Diag);
  SrcMgr.AddNewSourceBuffer(std::move(*BufferOrErr), SMLoc());
  SrcMgr.setIncludeDirs(Opts.IncludeDirs);
  SrcMgr.setVirtualFileSystem(vfs::getRealFileSystem());

  MCTargetOptions MCOptions;
  MCOptions.AssemblyLanguage = buildIASLanguageString(Opts, OutputIsStdout);
  MCOptions.ABIName =
      (Opts.IsILP32 || Opts.OMF == OMFKind::ELF32 || Opts.OMF == OMFKind::COFF32)
          ? "ilp32"
          : "lp64";
  MCOptions.MCNoWarn = (Opts.WarningLevel == 0);
  MCOptions.MCFatalWarnings = Opts.WarningsAsErrors;
  MCOptions.MCSaveTempLabels = Opts.KeepTempLabels;
  MCOptions.IASSearchPaths = Opts.IncludeDirs;
  MCOptions.MCUseDwarfDirectory = MCTargetOptions::EnableDwarfDirectory;

  std::unique_ptr<MCRegisterInfo> MRI(TheTarget->createMCRegInfo(TheTriple));
  std::unique_ptr<MCAsmInfo> MAI(
      TheTarget->createMCAsmInfo(*MRI, TheTriple, MCOptions));
  std::unique_ptr<MCSubtargetInfo> STI(TheTarget->createMCSubtargetInfo(
      TheTriple, Opts.TargetArch, /*Features=*/""));
  std::unique_ptr<MCInstrInfo> MCII(TheTarget->createMCInstrInfo());
  if (!MRI || !MAI || !STI || !MCII) {
    WithColor::error(*DiagOS, ProgName)
        << "unable to initialize IA-64 target MC components\n";
    return 1;
  }

  MCContext Ctx(TheTriple, *MAI, *MRI, *STI, &SrcMgr);
  Ctx.setDiagnosticHandler([&Diag](const SMDiagnostic &SMD, bool,
                                   const SourceMgr &,
                                   std::vector<const MDNode *> &) {
    handleDiagnostic(SMD, &Diag);
  });

  std::unique_ptr<MCObjectFileInfo> MOFI(TheTarget->createMCObjectFileInfo(
      Ctx, /*PIC=*/false, /*LargeCodeModel=*/false));
  Ctx.setObjectFileInfo(MOFI.get());

  SmallString<128> CWD;
  if (!sys::fs::current_path(CWD))
    Ctx.setCompilationDir(CWD);
  if (Opts.InputFilename != "-")
    Ctx.setMainFileName(Opts.InputFilename);

  std::string ProducerStr = getVersionString();
  if (Opts.EmitDebugInfo) {
    Ctx.setGenDwarfForAssembly(true);
    Ctx.setDwarfVersion(4);
    Ctx.setDwarfDebugProducer(ProducerStr);
    Ctx.setGenDwarfRootFile(Opts.InputFilename, Buffer->getBuffer());
  }

  std::error_code OutEC;
  auto Out =
      std::make_unique<ToolOutputFile>(OutputFilename, OutEC, sys::fs::OF_None);
  if (OutEC) {
    WithColor::error(*DiagOS, ProgName)
        << OutputFilename << ": " << OutEC.message() << '\n';
    return 1;
  }

  std::unique_ptr<buffer_ostream> BOS;
  raw_pwrite_stream *OS = &Out->os();
  if (!Out->os().supportsSeeking()) {
    BOS = std::make_unique<buffer_ostream>(*OS);
    OS = BOS.get();
  }

  std::unique_ptr<MCCodeEmitter> CE(TheTarget->createMCCodeEmitter(*MCII, Ctx));
  std::unique_ptr<MCAsmBackend> MAB(
      TheTarget->createMCAsmBackend(*STI, *MRI, MCOptions));
  std::unique_ptr<MCObjectWriter> OW = MAB->createObjectWriter(*OS);
  std::unique_ptr<MCStreamer> Str(TheTarget->createMCObjectStreamer(
      TheTriple, Ctx, std::move(MAB), std::move(OW), std::move(CE), *STI));

  // Configure IA-64 ELF header e_flags from `-F` and `-M` model options.
  if (TheTriple.isOSBinFormatELF()) {
    auto *ELFStr = static_cast<MCELFStreamer *>(Str.get());
    ELFObjectWriter &W = ELFStr->getWriter();
    unsigned EFlags = W.getELFHeaderEFlags();
    if (Opts.IsILP32 || Opts.OMF == OMFKind::ELF32)
      EFlags &= ~ELF::EF_IA_64_ABI64;
    else
      EFlags |= ELF::EF_IA_64_ABI64;
    if (Opts.ReducedFP)
      EFlags |= ELF::EF_IA_64_REDUCEDFP;
    if (Opts.ConstGP)
      EFlags |= ELF::EF_IA_64_CONS_GP;
    if (Opts.NoPlabel)
      EFlags |= ELF::EF_IA_64_NOFUNCDESC_CONS_GP;
    W.setELFHeaderEFlags(EFlags);
  }

  std::unique_ptr<MCAsmParser> Parser(
      createMCAsmParser(SrcMgr, Ctx, *Str, *MAI));
  std::unique_ptr<MCTargetAsmParser> TAP(
      TheTarget->createMCAsmParser(*STI, *Parser, *MCII));
  if (!TAP) {
    WithColor::error(*DiagOS, ProgName)
        << "IA-64 target does not support assembly parsing\n";
    return 1;
  }
  Parser->setTargetParser(*TAP);

  // Initialize default `.text` section, emit `.comment` ident if `-Q y` was
  // requested, and let AsmParser::Run perform full finalization (including
  // undefined directional-label checks and Streamer->finish()).
  Str->initSections(*STI);
  if (Opts.EmitComment)
    Str->emitIdent(ProducerStr);

  bool Failed =
      Parser->Run(/*NoInitialTextSection=*/true, /*NoFinalize=*/false);
  if (Failed || Ctx.hadError() || Diag.HadError)
    return 1;

  Out->keep();
  return 0;
}
