//===-- llvm-armasm.cpp - Microsoft ARMASM-compatible assembler -*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Driver for llvm-armasm (32-bit ARM/Thumb-2) and llvm-armasm64 (ARM64/ARM64EC)
// built cleanly on MCArmAsmParser and standard LLVM MCStreamer pipelines.
//
//===----------------------------------------------------------------------===//

#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/MC/MCAsmBackend.h"
#include "llvm/MC/MCAsmInfo.h"
#include "llvm/MC/MCCodeEmitter.h"
#include "llvm/MC/MCContext.h"
#include "llvm/MC/MCInstPrinter.h"
#include "llvm/MC/MCInstrInfo.h"
#include "llvm/MC/MCObjectFileInfo.h"
#include "llvm/MC/MCObjectWriter.h"
#include "llvm/MC/MCParser/ArmAsmParser.h"
#include "llvm/MC/MCParser/MCTargetAsmParser.h"
#include "llvm/MC/MCRegisterInfo.h"
#include "llvm/MC/MCStreamer.h"
#include "llvm/MC/MCSubtargetInfo.h"
#include "llvm/MC/MCTargetOptions.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Option/Arg.h"
#include "llvm/Option/ArgList.h"
#include "llvm/Option/Option.h"
#include "llvm/Support/Driver.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/FormattedStream.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/StringSaver.h"
#include "llvm/Support/TargetSelect.h"
#include "llvm/Support/ToolOutputFile.h"
#include "llvm/Support/VirtualFileSystem.h"
#include "llvm/Support/WithColor.h"
#include "llvm/TargetParser/Triple.h"
#include <memory>
#include <string>
#include <vector>

using namespace llvm;
using namespace llvm::opt;

namespace {

enum ArmAsmOptFlags {
  arm32_only = (1 << 4),
  arm64_only = (1 << 5),
};

enum ID {
  OPT_INVALID = 0,
#define OPTION(...) LLVM_MAKE_OPT_ID(__VA_ARGS__),
#include "Opts.inc"
#undef OPTION
};

#define OPTTABLE_CODE
#include "Opts.inc"

class ArmAsmOptTable : public opt::OptTable {
public:
  ArmAsmOptTable() : opt::OptTable(optionTables(), /*IgnoreCase=*/true) {}
};

/// Expand `-via <file>` response files recursively, stripping `;` and `#`
/// comment lines and splitting whitespace/quoted tokens.
bool expandViaFiles(ArrayRef<const char *> InArgs,
                    SmallVectorImpl<const char *> &OutArgs, StringSaver &Saver,
                    StringRef ProgName, unsigned Depth = 0) {
  if (Depth > 16) {
    WithColor::error(errs(), ProgName)
        << "nested -via response files exceed maximum depth\n";
    return false;
  }

  for (size_t I = 0; I < InArgs.size(); ++I) {
    StringRef Arg(InArgs[I]);
    if ((Arg.equals_insensitive("-via") || Arg.equals_insensitive("/via")) &&
        I + 1 < InArgs.size()) {
      StringRef ViaPath(InArgs[++I]);
      ErrorOr<std::unique_ptr<MemoryBuffer>> Buf =
          MemoryBuffer::getFile(ViaPath);
      if (std::error_code EC = Buf.getError()) {
        WithColor::error(errs(), ProgName)
            << "cannot open -via file '" << ViaPath << "': " << EC.message()
            << "\n";
        return false;
      }

      SmallVector<const char *, 16> FileTokens;
      StringRef Content = (*Buf)->getBuffer();
      while (!Content.empty()) {
        size_t NL = Content.find('\n');
        StringRef Line =
            (NL == StringRef::npos) ? Content : Content.slice(0, NL);
        Content =
            (NL == StringRef::npos) ? StringRef() : Content.substr(NL + 1);
        Line = Line.trim();
        if (Line.empty() || Line.starts_with(';') || Line.starts_with('#'))
          continue;

        // Tokenize line honoring double quotes.
        size_t Pos = 0;
        while (Pos < Line.size()) {
          while (Pos < Line.size() &&
                 (Line[Pos] == ' ' || Line[Pos] == '\t'))
            ++Pos;
          if (Pos >= Line.size() || Line[Pos] == ';')
            break;
          std::string Tok;
          bool InQuote = false;
          while (Pos < Line.size()) {
            char C = Line[Pos];
            if (InQuote) {
              if (C == '"') {
                InQuote = false;
                ++Pos;
              } else {
                Tok.push_back(C);
                ++Pos;
              }
            } else if (C == '"') {
              InQuote = true;
              ++Pos;
            } else if (C == ' ' || C == '\t') {
              break;
            } else if (C == ';') {
              Pos = Line.size();
              break;
            } else {
              Tok.push_back(C);
              ++Pos;
            }
          }
          if (!Tok.empty())
            FileTokens.push_back(Saver.save(Tok).data());
        }
      }

      if (!expandViaFiles(FileTokens, OutArgs, Saver, ProgName, Depth + 1))
        return false;
      continue;
    }
    OutArgs.push_back(InArgs[I]);
  }
  return true;
}

std::unique_ptr<ToolOutputFile> getOutputStream(StringRef Path,
                                                StringRef ProgName) {
  std::error_code EC;
  auto Out = std::make_unique<ToolOutputFile>(Path, EC, sys::fs::OF_None);
  if (EC) {
    WithColor::error(errs(), ProgName) << EC.message() << '\n';
    return nullptr;
  }
  return Out;
}

} // namespace

int llvm_armasm_main(int Argc, char **Argv, const llvm::ToolContext &) {
  StringRef ProgName = sys::path::filename(Argv[0]);
  SmallString<64> Stem = sys::path::stem(ProgName);
  bool Is64BitTool = Stem.str().lower().find("64") != std::string::npos;

  llvm::InitializeAllTargetInfos();
  llvm::InitializeAllTargetMCs();
  llvm::InitializeAllAsmParsers();

  BumpPtrAllocator Alloc;
  StringSaver Saver(Alloc);
  SmallVector<const char *, 32> ExpandedArgs;
  if (!expandViaFiles(ArrayRef(Argv + 1, Argc - 1), ExpandedArgs, Saver,
                      ProgName))
    return 1;

  ArmAsmOptTable OptTable;
  unsigned MissingArgIndex = 0, MissingArgCount = 0;
  opt::InputArgList InputArgs =
      OptTable.ParseArgs(ExpandedArgs, MissingArgIndex, MissingArgCount);

  if (MissingArgCount) {
    WithColor::error(errs(), ProgName)
        << "argument to '" << InputArgs.getArgString(MissingArgIndex)
        << "' is missing\n";
    return 1;
  }

  for (auto *Arg : InputArgs.filtered(OPT_UNKNOWN)) {
    WithColor::error(errs(), ProgName)
        << "unrecognized option: '" << Arg->getAsString(InputArgs) << "'\n";
    return 1;
  }

  if (InputArgs.hasArg(OPT_help)) {
    std::string Usage =
        formatv("{0} [options] sourcefile [objectfile]", ProgName).str();
    OptTable.printHelp(outs(), Usage.c_str(),
                       Is64BitTool ? "LLVM ARM64 Macro Assembler"
                                   : "LLVM ARM Macro Assembler",
                       /*ShowHidden=*/false);
    return 0;
  }

  // Enforce architecture-specific CLI flags.
  if (Is64BitTool) {
    for (auto *Arg : InputArgs) {
      if (Arg->getOption().hasFlag(arm32_only)) {
        WithColor::error(errs(), ProgName)
            << "option '" << Arg->getSpelling()
            << "' is only valid for 32-bit llvm-armasm\n";
        return 1;
      }
    }
  } else {
    for (auto *Arg : InputArgs) {
      if (Arg->getOption().hasFlag(arm64_only)) {
        WithColor::error(errs(), ProgName)
            << "option '" << Arg->getSpelling()
            << "' is only valid for 64-bit llvm-armasm64\n";
        return 1;
      }
    }
  }

  // Collect positional arguments: <sourcefile> [<objectfile>].
  SmallVector<StringRef, 2> Positional;
  for (auto *Arg : InputArgs.filtered(OPT_INPUT))
    Positional.push_back(Arg->getValue());

  if (Positional.empty()) {
    WithColor::error(errs(), ProgName) << "no input file specified\n";
    return 1;
  }
  if (Positional.size() > 2) {
    WithColor::error(errs(), ProgName)
        << "too many positional arguments specified\n";
    return 1;
  }

  StringRef InputFilename = Positional[0];
  std::string OutputFilename;
  if (const Arg *OutArg = InputArgs.getLastArg(OPT_output_file))
    OutputFilename = OutArg->getValue();
  else if (Positional.size() == 2)
    OutputFilename = Positional[1].str();

  StringRef FileType = InputArgs.getLastArgValue(OPT_filetype, "obj");
  if (FileType != "obj" && FileType != "asm" && FileType != "null") {
    WithColor::error(errs(), ProgName)
        << "invalid -filetype value '" << FileType
        << "' (expected obj, asm, or null)\n";
    return 1;
  }

  if (OutputFilename.empty()) {
    if (FileType == "asm" || InputFilename == "-") {
      OutputFilename = "-";
    } else {
      SmallString<256> DefaultOut = sys::path::filename(InputFilename);
      sys::path::replace_extension(DefaultOut, ".obj");
      OutputFilename = DefaultOut.str().str();
    }
  }

  // Resolve target machine and triple.
  ArmAsmParserOptions ParserOpts;
  ParserOpts.Is64Bit = Is64BitTool;
  ParserOpts.Machine =
      Is64BitTool ? ArmAsmMachine::ARM64 : ArmAsmMachine::ARM;

  if (const Arg *MachArg = InputArgs.getLastArg(OPT_machine)) {
    StringRef M = MachArg->getValue();
    if (Is64BitTool) {
      if (M.equals_insensitive("ARM64"))
        ParserOpts.Machine = ArmAsmMachine::ARM64;
      else if (M.equals_insensitive("ARM64EC"))
        ParserOpts.Machine = ArmAsmMachine::ARM64EC;
      else {
        WithColor::error(errs(), ProgName)
            << "invalid -machine value '" << M
            << "' for llvm-armasm64 (expected ARM64 or ARM64EC)\n";
        return 1;
      }
    } else {
      if (M.equals_insensitive("ARM"))
        ParserOpts.Machine = ArmAsmMachine::ARM;
      else if (M.equals_insensitive("THUMB"))
        ParserOpts.Machine = ArmAsmMachine::THUMB;
      else if (M.equals_insensitive("ARMCE"))
        ParserOpts.Machine = ArmAsmMachine::ARMCE;
      else {
        WithColor::error(errs(), ProgName)
            << "invalid -machine value '" << M
            << "' for llvm-armasm (expected ARM, THUMB, or ARMCE)\n";
        return 1;
      }
    }
  }

  if (!Is64BitTool) {
    if (const Arg *ModeArg = InputArgs.getLastArg(OPT_thumb16, OPT_arm32))
      ParserOpts.UseArmMode = ModeArg->getOption().matches(OPT_arm32);
    else if (ParserOpts.Machine == ArmAsmMachine::ARMCE)
      ParserOpts.UseArmMode = true;
    ParserOpts.OldIT = InputArgs.hasArg(OPT_oldit);
    ParserOpts.CoffThumb2Only = InputArgs.hasArg(OPT_coff_thumb2_only);
  }

  ParserOpts.NoEsc = InputArgs.hasArg(OPT_noesc);
  ParserOpts.NoWarn = InputArgs.hasArg(OPT_nowarn);
  ParserOpts.WarningsAsErrors = InputArgs.hasArg(OPT_fatal_warnings);
  ParserOpts.DebugInfo = InputArgs.hasArg(OPT_debug_info);
  if (const Arg *GH = InputArgs.getLastArg(OPT_debug_hash)) {
    StringRef H = GH->getValue();
    if (H.equals_insensitive("SHA1"))
      ParserOpts.DebugHash = ArmAsmDebugHash::SHA1;
    else if (H.equals_insensitive("SHA_256") || H.equals_insensitive("SHA256"))
      ParserOpts.DebugHash = ArmAsmDebugHash::SHA256;
    else if (H.equals_insensitive("MD5"))
      ParserOpts.DebugHash = ArmAsmDebugHash::MD5;
    else {
      WithColor::error(errs(), ProgName)
          << "invalid -gh: hash algorithm '" << H
          << "' (expected SHA_256, SHA1, or MD5)\n";
      return 1;
    }
  }
  if (const Arg *GuardArg =
          InputArgs.getLastArg(OPT_guard_ehcont, OPT_guard_ehcont_off))
    ParserOpts.GuardEHCont =
        GuardArg->getOption().matches(OPT_guard_ehcont);

  for (auto *Arg : InputArgs.filtered(OPT_ignore_warn)) {
    SmallVector<StringRef, 4> Parts;
    StringRef(Arg->getValue()).split(Parts, ',', -1, /*KeepEmpty=*/false);
    for (StringRef P : Parts) {
      P = P.trim();
      if (P.starts_with_insensitive("A"))
        P = P.drop_front();
      unsigned Num = 0;
      if (P.getAsInteger(10, Num)) {
        WithColor::error(errs(), ProgName)
            << "invalid warning number in -ignore: '" << P << "'\n";
        return 1;
      }
      ParserOpts.IgnoredWarnings.push_back(Num);
    }
  }

  for (auto *Arg : InputArgs.filtered(OPT_include_path)) {
    SmallVector<StringRef, 4> Dirs;
    StringRef(Arg->getValue()).split(Dirs, ';', -1, /*KeepEmpty=*/false);
    for (StringRef D : Dirs)
      ParserOpts.IncludeDirs.push_back(D.str());
  }

  for (auto *Arg : InputArgs.filtered(OPT_predefine))
    ParserOpts.Predefines.push_back(Arg->getValue());

  for (auto *Arg : InputArgs.filtered(OPT_func_override)) {
    StringRef Fn = Arg->getValue();
    if (Fn.empty()) {
      WithColor::error(errs(), ProgName)
          << "argument to '-funcOverride:' cannot be empty\n";
      return 1;
    }
    ParserOpts.FuncOverrides.push_back(Fn.str());
  }

  if (const Arg *SL = InputArgs.getLastArg(OPT_sourcelink)) {
    StringRef SLPath = SL->getValue();
    if (SLPath.empty() || !sys::fs::exists(SLPath)) {
      WithColor::error(errs(), ProgName)
          << "cannot open sourcelink file '" << SLPath << "'\n";
      return 1;
    }
    ParserOpts.SourceLinkFile = SLPath.str();
  }

  if (const Arg *EF = InputArgs.getLastArg(OPT_errors_file))
    ParserOpts.ErrorFile = EF->getValue();

  ParserOpts.InputFilename = InputFilename.str();
  ParserOpts.ObjectFilename = OutputFilename;
  {
    std::string CmdLine;
    for (int I = 0; I < Argc; ++I) {
      if (I)
        CmdLine.push_back(' ');
      CmdLine.append(Argv[I]);
    }
    ParserOpts.CommandLine = std::move(CmdLine);
  }

  // Select LLVM triple, target features, and COFF machine type cleanly.
  std::string TripleStr;
  std::string Features;
  uint16_t COFFMachineOverride = 0;
  switch (ParserOpts.Machine) {
  case ArmAsmMachine::ARM64:
    TripleStr = "aarch64-pc-windows-msvc";
    Features = "+v8.2a,+fullfp16,+dotprod,+crc,+crypto,+lse,+rdm,+rcpc,+sve,+sve2";
    break;
  case ArmAsmMachine::ARM64EC:
    TripleStr = "arm64ec-pc-windows-msvc";
    Features = "+v8.2a,+fullfp16,+dotprod,+crc,+crypto,+lse,+rdm,+rcpc,+sve,+sve2";
    break;
  case ArmAsmMachine::ARM:
    TripleStr = ParserOpts.UseArmMode ? "armv7-pc-windows-msvc"
                                      : "thumbv7-pc-windows-msvc";
    Features = ParserOpts.CoffThumb2Only ? "+v7,+neon,+vfp3,+noarm"
                                         : "+v7,+neon,+vfp3,-noarm";
    break;
  case ArmAsmMachine::THUMB:
    TripleStr = ParserOpts.UseArmMode ? "armv7-pc-windows-msvc"
                                      : "thumbv7-pc-windows-msvc";
    Features = ParserOpts.CoffThumb2Only ? "+v7,+neon,+vfp3,+noarm"
                                         : "+v7,+neon,+vfp3,-noarm";
    COFFMachineOverride = COFF::IMAGE_FILE_MACHINE_THUMB;
    break;
  case ArmAsmMachine::ARMCE:
    TripleStr = ParserOpts.UseArmMode ? "armv7-pc-windows-msvc"
                                      : "thumbv7-pc-windows-msvc";
    Features = ParserOpts.CoffThumb2Only ? "+v7,+neon,+vfp3,+noarm"
                                         : "+v7,+neon,+vfp3,-noarm";
    COFFMachineOverride = COFF::IMAGE_FILE_MACHINE_ARM;
    break;
  }

  Triple TheTriple(Triple::normalize(TripleStr));
  std::string Error;
  const Target *TheTarget = TargetRegistry::lookupTarget("", TheTriple, Error);
  if (!TheTarget) {
    WithColor::error(errs(), ProgName) << Error << "\n";
    return 1;
  }

  ErrorOr<std::unique_ptr<MemoryBuffer>> BufferPtr =
      MemoryBuffer::getFileOrSTDIN(InputFilename);
  if (std::error_code EC = BufferPtr.getError()) {
    WithColor::error(errs(), ProgName)
        << InputFilename << ": " << EC.message() << '\n';
    return 1;
  }

  SourceMgr SrcMgr;
  SrcMgr.AddNewSourceBuffer(std::move(*BufferPtr), SMLoc());
  std::vector<std::string> IncDirs(ParserOpts.IncludeDirs.begin(),
                                   ParserOpts.IncludeDirs.end());
  SrcMgr.setIncludeDirs(IncDirs);
  SrcMgr.setVirtualFileSystem(vfs::getRealFileSystem());

  MCTargetOptions MCOptions;
  MCOptions.MCFatalWarnings = ParserOpts.WarningsAsErrors;
  MCOptions.AsmVerbose = true;
  MCOptions.COFFMachine = COFFMachineOverride;

  std::unique_ptr<MCRegisterInfo> MRI(TheTarget->createMCRegInfo(TheTriple));
  std::unique_ptr<MCAsmInfo> MAI(
      TheTarget->createMCAsmInfo(*MRI, TheTriple, MCOptions));
  std::unique_ptr<MCSubtargetInfo> STI(
      TheTarget->createMCSubtargetInfo(TheTriple, /*CPU=*/"", Features));
  std::unique_ptr<MCInstrInfo> MCII(TheTarget->createMCInstrInfo());
  if (!MRI || !MAI || !STI || !MCII) {
    WithColor::error(errs(), ProgName)
        << "unable to initialize target MC components\n";
    return 1;
  }

  MCContext Ctx(TheTriple, *MAI, *MRI, *STI, &SrcMgr);
  std::unique_ptr<MCObjectFileInfo> MOFI(TheTarget->createMCObjectFileInfo(
      Ctx, /*PIC=*/false, /*LargeCodeModel=*/false));
  Ctx.setObjectFileInfo(MOFI.get());

  SmallString<128> CWD;
  if (!sys::fs::current_path(CWD))
    Ctx.setCompilationDir(CWD);
  Ctx.setMainFileName(InputFilename);

  std::unique_ptr<ToolOutputFile> Out;
  if (FileType != "null") {
    Out = getOutputStream(OutputFilename, ProgName);
    if (!Out)
      return 1;
  }

  std::unique_ptr<buffer_ostream> BOS;
  std::unique_ptr<MCStreamer> Str;

  if (FileType == "asm") {
    std::unique_ptr<MCInstPrinter> IP(TheTarget->createMCInstPrinter(
        TheTriple, MAI->getAssemblerDialect(), *MAI, *MCII, *MRI));
    if (!IP) {
      WithColor::error(errs(), ProgName)
          << "unable to create instruction printer for target\n";
      return 1;
    }
    std::unique_ptr<MCAsmBackend> MAB(
        TheTarget->createMCAsmBackend(*STI, *MRI, MCOptions));
    auto FOut = std::make_unique<formatted_raw_ostream>(Out->os());
    Str.reset(TheTarget->createAsmStreamer(Ctx, std::move(FOut), std::move(IP),
                                           /*CE=*/nullptr, std::move(MAB)));
  } else if (FileType == "null") {
    Str.reset(TheTarget->createNullStreamer(Ctx));
  } else {
    raw_pwrite_stream *OS = &Out->os();
    if (!Out->os().supportsSeeking()) {
      BOS = std::make_unique<buffer_ostream>(Out->os());
      OS = BOS.get();
    }
    std::unique_ptr<MCCodeEmitter> CE(TheTarget->createMCCodeEmitter(*MCII, Ctx));
    std::unique_ptr<MCAsmBackend> MAB(
        TheTarget->createMCAsmBackend(*STI, *MRI, MCOptions));
    std::unique_ptr<MCObjectWriter> OW = MAB->createObjectWriter(*OS);
    Str.reset(TheTarget->createMCObjectStreamer(
        TheTriple, Ctx, std::move(MAB), std::move(OW), std::move(CE), *STI));
  }

  std::unique_ptr<MCArmAsmParser> Parser(
      createMCArmAsmParser(SrcMgr, Ctx, *Str, *MAI, ParserOpts, MCII.get()));
  std::unique_ptr<MCTargetAsmParser> TAP(
      TheTarget->createMCAsmParser(*STI, *Parser, *MCII));
  if (!TAP) {
    WithColor::error(errs(), ProgName)
        << "target does not support assembly parsing\n";
    return 1;
  }
  Parser->setTargetParser(*TAP);

  bool HadError = Parser->Run(/*NoInitialTextSection=*/true);
  if (!HadError && Out)
    Out->keep();

  return HadError ? 1 : 0;
}
