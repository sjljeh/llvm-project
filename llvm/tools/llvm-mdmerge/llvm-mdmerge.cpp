//===- llvm-mdmerge.cpp - Microsoft-compatible WinMD metadata merger ------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringMap.h"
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
#include "llvm/Support/StringSaver.h"
#include "llvm/Support/WithColor.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <cstdlib>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

using namespace llvm;
using namespace llvm::opt;
using namespace llvm::object::winmd;

namespace {

enum ID {
  OPT_INVALID = 0,
#define OPTION(...) LLVM_MAKE_OPT_ID(__VA_ARGS__),
#include "Opts.inc"
#undef OPTION
};

#define OPTTABLE_CODE
#include "Opts.inc"

class MdmergeOptTable : public opt::OptTable {
public:
  MdmergeOptTable() : OptTable(optionTables(), /*IgnoreCase=*/true) {}
};

[[noreturn]] static void reportError(const Twine &Msg) {
  WithColor::error(errs(), "llvm-mdmerge") << Msg << '\n';
  exit(1);
}

static bool hasWinMDExtension(StringRef Path) {
  return sys::path::extension(Path).equals_insensitive(".winmd");
}

static void collectWinMDFiles(StringRef Path, std::vector<std::string> &Out) {
  if (!sys::fs::exists(Path))
    reportError("input path does not exist: '" + Path + "'");

  if (sys::fs::is_directory(Path)) {
    std::error_code EC;
    std::vector<std::string> Found;
    for (sys::fs::directory_iterator It(Path, EC), End; It != End && !EC;
         It.increment(EC)) {
      StringRef Entry = It->path();
      if (!sys::fs::is_directory(Entry) && hasWinMDExtension(Entry))
        Found.push_back(Entry.str());
    }
    if (EC)
      reportError("failed to scan directory '" + Path + "': " + EC.message());
    std::sort(Found.begin(), Found.end());
    Out.insert(Out.end(), Found.begin(), Found.end());
  } else {
    Out.push_back(Path.str());
  }
}

static std::string computeNamespacePartition(StringRef NS, unsigned Depth) {
  if (NS.empty())
    return "";
  if (Depth == 0)
    return NS.str();
  SmallVector<StringRef, 8> Parts;
  NS.split(Parts, '.', /*MaxSplit=*/-1, /*KeepEmpty=*/false);
  size_t Count = std::min<size_t>(Depth, Parts.size());
  std::string Out;
  for (size_t I = 0; I < Count; ++I) {
    if (I > 0)
      Out.push_back('.');
    Out += Parts[I].str();
  }
  return Out;
}

static void writeOutputBytes(StringRef Path, ArrayRef<uint8_t> Bytes) {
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

} // namespace

int llvm_mdmerge_main(int Argc, char **Argv, const ToolContext &TC) {
  (void)TC;

  // Expand @response files.
  BumpPtrAllocator Alloc;
  StringSaver Saver(Alloc);
  SmallVector<const char *, 64> ExpandedArgs;
  for (int I = 1; I < Argc; ++I)
    ExpandedArgs.push_back(Argv[I]);
  if (!cl::ExpandResponseFiles(Saver, cl::TokenizeWindowsCommandLine,
                               ExpandedArgs))
    reportError("failed to expand response file");

  MdmergeOptTable Table;
  unsigned MissingArgIndex = 0, MissingArgCount = 0;
  InputArgList Args =
      Table.ParseArgs(ExpandedArgs, MissingArgIndex, MissingArgCount);

  if (MissingArgCount)
    reportError("missing argument to '" +
                StringRef(Args.getArgString(MissingArgIndex)) + "'");

  if (Args.hasArg(OPT_help)) {
    Table.printHelp(outs(), "llvm-mdmerge [options] -i <dir|file> -o <outdir>",
                    "Microsoft-compatible WinMD metadata merger");
    return 0;
  }

  if (Arg *A = Args.getLastArg(OPT_UNKNOWN))
    reportError("unknown argument '" + A->getAsString(Args) + "'");

  std::vector<std::string> InputSpecs;
  for (const Arg *A : Args.filtered(OPT_input, OPT_input_colon, OPT_INPUT))
    InputSpecs.push_back(A->getValue());

  std::string OutDir;
  if (const Arg *A = Args.getLastArg(OPT_output, OPT_output_colon))
    OutDir = A->getValue();

  unsigned Depth = 0; // 0 = full namespace
  if (const Arg *A = Args.getLastArg(OPT_depth, OPT_depth_colon)) {
    StringRef Val = A->getValue();
    if (Val.getAsInteger(10, Depth) || Depth == 0)
      reportError("invalid namespace depth '" + Val + "' (expected positive integer)");
  }

  std::vector<std::string> MetadataDirs;
  for (const Arg *A : Args.filtered(OPT_metadata_dir, OPT_metadata_dir_colon))
    MetadataDirs.push_back(A->getValue());

  std::string MetadataVersion;
  if (const Arg *A = Args.getLastArg(OPT_mdv, OPT_mdv_colon))
    MetadataVersion = A->getValue();

  bool Validate = Args.hasArg(OPT_validate);
  bool Partial = Args.hasArg(OPT_partial);
  bool RejectDup = Args.hasArg(OPT_reject_dup);
  bool RemoveInternal =
      Args.hasArg(OPT_remove_internal) || Args.hasArg(OPT_create_public);
  bool KeepOnlyInternal = Args.hasArg(OPT_keep_only_internal);
  bool Verbose = Args.hasArg(OPT_verbose);

  if (RemoveInternal && KeepOnlyInternal)
    reportError("cannot specify both -removeInternal and -keepOnlyInternal");

  if (InputSpecs.empty())
    reportError("no input files or directories specified (use -i <path>)");
  if (OutDir.empty())
    reportError("no output directory specified (use -o <dir>)");

  // 1. Collect all input .winmd files.
  std::vector<std::string> InputFiles;
  for (const auto &Spec : InputSpecs)
    collectWinMDFiles(Spec, InputFiles);
  if (InputFiles.empty())
    reportError("no .winmd files found in input path(s)");

  // 2. Read & parse all input .winmd files once.
  std::vector<WinMDFile> ParsedInputs;
  ParsedInputs.reserve(InputFiles.size());
  for (const auto &Path : InputFiles) {
    if (Verbose)
      outs() << "llvm-mdmerge: reading " << Path << "\n";
    auto Buf = MemoryBuffer::getFile(Path);
    if (!Buf)
      reportError("cannot open '" + Path + "': " + Buf.getError().message());
    auto Bytes = arrayRefFromStringRef((*Buf)->getBuffer());
    auto Parsed = parseWinMD(Bytes);
    if (!Parsed)
      reportError("invalid WinMD '" + Path +
                  "': " + toString(Parsed.takeError()));
    ParsedInputs.push_back(std::move(*Parsed));
  }

  // 3. Discover namespaces and partition mapping according to -n <depth>.
  std::set<std::string> Partitions;
  StringMap<std::string> ExternalPartitions;
  for (const auto &In : ParsedInputs) {
    for (const auto &TD : In.Tables.TypeDefs) {
      StringRef NS = In.getString(TD.TypeNamespace);
      StringRef Name = In.getString(TD.TypeName);
      if (Name == "<Module>" || NS.empty())
        continue;
      std::string Part = computeNamespacePartition(NS, Depth);
      Partitions.insert(Part);
      ExternalPartitions[NS] = Part;
    }
  }

  if (Partitions.empty()) {
    // Fallback if types live in the global namespace.
    std::string DefaultName = sys::path::stem(InputFiles[0]).str();
    Partitions.insert(DefaultName);
  }

  // 4. Merge each partition using llvm::object::winmd::mergeWinMD.
  struct OutputPartition {
    std::string Name;
    std::vector<uint8_t> Bytes;
    std::optional<WinMDFile> Parsed;
  };
  std::vector<OutputPartition> Outputs;
  bool NeedParsedOutputs = Validate || RemoveInternal || KeepOnlyInternal;

  for (const auto &PartName : Partitions) {
    SmallVector<const WinMDFile *, 16> PartInputs;
    if (ExternalPartitions.empty()) {
      for (const auto &In : ParsedInputs)
        PartInputs.push_back(&In);
    } else {
      for (const auto &In : ParsedInputs) {
        bool Matches = false;
        for (const auto &TD : In.Tables.TypeDefs) {
          StringRef NS = In.getString(TD.TypeNamespace);
          StringRef Name = In.getString(TD.TypeName);
          if (Name == "<Module>" || NS.empty())
            continue;
          if (computeNamespacePartition(NS, Depth) == PartName) {
            Matches = true;
            break;
          }
        }
        if (Matches)
          PartInputs.push_back(&In);
      }
    }

    MergeOptions MOpts;
    MOpts.AssemblyName = PartName;
    MOpts.RejectDuplicateTypes = RejectDup;
    MOpts.RemoveInternal = RemoveInternal;
    MOpts.KeepOnlyInternal = KeepOnlyInternal;
    if (!MetadataVersion.empty())
      MOpts.WriteOpts.VersionString = MetadataVersion;
    MOpts.NamespaceFilter =
        (ExternalPartitions.empty() ? std::string() : PartName);
    MOpts.ExternalPartitions = ExternalPartitions;

    auto MergedOrErr = mergeWinMD(PartInputs, MOpts);
    if (!MergedOrErr)
      reportError(toString(MergedOrErr.takeError()));

    std::optional<WinMDFile> ParsedOut;
    if (NeedParsedOutputs) {
      auto ParsedOrErr = parseWinMD(*MergedOrErr);
      if (!ParsedOrErr)
        reportError("internal error: generated invalid WinMD for '" + PartName +
                    "': " + toString(ParsedOrErr.takeError()));
      // Skip partitions whose types were all stripped by -removeInternal or
      // -keepOnlyInternal.
      if ((RemoveInternal || KeepOnlyInternal) &&
          ParsedOrErr->Tables.TypeDefs.size() <= 1) {
        if (Verbose)
          outs() << "llvm-mdmerge: skipping empty partition " << PartName
                 << "\n";
        continue;
      }
      ParsedOut = std::move(*ParsedOrErr);
    }

    Outputs.push_back(
        {PartName, std::move(*MergedOrErr), std::move(ParsedOut)});
  }

  // 5. Optional metadata reference validation (-v).
  if (Validate) {
    std::vector<WinMDFile> RefFiles;
    for (const auto &Dir : MetadataDirs) {
      std::vector<std::string> RefPaths;
      collectWinMDFiles(Dir, RefPaths);
      for (const auto &RP : RefPaths) {
        auto Buf = MemoryBuffer::getFile(RP);
        if (!Buf)
          reportError("cannot open metadata reference '" + RP +
                      "': " + Buf.getError().message());
        auto Bytes = arrayRefFromStringRef((*Buf)->getBuffer());
        auto Parsed = parseWinMD(Bytes);
        if (!Parsed)
          reportError("invalid metadata reference '" + RP +
                      "': " + toString(Parsed.takeError()));
        RefFiles.push_back(std::move(*Parsed));
      }
    }

    std::vector<const WinMDFile *> AllKnown;
    for (const auto &RF : RefFiles)
      AllKnown.push_back(&RF);
    for (const auto &Out : Outputs)
      AllKnown.push_back(&*Out.Parsed);

    bool HasValidationError = false;
    for (const auto &Out : Outputs) {
      auto Errs = validateWinMDReferences(*Out.Parsed, AllKnown, Partial);
      for (const auto &E : Errs) {
        HasValidationError = true;
        WithColor::error(errs(), "llvm-mdmerge")
            << "unresolved type '"
            << (E.Namespace.empty() ? E.Name : (E.Namespace + "." + E.Name))
            << "' referenced from '" << Out.Name << ".winmd'"
            << (E.Scope.empty() ? "" : (" (scope '" + E.Scope + "')")) << "\n";
      }
    }
    if (HasValidationError)
      return 2;
  }

  // 6. Write output .winmd files to OutDir.
  if (std::error_code EC = sys::fs::create_directories(OutDir))
    reportError("cannot create output directory '" + OutDir +
                "': " + EC.message());

  for (const auto &Out : Outputs) {
    SmallString<256> OutPath(OutDir);
    sys::path::append(OutPath, Out.Name + ".winmd");
    if (Verbose)
      outs() << "llvm-mdmerge: writing " << OutPath << " (" << Out.Bytes.size()
             << " bytes)\n";
    writeOutputBytes(OutPath, Out.Bytes);
  }

  return 0;
}
