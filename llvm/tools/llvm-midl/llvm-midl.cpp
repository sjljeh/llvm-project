//===- llvm-midl.cpp - Microsoft-compatible MIDL Compiler -------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "MIDLAST.h"

#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Object/WinMD.h"
#include "llvm/Option/Arg.h"
#include "llvm/Option/ArgList.h"
#include "llvm/Option/OptTable.h"
#include "llvm/Option/Option.h"
#include "llvm/Support/Allocator.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/Driver.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/Process.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/StringSaver.h"
#include "llvm/Support/WithColor.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdlib>
#include <optional>
#include <string>
#include <vector>

using namespace llvm;
using namespace llvm::opt;
using namespace llvm::midl;

namespace {

enum ID {
  OPT_INVALID = 0,
#define OPTION(...) LLVM_MAKE_OPT_ID(__VA_ARGS__),
#include "Opts.inc"
#undef OPTION
};

#define OPTTABLE_CODE
#include "Opts.inc"

class MidlOptTable : public opt::OptTable {
public:
  MidlOptTable() : OptTable(optionTables(), /*IgnoreCase=*/false) {}
};

[[noreturn]] static void reportError(const Twine &Msg) {
  WithColor::error(errs(), "llvm-midl") << Msg << '\n';
  exit(1);
}

static bool reportWarning(const MidlOptions &Opts, const Twine &Msg,
                          bool ExitOnError = true) {
  if (Opts.NoWarn || Opts.WarnLevel == 0)
    return false;
  if (Opts.WarnAsError) {
    WithColor::error(errs(), "llvm-midl") << Msg << '\n';
    if (ExitOnError)
      exit(1);
    return true;
  }
  WithColor::warning(errs(), "llvm-midl") << Msg << '\n';
  return false;
}

static bool isNullDevice(StringRef Path) {
  StringRef Trim = Path.trim();
  return Trim.equals_insensitive("NUL") || Trim.equals_insensitive("NUL:") ||
         Trim == "/dev/null";
}

static std::string resolveOutputPath(StringRef OutDir, StringRef ExplicitPath,
                                     StringRef DefaultName) {
  if (!ExplicitPath.empty()) {
    if (isNullDevice(ExplicitPath))
      return "";
    if (OutDir.empty() || sys::path::is_absolute(ExplicitPath) ||
        ExplicitPath.contains('/') || ExplicitPath.contains('\\'))
      return ExplicitPath.str();
    SmallString<256> P(OutDir);
    sys::path::append(P, ExplicitPath);
    return std::string(P.str());
  }
  if (OutDir.empty())
    return DefaultName.str();
  SmallString<256> P(OutDir);
  sys::path::append(P, DefaultName);
  return std::string(P.str());
}

static void writeOutputBytes(StringRef Path, ArrayRef<uint8_t> Bytes) {
  if (Path.empty())
    return;
  StringRef Parent = sys::path::parent_path(Path);
  if (!Parent.empty()) {
    if (std::error_code EC = sys::fs::create_directories(Parent))
      reportError("cannot create directory '" + Parent + "': " + EC.message());
  }
  std::error_code EC;
  raw_fd_ostream OS(Path, EC, sys::fs::OF_None);
  if (EC)
    reportError(Path + ": " + EC.message());
  OS.write(reinterpret_cast<const char *>(Bytes.data()), Bytes.size());
  OS.flush();
  if (OS.has_error()) {
    std::error_code WEC = OS.error();
    OS.clear_error();
    reportError(Path + ": " + WEC.message());
  }
}

static void writeOutputText(StringRef Path, StringRef Text) {
  writeOutputBytes(Path, arrayRefFromStringRef(Text));
}

static Expected<std::string> preprocessFile(StringRef FilePath,
                                            const MidlOptions &Opts,
                                            const ToolContext &TC) {
  auto readRawFile = [&]() -> Expected<std::string> {
    auto Buf = MemoryBuffer::getFile(FilePath);
    if (!Buf)
      return createStringError(Buf.getError(),
                               "cannot open input file '" + FilePath + "'");
    return (*Buf)->getBuffer().str();
  };

  if (Opts.NoCpp)
    return readRawFile();

  // Locate C preprocessor executable.
  std::string PreprocExe;
  bool IsClStyle = false;
  if (!Opts.CppCmd.empty()) {
    if (sys::fs::exists(Opts.CppCmd)) {
      PreprocExe = Opts.CppCmd;
    } else if (auto Found = sys::findProgramByName(Opts.CppCmd)) {
      PreprocExe = *Found;
    } else {
      return createStringError(inconvertibleErrorCode(),
                               "preprocessor '" + Opts.CppCmd + "' not found");
    }
    StringRef Base = sys::path::stem(PreprocExe);
    IsClStyle = Base.equals_insensitive("cl") ||
                Base.equals_insensitive("clang-cl");
  } else {
    // Search sibling bin directory first, then PATH.
    SmallVector<std::string, 2> SearchPaths;
    if (TC.Path && *TC.Path) {
      StringRef Dir = sys::path::parent_path(TC.Path);
      if (!Dir.empty())
        SearchPaths.push_back(Dir.str());
    }
    SmallVector<StringRef, 2> SearchRefs(SearchPaths.begin(),
                                         SearchPaths.end());

    const char *Candidates[] = {"clang-cl", "clang", "cl"};
    for (const char *Cand : Candidates) {
      if (!SearchRefs.empty()) {
        if (auto Found = sys::findProgramByName(Cand, SearchRefs)) {
          PreprocExe = *Found;
          IsClStyle = StringRef(Cand) != "clang";
          break;
        }
      }
      if (auto Found = sys::findProgramByName(Cand)) {
        PreprocExe = *Found;
        IsClStyle = StringRef(Cand) != "clang";
        break;
      }
    }
  }

  if (PreprocExe.empty()) {
    // No external C preprocessor found; read raw IDL directly.
    return readRawFile();
  }

  SmallString<256> TempPPPath;
  int TempFD = -1;
  if (std::error_code EC =
          sys::fs::createTemporaryFile("llvm-midl-pp", "idl", TempFD, TempPPPath))
    return createStringError(EC, "failed to create temporary preprocessor file");
  sys::Process::SafelyCloseFileDescriptor(TempFD);

  std::vector<std::string> ArgStorage;
  ArgStorage.push_back(PreprocExe);
  if (IsClStyle) {
    ArgStorage.push_back("/E");
    ArgStorage.push_back("/nologo");
    if (sys::path::stem(PreprocExe).equals_insensitive("clang-cl"))
      ArgStorage.push_back("/clang:-Wno-nonportable-include-path");
    ArgStorage.push_back("/D__midl=801");
    ArgStorage.push_back("/DMIDL_PASS");
    if (Opts.WinRT)
      ArgStorage.push_back("/D__midlrt");
    for (const auto &Dir : Opts.IncludeDirs)
      ArgStorage.push_back("/I" + Dir);
    for (const auto &Def : Opts.Defines)
      ArgStorage.push_back("/D" + Def);
    for (const auto &Undef : Opts.Undefs)
      ArgStorage.push_back("/U" + Undef);
  } else {
    ArgStorage.push_back("-E");
    ArgStorage.push_back("-x");
    ArgStorage.push_back("c");
    if (sys::path::stem(PreprocExe).contains_insensitive("clang"))
      ArgStorage.push_back("-Wno-nonportable-include-path");
    ArgStorage.push_back("-D__midl=801");
    ArgStorage.push_back("-DMIDL_PASS");
    if (Opts.WinRT)
      ArgStorage.push_back("-D__midlrt");
    for (const auto &Dir : Opts.IncludeDirs)
      ArgStorage.push_back("-I" + Dir);
    for (const auto &Def : Opts.Defines)
      ArgStorage.push_back("-D" + Def);
    for (const auto &Undef : Opts.Undefs)
      ArgStorage.push_back("-U" + Undef);
  }

  if (!Opts.CppOpt.empty()) {
    BumpPtrAllocator OptAlloc;
    StringSaver OptSaver(OptAlloc);
    SmallVector<const char *, 8> Extra;
    cl::TokenizeWindowsCommandLine(Opts.CppOpt, OptSaver, Extra);
    for (const char *Tok : Extra)
      ArgStorage.push_back(Tok);
  }
  ArgStorage.push_back(FilePath.str());

  SmallVector<StringRef, 32> ExecArgs;
  for (const auto &A : ArgStorage)
    ExecArgs.push_back(A);

  std::optional<StringRef> Redirects[] = {std::nullopt, StringRef(TempPPPath),
                                          std::nullopt};
  std::string ErrMsg;
  int Ret = sys::ExecuteAndWait(PreprocExe, ExecArgs, std::nullopt, Redirects,
                                0, 0, &ErrMsg);

  auto PPBuf = MemoryBuffer::getFile(TempPPPath);
  if (!Opts.SavePP)
    sys::fs::remove(TempPPPath);

  if (Ret != 0)
    return createStringError(
        inconvertibleErrorCode(),
        "C preprocessor failed (exit " + std::to_string(Ret) + ")" +
            (ErrMsg.empty() ? "" : ": " + ErrMsg));
  if (!PPBuf)
    return createStringError(PPBuf.getError(),
                             "failed to read preprocessed output");

  return (*PPBuf)->getBuffer().str();
}

static void loadWinMDReferences(const MidlOptions &Opts,
                                StringMap<ReferencedWinMDType> &Out) {
  using namespace object::winmd;
  for (const auto &RefPath : Opts.References) {
    std::string Resolved = RefPath;
    if (!sys::fs::exists(Resolved)) {
      for (const auto &Dir : Opts.MetadataDirs) {
        SmallString<256> Cand(Dir);
        sys::path::append(Cand, RefPath);
        if (sys::fs::exists(Cand)) {
          Resolved = std::string(Cand.str());
          break;
        }
      }
    }
    auto Buf = MemoryBuffer::getFile(Resolved);
    if (!Buf)
      reportError("cannot open reference WinMD '" + RefPath + "': " +
                  Buf.getError().message());
    auto Bytes = arrayRefFromStringRef((*Buf)->getBuffer());
    auto ParsedOrErr = parseWinMD(Bytes);
    if (!ParsedOrErr)
      reportError("invalid reference WinMD '" + RefPath +
                  "': " + toString(ParsedOrErr.takeError()));
    const WinMDFile &F = *ParsedOrErr;

    std::string AsmName = sys::path::stem(Resolved).str();
    uint16_t Maj = 255, Min = 255, Build = 255, Rev = 255;
    uint32_t AsmFlags = afContentType_WindowsRuntime;
    if (!F.Tables.Assemblies.empty()) {
      const auto &Asm = F.Tables.Assemblies[0];
      StringRef N = F.getString(Asm.Name);
      if (!N.empty())
        AsmName = N.str();
      Maj = Asm.MajorVersion;
      Min = Asm.MinorVersion;
      Build = Asm.BuildNumber;
      Rev = Asm.RevisionNumber;
      AsmFlags = Asm.Flags;
    }

    auto resolveBaseName =
        [&](uint32_t CodedTDR) -> std::pair<StringRef, StringRef> {
      auto [Tbl, Row] =
          decodeCodedIndex(CodedIndexKind::TypeDefOrRef, CodedTDR);
      if (Row == 0)
        return {"", ""};
      if (Tbl == TableId::TypeRef && Row <= F.Tables.TypeRefs.size()) {
        const auto &TR = F.Tables.TypeRefs[Row - 1];
        return {F.getString(TR.TypeNamespace), F.getString(TR.TypeName)};
      }
      if (Tbl == TableId::TypeDef && Row <= F.Tables.TypeDefs.size()) {
        const auto &TD = F.Tables.TypeDefs[Row - 1];
        return {F.getString(TD.TypeNamespace), F.getString(TD.TypeName)};
      }
      return {"", ""};
    };

    for (const auto &TD : F.Tables.TypeDefs) {
      StringRef NS = F.getString(TD.TypeNamespace);
      StringRef Name = F.getString(TD.TypeName);
      if (Name.empty() || Name == "<Module>")
        continue;

      WinMDTypeKind Kind = WinMDTypeKind::Class;
      if (TD.Flags & tdInterface) {
        Kind = WinMDTypeKind::Interface;
      } else {
        auto [BaseNS, BaseName] = resolveBaseName(TD.Extends);
        if (BaseNS == "System" && BaseName == "ValueType")
          Kind = WinMDTypeKind::Struct;
        else if (BaseNS == "System" && BaseName == "Enum")
          Kind = WinMDTypeKind::Enum;
        else if (BaseNS == "System" &&
                 (BaseName == "MulticastDelegate" || BaseName == "Delegate"))
          Kind = WinMDTypeKind::Delegate;
      }

      ReferencedWinMDType Info;
      Info.Namespace = NS.str();
      Info.Name = Name.str();
      Info.AssemblyName = AsmName;
      Info.MajorVersion = Maj;
      Info.MinorVersion = Min;
      Info.BuildNumber = Build;
      Info.RevisionNumber = Rev;
      Info.AssemblyFlags = AsmFlags;
      Info.Kind = Kind;

      std::string Full = NS.empty() ? Name.str() : (NS + "." + Name).str();
      Out[Full] = std::move(Info);
    }
  }
}

static std::string determineWinMDAssemblyName(const MIDLUnit &Unit,
                                              StringRef DefaultStem,
                                              StringRef ExplicitWinMD) {
  if (!ExplicitWinMD.empty() && !isNullDevice(ExplicitWinMD))
    return sys::path::stem(ExplicitWinMD).str();

  // Derive from the first non-imported namespace declared in the IDL (matches
  // midlrt.exe).
  for (const auto &RC : Unit.RuntimeClasses)
    if (!RC.IsImported && !RC.Namespace.empty())
      return RC.Namespace;
  for (const auto &I : Unit.Interfaces)
    if (!I.IsImported && !I.Namespace.empty())
      return I.Namespace;
  for (const auto &S : Unit.Structs)
    if (!S.IsImported && !S.Namespace.empty())
      return S.Namespace;
  for (const auto &E : Unit.Enums)
    if (!E.IsImported && !E.Namespace.empty())
      return E.Namespace;
  for (const auto &D : Unit.Delegates)
    if (!D.IsImported && !D.Namespace.empty())
      return D.Namespace;
  return DefaultStem.str();
}

} // namespace

int llvm_midl_main(int Argc, char **Argv, const ToolContext &TC) {
  // Expand @response files (Windows quoting rules).
  BumpPtrAllocator Alloc;
  StringSaver Saver(Alloc);
  SmallVector<const char *, 64> ExpandedArgs;
  for (int I = 1; I < Argc; ++I)
    ExpandedArgs.push_back(Argv[I]);
  if (!cl::ExpandResponseFiles(Saver, cl::TokenizeWindowsCommandLine,
                               ExpandedArgs))
    reportError("failed to expand response file");

  MidlOptTable Table;
  unsigned MissingArgIndex = 0, MissingArgCount = 0;
  InputArgList Args =
      Table.ParseArgs(ExpandedArgs, MissingArgIndex, MissingArgCount);

  if (MissingArgCount)
    reportError("missing argument to '" +
                StringRef(Args.getArgString(MissingArgIndex)) + "'");

  if (Args.hasArg(OPT_help)) {
    Table.printHelp(outs(), "llvm-midl [options] <input.idl>",
                    "Microsoft-compatible MIDL Compiler");
    return 0;
  }

  if (Arg *A = Args.getLastArg(OPT_UNKNOWN))
    reportError("unknown argument '" + A->getAsString(Args) + "'");

  MidlOptions Opts;
  Opts.NoLogo = Args.hasArg(OPT_nologo);
  Opts.NoStamp = Args.hasArg(OPT_no_stamp);
  Opts.Sal = Args.hasFlag(OPT_sal, OPT_no_sal, false);
  Opts.SalLocal = Args.hasArg(OPT_sal_local);
  Opts.WarnAsError = Args.hasArg(OPT_warn_error);
  Opts.NoWarn = Args.hasArg(OPT_no_warn);
  if (Arg *A = Args.getLastArg(OPT_warn_level)) {
    int Level = 1;
    if (StringRef(A->getValue()).getAsInteger(10, Level) || Level < 0 ||
        Level > 4)
      reportError("invalid warning level '" + StringRef(A->getValue()) + "'");
    Opts.WarnLevel = Level;
  }

  Opts.OutDir = Args.getLastArgValue(OPT_out_dir).str();
  Opts.HeaderFile = Args.getLastArgValue(OPT_header).str();
  Opts.IidFile = Args.getLastArgValue(OPT_iid).str();
  Opts.ProxyFile = Args.getLastArgValue(OPT_proxy).str();
  Opts.DllDataFile = Args.getLastArgValue(OPT_dlldata).str();
  Opts.TlbFile = Args.getLastArgValue(OPT_tlb).str();
  Opts.CStubFile = Args.getLastArgValue(OPT_cstub).str();
  Opts.SStubFile = Args.getLastArgValue(OPT_sstub).str();
  Opts.CStructOutFile = Args.getLastArgValue(OPT_cstruct_out).str();
  Opts.WinMDFile = Args.getLastArgValue(OPT_winmd).str();
  Opts.AcfFile = Args.getLastArgValue(OPT_acf).str();
  Opts.NoAcf = Args.hasArg(OPT_no_acf);
  Opts.DiagOutFile = Args.getLastArgValue(OPT_diag_out).str();

  // Target environment (last flag wins across /win32, /x64, /arm32, /arm64, /env).
  if (Arg *A =
          Args.getLastArg(OPT_win32, OPT_x64, OPT_arm32, OPT_arm64, OPT_env)) {
    switch (A->getOption().getID()) {
    case OPT_win32:
      Opts.Env = TargetEnv::Win32;
      break;
    case OPT_x64:
      Opts.Env = TargetEnv::X64;
      break;
    case OPT_arm32:
      Opts.Env = TargetEnv::Arm32;
      break;
    case OPT_arm64:
      Opts.Env = TargetEnv::Arm64;
      break;
    case OPT_env: {
      StringRef E = A->getValue();
      if (E.equals_insensitive("win32"))
        Opts.Env = TargetEnv::Win32;
      else if (E.equals_insensitive("x64") || E.equals_insensitive("amd64"))
        Opts.Env = TargetEnv::X64;
      else if (E.equals_insensitive("arm32") || E.equals_insensitive("arm"))
        Opts.Env = TargetEnv::Arm32;
      else if (E.equals_insensitive("arm64"))
        Opts.Env = TargetEnv::Arm64;
      else if (E.equals_insensitive("ia64"))
        Opts.Env = TargetEnv::IA64;
      else
        reportError("unsupported /env value '" + E + "'");
      break;
    }
    default:
      break;
    }
  }

  if (Arg *A = Args.getLastArg(OPT_char_mode))
    Opts.CharMode = A->getValue();
  if (Arg *A = Args.getLastArg(OPT_protocol))
    Opts.Protocol = A->getValue();
  if (Arg *A = Args.getLastArg(OPT_target))
    Opts.TargetSystem = A->getValue();
  if (Arg *A = Args.getLastArg(OPT_pack_zp, OPT_align)) {
    uint32_t Pack = 8;
    if (StringRef(A->getValue()).getAsInteger(10, Pack))
      reportError("invalid alignment/pack value '" + StringRef(A->getValue()) +
                  "'");
    Opts.PackAlign = Pack;
  }

  Opts.NoCpp = Args.hasArg(OPT_no_cpp);
  Opts.NoDefInclude = Args.hasArg(OPT_no_def_idir);
  Opts.SavePP = Args.hasArg(OPT_save_pp);
  Opts.CppCmd = Args.getLastArgValue(OPT_cpp_cmd).str();
  Opts.CppOpt = Args.getLastArgValue(OPT_cpp_opt).str();
  Opts.IncludeDirs = Args.getAllArgValues(OPT_include_dir);
  Opts.Defines = Args.getAllArgValues(OPT_define);
  Opts.Undefs = Args.getAllArgValues(OPT_undef);

  Opts.NoTlb = Args.hasArg(OPT_notlb);
  Opts.DefineGuids = Args.hasArg(OPT_define_guids);
  Opts.SyntaxCheckOnly = Args.hasArg(OPT_syntax_check);
  Opts.Robust = Args.hasFlag(OPT_robust, OPT_no_robust, true);
  if (Arg *A = Args.getLastArg(OPT_lcid)) {
    uint32_t LcidVal = 0;
    if (StringRef(A->getValue()).trim().getAsInteger(0, LcidVal))
      reportError("invalid /lcid value '" + StringRef(A->getValue()) + "'");
    Opts.Lcid = LcidVal;
  }

  if (Arg *A = Args.getLastArg(OPT_client)) {
    StringRef V = A->getValue();
    if (V.equals_insensitive("none"))
      Opts.EmitClientStub = false;
    else if (V.equals_insensitive("stub"))
      Opts.EmitClientStub = true;
    else
      reportError("invalid /client value '" + V + "' (expected stub or none)");
  }
  if (Arg *A = Args.getLastArg(OPT_server)) {
    StringRef V = A->getValue();
    if (V.equals_insensitive("none"))
      Opts.EmitServerStub = false;
    else if (V.equals_insensitive("stub"))
      Opts.EmitServerStub = true;
    else
      reportError("invalid /server value '" + V + "' (expected stub or none)");
  }

  Opts.WinRT = Args.hasArg(OPT_winrt);
  Opts.NsPrefix = Args.hasArg(OPT_ns_prefix);
  Opts.EnumClass = Args.hasArg(OPT_enum_class);
  Opts.NoMidl = Args.hasArg(OPT_nomidl);
  Opts.NoMD = Args.hasArg(OPT_nomd);
  Opts.MetadataDirs = Args.getAllArgValues(OPT_metadata_dir);
  Opts.References = Args.getAllArgValues(OPT_reference);

  // Claim accepted WDK/SDK compatibility options that do not alter output
  // paths or require additional driver-level handling.
  Args.claimAllArgs(OPT_no_settings_comment, OPT_oicf, OPT_oi, OPT_oic, OPT_os,
                    OPT_ms_ext, OPT_c_ext, OPT_osf, OPT_ms_union, OPT_oldnames,
                    OPT_no_default_epv, OPT_use_epv, OPT_no_format_opt,
                    OPT_app_config, OPT_mktyplib203, OPT_error_check,
                    OPT_prefix, OPT_oldtlb, OPT_newtlb);

  std::vector<std::string> Inputs = Args.getAllArgValues(OPT_INPUT);
  if (Inputs.empty())
    reportError("no input IDL file specified");
  if (Inputs.size() > 1)
    reportError("more than one input IDL file specified");
  Opts.InputFile = Inputs[0];

  // Step 0: Preload referenced .winmd metadata if /reference was provided so
  // WinRT lowering can classify external structs/enums accurately.
  StringMap<ReferencedWinMDType> PreloadedWinMDTypes;
  if (!Opts.References.empty())
    loadWinMDReferences(Opts, PreloadedWinMDTypes);

  // Step 1: Preprocess (or read directly if /no_cpp).
  auto SourceOrErr = preprocessFile(Opts.InputFile, Opts, TC);
  if (!SourceOrErr)
    reportError(toString(SourceOrErr.takeError()));

  // Step 2: Parse IDL (+ resolve imports + WinRT MIDL 3.0 lowering if /winrt).
  auto ImportReader = [&](StringRef ImpPath) -> Expected<std::string> {
    return preprocessFile(ImpPath, Opts, TC);
  };
  auto UnitOrErr =
      parseIDL(*SourceOrErr, Opts.InputFile, Opts, ImportReader,
               PreloadedWinMDTypes.empty() ? nullptr : &PreloadedWinMDTypes);
  if (!UnitOrErr)
    reportError(toString(UnitOrErr.takeError()));
  MIDLUnit Unit = std::move(*UnitOrErr);

  // Step 3: Load Application Configuration File (.acf) if explicit /acf or
  // sibling <stem>.acf exists (unless /no_acf).
  if (!Opts.NoAcf) {
    std::string AcfPath;
    if (!Opts.AcfFile.empty()) {
      AcfPath = Opts.AcfFile;
      if (!sys::fs::exists(AcfPath))
        reportError("cannot open ACF file '" + AcfPath + "'");
    } else {
      SmallString<256> SiblingAcf(Opts.InputFile);
      sys::path::replace_extension(SiblingAcf, ".acf");
      if (sys::fs::exists(SiblingAcf))
        AcfPath = std::string(SiblingAcf.str());
    }
    if (!AcfPath.empty()) {
      auto AcfSrcOrErr = preprocessFile(AcfPath, Opts, TC);
      if (!AcfSrcOrErr)
        reportError(toString(AcfSrcOrErr.takeError()));
      if (Error E = parseACF(*AcfSrcOrErr, AcfPath, Unit))
        reportError(toString(std::move(E)));
    }
  }

  // Step 3b: Semantic validation on non-imported declarations.
  {
    auto Diags = validateMIDLUnit(Unit, Opts);
    bool HadError = false;
    for (const auto &D : Diags) {
      std::string LocPrefix =
          (D.Loc.File.empty() ? Opts.InputFile : D.Loc.File) + ":" +
          std::to_string(D.Loc.Line) + ":" + std::to_string(D.Loc.Col) + ": ";
      if (D.IsError) {
        WithColor::error(errs(), "llvm-midl")
            << LocPrefix << "error " << D.Code << ": " << D.Message << '\n';
        HadError = true;
      } else {
        if (reportWarning(Opts,
                          LocPrefix + "warning " + D.Code + ": " + D.Message,
                          /*ExitOnError=*/false))
          HadError = true;
      }
    }
    if (HadError)
      return 1;
  }

  if (Opts.SyntaxCheckOnly)
    return 0;

  std::string Stem = sys::path::stem(Opts.InputFile).str();

  // Step 4: Emit header (.h) and optional /cstruct_out.
  std::string HeaderOut =
      resolveOutputPath(Opts.OutDir, Opts.HeaderFile, Stem + ".h");
  std::string HeaderBasename =
      HeaderOut.empty() ? (Stem + ".h") : sys::path::filename(HeaderOut).str();
  if (!HeaderOut.empty())
    writeOutputText(HeaderOut, emitHeader(Unit, Opts, HeaderBasename));

  if (!Opts.CStructOutFile.empty() && !isNullDevice(Opts.CStructOutFile)) {
    std::string CStructOut =
        resolveOutputPath(Opts.OutDir, Opts.CStructOutFile, "");
    if (!CStructOut.empty())
      writeOutputText(
          CStructOut,
          emitHeader(Unit, Opts, sys::path::filename(CStructOut).str()));
  }

  auto emitComStubFiles = [&]() {
    std::string IidOut =
        resolveOutputPath(Opts.OutDir, Opts.IidFile, Stem + "_i.c");
    if (!IidOut.empty())
      writeOutputText(IidOut, emitIIDFile(Unit, Opts));

    std::string ProxyOut =
        resolveOutputPath(Opts.OutDir, Opts.ProxyFile, Stem + "_p.c");
    if (!ProxyOut.empty())
      writeOutputText(ProxyOut,
                      emitProxyFile(Unit, Opts, HeaderBasename, Stem));

    std::string DllDataOut =
        resolveOutputPath(Opts.OutDir, Opts.DllDataFile, "dlldata.c");
    if (!DllDataOut.empty())
      writeOutputText(DllDataOut, emitDllDataFile(Unit, Stem));
  };

  // Step 5: WinRT mode outputs (.winmd + optional classic stubs unless /nomidl).
  if (Opts.WinRT) {
    if (!Opts.NoMD) {
      std::string AsmName =
          determineWinMDAssemblyName(Unit, Stem, Opts.WinMDFile);
      std::string WinMDOut =
          resolveOutputPath(Opts.OutDir, Opts.WinMDFile, AsmName + ".winmd");
      if (!WinMDOut.empty()) {
        auto WinMDBytesOrErr = emitWinMD(Unit, Opts, AsmName);
        if (!WinMDBytesOrErr)
          reportError(toString(WinMDBytesOrErr.takeError()));
        writeOutputBytes(WinMDOut, *WinMDBytesOrErr);
      }
    }

    if (!Opts.NoMidl && Unit.hasObjectInterfaces())
      emitComStubFiles();
    return 0;
  }

  // Step 6: Classic COM / RPC outputs.
  bool HasCOM = Unit.hasObjectInterfaces() || !Unit.Libraries.empty();
  bool HasRPC = Unit.hasRpcInterfaces();

  if (HasCOM) {
    emitComStubFiles();

    if (!Unit.Libraries.empty() && !Opts.NoTlb) {
      std::string TlbOut =
          resolveOutputPath(Opts.OutDir, Opts.TlbFile, Stem + ".tlb");
      if (!TlbOut.empty()) {
        auto TlbOrErr = emitTypeLib(Unit, Opts);
        if (!TlbOrErr)
          reportError(toString(TlbOrErr.takeError()));
        writeOutputBytes(TlbOut, *TlbOrErr);
      }
    }
  }

  if (HasRPC) {
    if (Opts.EmitClientStub) {
      std::string CStubOut =
          resolveOutputPath(Opts.OutDir, Opts.CStubFile, Stem + "_c.c");
      if (!CStubOut.empty())
        writeOutputText(CStubOut,
                        emitRpcClientStub(Unit, Opts, HeaderBasename, Stem));
    }
    if (Opts.EmitServerStub) {
      std::string SStubOut =
          resolveOutputPath(Opts.OutDir, Opts.SStubFile, Stem + "_s.c");
      if (!SStubOut.empty())
        writeOutputText(SStubOut,
                        emitRpcServerStub(Unit, Opts, HeaderBasename, Stem));
    }
  }

  if (!HasCOM && !HasRPC)
    reportWarning(Opts, "no interfaces or libraries found in input IDL");

  return 0;
}
