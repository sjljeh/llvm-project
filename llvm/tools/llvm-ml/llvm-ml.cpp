//===-- llvm-ml.cpp - masm-compatible assembler -----------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// A simple driver around MasmParser; based on llvm-mc.
//
//===----------------------------------------------------------------------===//

#include "llvm/ADT/StringSwitch.h"
#include "llvm/MC/MCAsmBackend.h"
#include "llvm/MC/MCAsmInfo.h"
#include "llvm/MC/MCCodeEmitter.h"
#include "llvm/MC/MCContext.h"
#include "llvm/MC/MCInstPrinter.h"
#include "llvm/MC/MCInstrInfo.h"
#include "llvm/MC/MCObjectFileInfo.h"
#include "llvm/MC/MCObjectWriter.h"
#include "llvm/MC/MCParser/AsmLexer.h"
#include "llvm/MC/MCParser/MCTargetAsmParser.h"
#include "llvm/MC/MCParser/MasmParser.h"
#include "llvm/MC/MCRegisterInfo.h"
#include "llvm/MC/MCStreamer.h"
#include "llvm/MC/MCSubtargetInfo.h"
#include "llvm/MC/MCSymbol.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Option/Arg.h"
#include "llvm/Option/ArgList.h"
#include "llvm/Option/Option.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/Compression.h"
#include "llvm/Support/Driver.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/FormattedStream.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/Process.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/StringSaver.h"
#include "llvm/Support/TargetSelect.h"
#include "llvm/Support/ToolOutputFile.h"
#include "llvm/Support/VirtualFileSystem.h"
#include "llvm/Support/WithColor.h"
#include "llvm/TargetParser/Host.h"
#include <ctime>
#include <optional>

using namespace llvm;
using namespace llvm::opt;

namespace {

enum ID {
  OPT_INVALID = 0, // This is not an option ID.
#define OPTION(...) LLVM_MAKE_OPT_ID(__VA_ARGS__),
#include "Opts.inc"
#undef OPTION
};

#define OPTTABLE_CODE
#include "Opts.inc"

class MLOptTable : public opt::OptTable {
public:
  MLOptTable() : opt::OptTable(optionTables(), /*IgnoreCase=*/false) {}
};
} // namespace

static Triple GetTriple(StringRef ProgName, opt::InputArgList &Args) {
  // Figure out the target triple.
  StringRef DefaultBitness = "32";
  SmallString<255> Program = ProgName;
  sys::path::replace_extension(Program, "");
  if (Program.ends_with("ml64"))
    DefaultBitness = "64";

  StringRef TripleName =
      StringSwitch<StringRef>(Args.getLastArgValue(OPT_bitness, DefaultBitness))
          .Case("32", "i386-pc-windows")
          .Case("64", "x86_64-pc-windows")
          .Default("");
  return Triple(Triple::normalize(TripleName));
}

static std::unique_ptr<ToolOutputFile> GetOutputStream(StringRef Path) {
  std::error_code EC;
  auto Out = std::make_unique<ToolOutputFile>(Path, EC, sys::fs::OF_None);
  if (EC) {
    WithColor::error() << EC.message() << '\n';
    return nullptr;
  }

  return Out;
}

static int AsLexInput(SourceMgr &SrcMgr, MCAsmInfo &MAI, raw_ostream &OS) {
  AsmLexer Lexer(MAI);
  Lexer.setBuffer(SrcMgr.getMemoryBuffer(SrcMgr.getMainFileID())->getBuffer());
  Lexer.setLexMasmIntegers(true);
  Lexer.useMasmDefaultRadix(true);
  Lexer.setLexMasmHexFloats(true);
  Lexer.setLexMasmStrings(true);

  bool Error = false;
  while (Lexer.Lex().isNot(AsmToken::Eof)) {
    Lexer.getTok().dump(OS);
    OS << "\n";
    if (Lexer.getTok().getKind() == AsmToken::Error)
      Error = true;
  }

  return Error;
}

static int AssembleInput(StringRef ProgName, StringRef ToolName,
                         StringRef ObjectFilename, const Target *TheTarget,
                         SourceMgr &SrcMgr, MCContext &Ctx, MCStreamer &Str,
                         MCAsmInfo &MAI, MCSubtargetInfo &STI,
                         MCInstrInfo &MCII, MCTargetOptions &MCOptions,
                         const opt::ArgList &InputArgs) {
  struct tm TM;
  time_t Timestamp;
  if (InputArgs.hasArg(OPT_timestamp)) {
    StringRef TimestampStr = InputArgs.getLastArgValue(OPT_timestamp);
    int64_t IntTimestamp;
    if (TimestampStr.getAsInteger(10, IntTimestamp)) {
      WithColor::error(errs(), ProgName)
          << "invalid timestamp '" << TimestampStr
          << "'; must be expressed in seconds since the UNIX epoch.\n";
      return 1;
    }
    Timestamp = IntTimestamp;
  } else {
    Timestamp = time(nullptr);
  }
  if (InputArgs.hasArg(OPT_utc)) {
    // Not thread-safe.
    TM = *gmtime(&Timestamp);
  } else {
    // Not thread-safe.
    TM = *localtime(&Timestamp);
  }

  MasmParserOptions MasmOpts;
  if (const Arg *CaseArg = InputArgs.getLastArg(OPT_preserve_identifier_case,
                                                OPT_uppercase_identifiers,
                                                OPT_preserve_extern_case)) {
    if (CaseArg->getOption().matches(OPT_preserve_identifier_case)) {
      MasmOpts.CaseMap = MasmCaseMap::None;
    } else if (CaseArg->getOption().matches(OPT_uppercase_identifiers)) {
      MasmOpts.CaseMap = MasmCaseMap::All;
    } else {
      MasmOpts.CaseMap = MasmCaseMap::NotPublic;
    }
  }
  if (const Arg *CCArg = InputArgs.getLastArg(
          OPT_c_conventions, OPT_pascal_conventions, OPT_stdcall_conventions)) {
    if (CCArg->getOption().matches(OPT_c_conventions))
      MasmOpts.DefaultCallingConv = MasmCallingConv::C;
    else if (CCArg->getOption().matches(OPT_pascal_conventions))
      MasmOpts.DefaultCallingConv = MasmCallingConv::Pascal;
    else
      MasmOpts.DefaultCallingConv = MasmCallingConv::Stdcall;
  }
  if (const Arg *PackArg = InputArgs.getLastArg(OPT_structure_packing)) {
    StringRef Val = PackArg->getValue();
    unsigned Pack = 1;
    if (!Val.empty()) {
      if (Val.getAsInteger(10, Pack) ||
          (Pack != 1 && Pack != 2 && Pack != 4 && Pack != 8 && Pack != 16)) {
        WithColor::error(errs(), ProgName)
            << "invalid /Zp packing alignment '" << Val
            << "'; expected 1, 2, 4, 8, or 16\n";
        return 1;
      }
    }
    MasmOpts.StructPacking = Pack;
  }
  if (InputArgs.getLastArgValue(OPT_filetype, "obj") == "obj") {
    MasmOpts.DebugInfo = MasmDebugInfoKind::None;
    if (InputArgs.hasArg(OPT_codeview_info))
      MasmOpts.DebugInfo = MasmDebugInfoKind::Full;
    else if (InputArgs.hasArg(OPT_line_number_info))
      MasmOpts.DebugInfo = MasmDebugInfoKind::LineTablesOnly;
  }
  MasmOpts.ObjectFilename = ObjectFilename;
  MasmOpts.ToolName = ToolName;
  if (const Arg *Hash =
          InputArgs.getLastArg(OPT_debug_hash_md5, OPT_debug_hash_sha256))
    MasmOpts.UseMD5 = Hash->getOption().matches(OPT_debug_hash_md5);
  std::unique_ptr<MCMasmParser> Parser(
      createMCMasmParser(SrcMgr, Ctx, Str, MAI, TM, MasmOpts, 0));
  std::unique_ptr<MCTargetAsmParser> TAP(
      TheTarget->createMCAsmParser(STI, *Parser, MCII));

  if (!TAP) {
    WithColor::error(errs(), ProgName)
        << "this target does not support assembly parsing.\n";
    return 1;
  }

  Parser->setShowParsedOperands(InputArgs.hasArg(OPT_show_inst_operands));
  Parser->setTargetParser(*TAP);
  Parser->getLexer().setLexMasmIntegers(true);
  Parser->getLexer().useMasmDefaultRadix(true);
  Parser->getLexer().setLexMasmHexFloats(true);
  Parser->getLexer().setLexMasmStrings(true);

  auto Defines = InputArgs.getAllArgValues(OPT_define);
  for (StringRef Define : Defines) {
    const auto NameValue = Define.split('=');
    StringRef Name = NameValue.first, Value = NameValue.second;
    if (Parser->defineMacro(Name, Value)) {
      WithColor::error(errs(), ProgName)
          << "can't define macro '" << Name << "' = '" << Value << "'\n";
      return 1;
    }
  }

  int Res = Parser->Run(/*NoInitialTextSection=*/true);

  return Res;
}

int llvm_ml_main(int Argc, char **Argv, const llvm::ToolContext &) {
  StringRef ProgName = sys::path::filename(Argv[0]);

  // Initialize targets and assembly printers/parsers.
  llvm::InitializeAllTargetInfos();
  llvm::InitializeAllTargetMCs();
  llvm::InitializeAllAsmParsers();
  llvm::InitializeAllDisassemblers();

  MLOptTable T;
  unsigned MissingArgIndex, MissingArgCount;
  BumpPtrAllocator Alloc;
  StringSaver Saver(Alloc);
  SmallVector<const char *, 16> ExpandedArgs(Argv + 1, Argv + Argc);
  cl::ExpandResponseFiles(Saver, cl::TokenizeWindowsCommandLine, ExpandedArgs);
  opt::InputArgList InputArgs =
      T.ParseArgs(ExpandedArgs, MissingArgIndex, MissingArgCount);

  SmallVector<std::string, 4> InputFilenames;
  for (auto *Arg : InputArgs.filtered(OPT_INPUT, OPT_assembly_file)) {
    if (Arg->getOption().matches(OPT_assembly_file)) {
      InputFilenames.push_back(Arg->getValue());
      continue;
    }
    std::string ArgString = Arg->getAsString(InputArgs);
    bool IsFile = false;
    std::error_code IsFileEC =
        llvm::sys::fs::is_regular_file(ArgString, IsFile);
    if (ArgString == "-" || IsFile) {
      InputFilenames.push_back(std::move(ArgString));
    } else {
      std::string Diag;
      raw_string_ostream OS(Diag);
      OS << ArgString << ": " << IsFileEC.message();

      std::string Nearest;
      if (T.findNearest(ArgString, Nearest) < 2)
        OS << ", did you mean '" << Nearest << "'?";

      WithColor::error(errs(), ProgName) << OS.str() << '\n';
      exit(1);
    }
  }

  for (auto *Arg : InputArgs.filtered(OPT_unsupported_Group)) {
    WithColor::warning(errs(), ProgName)
        << "ignoring unsupported '" << Arg->getOption().getName()
        << "' option\n";
  }

  if (InputArgs.hasArg(OPT_debug)) {
    DebugFlag = true;
  }
  for (auto *Arg : InputArgs.filtered(OPT_debug_only)) {
    setCurrentDebugTypes(Arg->getValues().data(), Arg->getNumValues());
  }

  if (InputArgs.hasArg(OPT_help)) {
    std::string Usage = llvm::formatv("{0} [ /options ] file", ProgName).str();
    T.printHelp(outs(), Usage.c_str(), "LLVM MASM Assembler",
                /*ShowHidden=*/false);
    return 0;
  } else if (InputFilenames.empty()) {
    outs() << "USAGE: " << ProgName << " [ /options ] file\n"
           << "Run \"" << ProgName << " /?\" or \"" << ProgName
           << " /help\" for more info.\n";
    return 0;
  }

  MCTargetOptions MCOptions;
  MCOptions.AssemblyLanguage = "masm";
  MCOptions.MCFatalWarnings = InputArgs.hasArg(OPT_fatal_warnings);
  MCOptions.MCSaveTempLabels = InputArgs.hasArg(OPT_save_temp_labels);
  MCOptions.ShowMCInst = InputArgs.hasArg(OPT_show_inst);
  MCOptions.AsmVerbose = true;

  for (const Arg *WarnArg :
       InputArgs.filtered(OPT_warning_level, OPT_extra_warnings)) {
    if (WarnArg->getOption().matches(OPT_extra_warnings)) {
      MCOptions.MCNoWarn = true;
    } else {
      StringRef Level = WarnArg->getValue();
      if (Level == "0") {
        MCOptions.MCNoWarn = true;
      } else if (Level == "1" || Level == "2" || Level == "3") {
        MCOptions.MCNoWarn = false;
      } else {
        WithColor::error(errs(), ProgName)
            << "invalid warning level '" << Level
            << "' for /W (expected 0-3)\n";
        return 1;
      }
    }
  }

  Triple TheTriple = GetTriple(ProgName, InputArgs);
  std::string Error;
  const Target *TheTarget = TargetRegistry::lookupTarget("", TheTriple, Error);
  if (!TheTarget) {
    WithColor::error(errs(), ProgName) << Error;
    return 1;
  }
  bool SafeSEH = InputArgs.hasArg(OPT_safeseh);
  if (SafeSEH && !(TheTriple.isArch32Bit() && TheTriple.isX86())) {
    WithColor::warning()
        << "/safeseh applies only to 32-bit X86 platforms; ignoring.\n";
    SafeSEH = false;
  }

  bool UnwindV3 = InputArgs.hasArg(OPT_unwindv3);
  if (UnwindV3 && !TheTriple.isArch64Bit()) {
    WithColor::warning()
        << "/unwindv3 applies only to 64-bit X86 platforms; ignoring\n";
    UnwindV3 = false;
  }

  std::vector<std::string> IncludeDirs =
      InputArgs.getAllArgValues(OPT_include_path);
  if (!InputArgs.hasArg(OPT_ignore_include_envvar)) {
    if (std::optional<std::string> IncludeEnvVar =
            llvm::sys::Process::GetEnv("INCLUDE")) {
      SmallVector<StringRef, 8> Dirs;
      StringRef(*IncludeEnvVar)
          .split(Dirs, ";", /*MaxSplit=*/-1, /*KeepEmpty=*/false);
      IncludeDirs.reserve(IncludeDirs.size() + Dirs.size());
      for (StringRef Dir : Dirs)
        IncludeDirs.push_back(Dir.str());
    }
  }

  std::unique_ptr<MCRegisterInfo> MRI(TheTarget->createMCRegInfo(TheTriple));
  assert(MRI && "Unable to create target register info!");

  std::unique_ptr<MCAsmInfo> MAI(
      TheTarget->createMCAsmInfo(*MRI, TheTriple, MCOptions));
  assert(MAI && "Unable to create target asm info!");

  MAI->setPreserveAsmComments(InputArgs.hasArg(OPT_preserve_comments));

  std::unique_ptr<MCSubtargetInfo> STI(
      TheTarget->createMCSubtargetInfo(TheTriple, /*CPU=*/"", /*Features=*/""));
  if (!STI) {
    WithColor::error(errs(), ProgName) << "unable to create subtarget info\n";
    exit(1);
  }

  std::unique_ptr<MCInstrInfo> MCII(TheTarget->createMCInstrInfo());
  assert(MCII && "Unable to create instruction info!");

  SmallString<128> CWD;
  bool HasCWD = !sys::fs::current_path(CWD);
  SmallString<255> ToolNameForDebug(Argv[0]);
  if (!sys::path::is_absolute(ToolNameForDebug))
    (void)sys::fs::make_absolute(ToolNameForDebug);

  StringRef FileType = InputArgs.getLastArgValue(OPT_filetype, "obj");
  auto makeStemOutputName = [&](StringRef InFile) {
    SmallString<255> Base(sys::path::filename(InFile));
    sys::path::replace_extension(Base, FileType);
    return Base;
  };

  if (InputFilenames.size() > 1) {
    if (const Arg *OutArg = InputArgs.getLastArg(OPT_output_file)) {
      StringRef OutVal = OutArg->getValue();
      if (OutVal != "-" && !OutVal.ends_with("\\") && !OutVal.ends_with("/") &&
          !sys::fs::is_directory(OutVal)) {
        WithColor::error(errs(), ProgName)
            << "cannot specify single output file '" << OutVal
            << "' with multiple input files\n";
        return 1;
      }
    }
  }

  for (const std::string &InputFilename : InputFilenames) {
    ErrorOr<std::unique_ptr<MemoryBuffer>> BufferPtr =
        MemoryBuffer::getFileOrSTDIN(InputFilename);
    if (std::error_code EC = BufferPtr.getError()) {
      WithColor::error(errs(), ProgName)
          << InputFilename << ": " << EC.message() << '\n';
      return 1;
    }

    SourceMgr SrcMgr;
    SrcMgr.AddNewSourceBuffer(std::move(*BufferPtr), SMLoc());
    SrcMgr.setIncludeDirs(IncludeDirs);
    SrcMgr.setVirtualFileSystem(vfs::getRealFileSystem());

    MCContext Ctx(TheTriple, *MAI, *MRI, *STI, &SrcMgr);
    std::unique_ptr<MCObjectFileInfo> MOFI(TheTarget->createMCObjectFileInfo(
        Ctx, /*PIC=*/false, /*LargeCodeModel=*/true));
    Ctx.setObjectFileInfo(MOFI.get());

    if (HasCWD)
      Ctx.setCompilationDir(CWD);
    Ctx.setMainFileName(InputFilename);

    SmallString<255> DefaultOutputFilename;
    if (InputArgs.hasArg(OPT_as_lex) || InputFilename == "-") {
      DefaultOutputFilename = "-";
    } else {
      DefaultOutputFilename = makeStemOutputName(InputFilename);
    }
    SmallString<255> ResolvedOutput(
        InputArgs.getLastArgValue(OPT_output_file, DefaultOutputFilename));
    if (ResolvedOutput != "-" &&
        (ResolvedOutput.ends_with("\\") || ResolvedOutput.ends_with("/") ||
         sys::fs::is_directory(ResolvedOutput))) {
      sys::path::append(ResolvedOutput, makeStemOutputName(InputFilename));
    }
    const StringRef OutputFilename = ResolvedOutput;
    SmallString<255> ObjectFilenameForDebug(OutputFilename);
    if (ObjectFilenameForDebug != "-" &&
        !sys::path::is_absolute(ObjectFilenameForDebug))
      (void)sys::fs::make_absolute(ObjectFilenameForDebug);

    std::unique_ptr<ToolOutputFile> Out = GetOutputStream(OutputFilename);
    if (!Out)
      return 1;

    std::unique_ptr<buffer_ostream> BOS;
    raw_pwrite_stream *OS = &Out->os();
    std::unique_ptr<MCStreamer> Str;

    if (FileType == "s") {
      const bool OutputATTAsm = InputArgs.hasArg(OPT_output_att_asm);
      const unsigned OutputAsmVariant = OutputATTAsm ? 0U   // ATT dialect
                                                     : 1U;  // Intel dialect
      std::unique_ptr<MCInstPrinter> IP(TheTarget->createMCInstPrinter(
          TheTriple, OutputAsmVariant, *MAI, *MCII, *MRI));

      if (!IP) {
        WithColor::error()
            << "unable to create instruction printer for target triple '"
            << TheTriple.normalize() << "' with "
            << (OutputATTAsm ? "ATT" : "Intel") << " assembly variant.\n";
        return 1;
      }

      IP->setPrintImmHex(InputArgs.hasArg(OPT_print_imm_hex));

      std::unique_ptr<MCCodeEmitter> CE;
      if (InputArgs.hasArg(OPT_show_encoding))
        CE.reset(TheTarget->createMCCodeEmitter(*MCII, Ctx));

      std::unique_ptr<MCAsmBackend> MAB(
          TheTarget->createMCAsmBackend(*STI, *MRI, MCOptions));
      auto FOut = std::make_unique<formatted_raw_ostream>(*OS);
      Str.reset(TheTarget->createAsmStreamer(Ctx, std::move(FOut), std::move(IP),
                                             std::move(CE), std::move(MAB)));
    } else if (FileType == "null") {
      Str.reset(TheTarget->createNullStreamer(Ctx));
    } else if (FileType == "obj") {
      if (!Out->os().supportsSeeking()) {
        BOS = std::make_unique<buffer_ostream>(Out->os());
        OS = BOS.get();
      }

      MCCodeEmitter *CE = TheTarget->createMCCodeEmitter(*MCII, Ctx);
      MCAsmBackend *MAB = TheTarget->createMCAsmBackend(*STI, *MRI, MCOptions);
      Str.reset(TheTarget->createMCObjectStreamer(
          TheTriple, Ctx, std::unique_ptr<MCAsmBackend>(MAB),
          MAB->createObjectWriter(*OS), std::unique_ptr<MCCodeEmitter>(CE),
          *STI));
    } else {
      llvm_unreachable("Invalid file type!");
    }

    if (TheTriple.isOSBinFormatCOFF()) {
      int64_t Feat00Flags = 0x2;
      if (SafeSEH)
        Feat00Flags |= 0x1;
      MCSymbol *Feat00Sym = Ctx.getOrCreateSymbol("@feat.00");
      Feat00Sym->setRedefinable(true);
      Str->emitSymbolAttribute(Feat00Sym, MCSA_Global);
      Str->emitAssignment(Feat00Sym, MCConstantExpr::create(Feat00Flags, Ctx));
    }

    if (UnwindV3)
      Str->setDefaultWinCFIUnwindVersion(3);

    int Res = 1;
    if (InputArgs.hasArg(OPT_as_lex)) {
      Res = AsLexInput(SrcMgr, *MAI, Out->os());
    } else {
      Res = AssembleInput(ProgName, ToolNameForDebug, ObjectFilenameForDebug,
                          TheTarget, SrcMgr, Ctx, *Str, *MAI, *STI, *MCII,
                          MCOptions, InputArgs);
    }

    if (Res != 0)
      return Res;
    Out->keep();
  }
  return 0;
}
