//===- DriverUtils.cpp ----------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file contains utility functions for the driver. Because there
// are so many small functions, we created this separate file to make
// Driver.cpp less cluttered.
//
//===----------------------------------------------------------------------===//

#include "COFFLinkerContext.h"
#include "Driver.h"
#include "Symbols.h"
#include "lld/Common/ErrorHandler.h"
#include "lld/Common/Memory.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringSwitch.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/IR/Mangler.h"
#include "llvm/Object/COFF.h"
#include "llvm/Object/WindowsResource.h"
#include "llvm/Option/Arg.h"
#include "llvm/Option/ArgList.h"
#include "llvm/Option/Option.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/ConvertUTF.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/Process.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/WindowsManifest/WindowsManifestMerger.h"
#include <memory>
#include <optional>

using namespace llvm::COFF;
using namespace llvm::object;
using namespace llvm::opt;
using namespace llvm;
using llvm::sys::Process;

namespace lld {
namespace coff {
namespace {

const uint16_t SUBLANG_ENGLISH_US = 0x0409;
const uint16_t RT_MANIFEST = 24;

class Executor {
public:
  explicit Executor(StringRef s) : prog(saver().save(s)) {}
  void add(StringRef s) { args.push_back(saver().save(s)); }
  void add(std::string &s) { args.push_back(saver().save(s)); }
  void add(Twine s) { args.push_back(saver().save(s)); }
  void add(const char *s) { args.push_back(saver().save(s)); }

  void run() {
    ErrorOr<std::string> exeOrErr = sys::findProgramByName(prog);
    if (auto ec = exeOrErr.getError())
      fatal("unable to find " + prog + " in PATH: " + ec.message());
    StringRef exe = saver().save(*exeOrErr);
    args.insert(args.begin(), exe);

    if (sys::ExecuteAndWait(args[0], args) != 0)
      fatal("ExecuteAndWait failed: " +
            llvm::join(args.begin(), args.end(), " "));
  }

private:
  StringRef prog;
  std::vector<StringRef> args;
};

} // anonymous namespace

// Parses a string in the form of "<integer>[,<integer>]" or "@<file>,<key>".
void LinkerDriver::parseBase(StringRef arg) {
  if (!arg.starts_with("@")) {
    parseNumbers(arg, &ctx.config.imageBase);
    return;
  }
  auto [filename, key] = arg.drop_front().split(',');
  filename = filename.trim('"');
  if (filename.empty() || key.empty()) {
    Fatal(ctx) << "/base: invalid argument: " << arg;
    return;
  }
  ErrorOr<std::unique_ptr<MemoryBuffer>> mbOrErr =
      MemoryBuffer::getFile(filename);
  if (!mbOrErr) {
    StringRef resolved = findFile(filename);
    if (resolved != filename)
      mbOrErr = MemoryBuffer::getFile(resolved);
  }
  if (!mbOrErr) {
    Fatal(ctx) << "/base: could not open '" << filename
               << "': " << mbOrErr.getError().message();
    return;
  }
  MemoryBufferRef mbref = takeBuffer(std::move(*mbOrErr));
  StringRef content = mbref.getBuffer();
  std::string decoded;
  if (content.starts_with("\xEF\xBB\xBF")) {
    content = content.drop_front(3);
  } else if (hasUTF16ByteOrderMark(
                 ArrayRef<char>(content.data(), content.size()))) {
    if (convertUTF16ToUTF8String(
            ArrayRef<char>(content.data(), content.size()), decoded)) {
      content = decoded;
      content.consume_front("\xEF\xBB\xBF");
    }
  }
  while (!content.empty()) {
    auto [line, rest] = content.split('\n');
    content = rest;
    line = line.split(';').first.trim();
    if (line.empty())
      continue;
    SmallVector<StringRef, 4> tokens;
    llvm::SplitString(line, tokens);
    if (!tokens.empty() && tokens[0].equals_insensitive(key)) {
      if (tokens.size() < 2)
        Fatal(ctx) << "/base: missing address for key '" << key << "' in "
                   << filename;
      if (tokens[1].getAsInteger(0, ctx.config.imageBase))
        Fatal(ctx) << "/base: invalid address '" << tokens[1] << "' for key '"
                   << key << "' in " << filename;
      uint64_t sizeVal = 0;
      if (tokens.size() >= 3 && tokens[2].getAsInteger(0, sizeVal))
        Fatal(ctx) << "/base: invalid size '" << tokens[2] << "' for key '"
                   << key << "' in " << filename;
      return;
    }
  }
  Warn(ctx, 4198) << "/base: key '" << key << "' not found in " << filename
                  << "; using default base address [LNK4198]";
}

// Parses a string in the form of "<integer>[,<integer>]".
void LinkerDriver::parseNumbers(StringRef arg, uint64_t *addr, uint64_t *size) {
  auto [s1, s2] = arg.split(',');
  if (s1.getAsInteger(0, *addr))
    Fatal(ctx) << "invalid number: " << s1;
  if (size && !s2.empty() && s2.getAsInteger(0, *size))
    Fatal(ctx) << "invalid number: " << s2;
}

// Parses a string in the form of "<integer>[.<integer>]".
// If second number is not present, Minor is set to 0.
void LinkerDriver::parseVersion(StringRef arg, uint32_t *major,
                                uint32_t *minor) {
  auto [s1, s2] = arg.split('.');
  if (s1.getAsInteger(10, *major) || *major > 0xFFFF) {
    Err(ctx) << "invalid number: " << s1;
    return;
  }
  *minor = 0;
  if (arg.contains('.') && s2.empty()) {
    Err(ctx) << "invalid number: " << arg;
    return;
  }
  if (!s2.empty() && (s2.getAsInteger(10, *minor) || *minor > 0xFFFF)) {
    Err(ctx) << "invalid number: " << s2;
    return;
  }
}

void LinkerDriver::parseGuard(StringRef fullArg) {
  SmallVector<StringRef, 1> splitArgs;
  fullArg.split(splitArgs, ",");
  for (StringRef arg : splitArgs) {
    if (arg.equals_insensitive("no"))
      ctx.config.guardCF = GuardCFLevel::Off;
    else if (arg.equals_insensitive("nolongjmp"))
      ctx.config.guardCF &= ~GuardCFLevel::LongJmp;
    else if (arg.equals_insensitive("noehcont"))
      ctx.config.guardCF &= ~GuardCFLevel::EHCont;
    else if (arg.equals_insensitive("cf") || arg.equals_insensitive("longjmp"))
      ctx.config.guardCF |= GuardCFLevel::CF | GuardCFLevel::LongJmp;
    else if (arg.equals_insensitive("ehcont"))
      ctx.config.guardCF |= GuardCFLevel::CF | GuardCFLevel::EHCont;
    else
      Fatal(ctx) << "invalid argument to /guard: " << arg;
  }
}

// Parses a string in the form of "<subsystem>[,<integer>[.<integer>]]".
void LinkerDriver::parseSubsystem(StringRef arg, WindowsSubsystem *sys,
                                  uint32_t *major, uint32_t *minor,
                                  bool *gotVersion) {
  auto [sysStr, ver] = arg.split(',');
  std::string sysStrLower = sysStr.lower();
  *sys = StringSwitch<WindowsSubsystem>(sysStrLower)
             .Case("boot_application", IMAGE_SUBSYSTEM_WINDOWS_BOOT_APPLICATION)
             .Case("console", IMAGE_SUBSYSTEM_WINDOWS_CUI)
             .Case("default", IMAGE_SUBSYSTEM_UNKNOWN)
             .Case("efi_application", IMAGE_SUBSYSTEM_EFI_APPLICATION)
             .Case("efi_boot_service_driver",
                   IMAGE_SUBSYSTEM_EFI_BOOT_SERVICE_DRIVER)
             .Case("efi_rom", IMAGE_SUBSYSTEM_EFI_ROM)
             .Case("efi_runtime_driver", IMAGE_SUBSYSTEM_EFI_RUNTIME_DRIVER)
             .Case("native", IMAGE_SUBSYSTEM_NATIVE)
             .Case("posix", IMAGE_SUBSYSTEM_POSIX_CUI)
             .Case("windows", IMAGE_SUBSYSTEM_WINDOWS_GUI)
             .Case("xbox", IMAGE_SUBSYSTEM_XBOX)
             .Default(IMAGE_SUBSYSTEM_UNKNOWN);
  if (*sys == IMAGE_SUBSYSTEM_UNKNOWN && sysStrLower != "default")
    Fatal(ctx) << "unknown subsystem: " << sysStr;
  if (!ver.empty())
    parseVersion(ver, major, minor);
  if (gotVersion)
    *gotVersion = !ver.empty();
}

// Parse a string of the form of "<from>=<to>".
// Results are directly written to Config.
void LinkerDriver::parseMerge(StringRef s, bool isExplicit) {
  auto [from, to] = s.split('=');
  if (from.empty() || to.empty())
    Fatal(ctx) << "/merge: invalid argument: " << s;
  if (from == ".rsrc" || to == ".rsrc")
    Fatal(ctx) << "/merge: cannot merge '.rsrc' with any section";
  if (from == ".reloc" || to == ".reloc")
    Fatal(ctx) << "/merge: cannot merge '.reloc' with any section";
  if (from == ".didat" || to == ".didat") {
    Err(ctx) << "/merge: cannot merge '.didat' with any section";
    return;
  }
  auto pair = ctx.config.merge.insert(std::make_pair(from, to));
  bool inserted = pair.second;
  if (!inserted) {
    StringRef existing = pair.first->second;
    if (existing != to)
      Warn(ctx) << s << ": already merged into " << existing;
  }
  if (isExplicit && pair.first->second == to)
    ctx.config.explicitMerge.insert(from);
}

void LinkerDriver::parsePDBPageSize(StringRef s) {
  int v;
  if (s.getAsInteger(0, v)) {
    Err(ctx) << "/pdbpagesize: invalid argument: " << s;
    return;
  }
  if (v != 4096 && v != 8192 && v != 16384 && v != 32768) {
    Err(ctx) << "/pdbpagesize: invalid argument: " << s;
    return;
  }

  ctx.config.pdbPageSize = v;
}

static void parseSectionAttributes(COFFLinkerContext &ctx, StringRef s,
                                   uint32_t &explicitSet,
                                   uint32_t &explicitClear) {
  const uint32_t rwx =
      IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_WRITE | IMAGE_SCN_MEM_EXECUTE;
  explicitSet = 0;
  explicitClear = 0;

  bool hasRWX = false;
  bool negated = false;
  // In link.exe, '!' toggles negation state for all subsequent attribute
  // letters in the token (e.g. "!DP" negates both D and P, while "!D!P"
  // negates D and toggles back to positive P).
  for (char c : s.lower()) {
    if (c == '!') {
      negated = !negated;
      continue;
    }

    uint32_t mask;
    bool enable = !negated;
    switch (c) {
    case 'd':
      mask = IMAGE_SCN_MEM_DISCARDABLE;
      break;
    case 'e':
      mask = IMAGE_SCN_MEM_EXECUTE;
      if (!negated)
        hasRWX = true;
      break;
    case 'k':
      mask = IMAGE_SCN_MEM_NOT_CACHED;
      enable = negated;
      break;
    case 'p':
      mask = IMAGE_SCN_MEM_NOT_PAGED;
      enable = negated;
      break;
    case 'r':
      mask = IMAGE_SCN_MEM_READ;
      if (!negated)
        hasRWX = true;
      break;
    case 's':
      mask = IMAGE_SCN_MEM_SHARED;
      break;
    case 'w':
      mask = IMAGE_SCN_MEM_WRITE;
      if (!negated)
        hasRWX = true;
      break;
    default:
      Fatal(ctx) << "/section: invalid argument: " << s;
      return;
    }

    if (enable) {
      explicitSet |= mask;
      explicitClear &= ~mask;
    } else {
      explicitClear |= mask;
      explicitSet &= ~mask;
    }
  }

  // Specifying any R/W/E attribute opts into replacing that group. Otherwise
  // link.exe preserves the section's existing R/W/E permissions.
  if (hasRWX)
    explicitClear |= rwx & ~explicitSet;
}

// Parses /section option argument: name,[attrs][,ALIGN=#].
void LinkerDriver::parseSection(StringRef s) {
  auto [name, rest] = s.split(',');
  if (name.empty() || rest.empty())
    Fatal(ctx) << "/section: invalid argument: " << s;
  auto [attrs, alignPart] = rest.split(',');
  if (alignPart.empty() && attrs.starts_with_insensitive("align=")) {
    alignPart = attrs;
    attrs = "";
  }
  if (attrs.empty() && alignPart.empty())
    Fatal(ctx) << "/section: invalid argument: " << s;
  auto &secAttr = ctx.config.section[name];
  if (!attrs.empty()) {
    uint32_t explicitSet = 0, explicitClear = 0;
    parseSectionAttributes(ctx, attrs, explicitSet, explicitClear);
    secAttr.hasAttrs = true;
    secAttr.set = (secAttr.set & ~explicitClear) | explicitSet;
    secAttr.clear = (secAttr.clear & ~explicitSet) | explicitClear;
  }
  if (!alignPart.empty()) {
    if (alignPart.contains(',') ||
        !alignPart.consume_front_insensitive("align="))
      Fatal(ctx) << "/section: invalid argument: " << s;
    uint64_t alignVal = 0;
    if (alignPart.empty() || alignPart.getAsInteger(0, alignVal) ||
        !isPowerOf2_64(alignVal) || alignVal > 0x10000)
      Fatal(ctx) << "/section: invalid alignment: " << s;
    secAttr.align = alignVal;
  }
}

// Parses /sectionlayout: option argument.
void LinkerDriver::parseSectionLayout(StringRef path) {
  if (path.starts_with("@"))
    path = path.substr(1);
  std::unique_ptr<MemoryBuffer> layoutFile =
      CHECK(MemoryBuffer::getFile(path), "could not open " + path);
  StringRef content = layoutFile->getBuffer();
  int index = 0;

  while (!content.empty()) {
    size_t pos = content.find_first_of("\r\n");
    StringRef line;

    if (pos == StringRef::npos) {
      line = content;
      content = StringRef();
    } else {
      line = content.substr(0, pos);
      content = content.substr(pos).ltrim("\r\n");
    }

    line = line.trim();
    if (line.empty())
      continue;

    StringRef sectionName = line.split(' ').first;

    if (ctx.config.sectionOrder.count(sectionName.str())) {
      Warn(ctx) << "duplicate section '" << sectionName.str()
                << "' in section layout file, ignoring";
      continue;
    }

    ctx.config.sectionOrder[sectionName.str()] = index++;
  }
}

void LinkerDriver::parseDosStub(StringRef path) {
  std::unique_ptr<MemoryBuffer> stub =
      CHECK(MemoryBuffer::getFile(path), "could not open " + path);
  size_t bufferSize = stub->getBufferSize();
  const char *bufferStart = stub->getBufferStart();
  // MS link.exe compatibility:
  // 1. stub must be greater than or equal to 64 bytes
  // 2. stub must start with a valid dos signature 'MZ'
  if (bufferSize < 64)
    Err(ctx) << "/stub: stub must be greater than or equal to 64 bytes: "
             << path;
  if (bufferStart[0] != 'M' || bufferStart[1] != 'Z')
    Err(ctx) << "/stub: invalid DOS signature: " << path;
  ctx.config.dosStub = std::move(stub);
}

// Parses /functionpadmin option argument.
void LinkerDriver::parseFunctionPadMin(llvm::opt::Arg *a) {
  StringRef arg = a->getNumValues() ? a->getValue() : "";
  if (!arg.empty()) {
    // Optional padding in bytes is given.
    if (arg.getAsInteger(0, ctx.config.functionPadMin)) {
      Err(ctx) << "/functionpadmin: invalid argument: " << arg;
      return;
    }
    if (ctx.config.functionPadMin != 0)
      return;
  }
  // No optional argument (or :0) given.
  // Set default padding based on machine, similar to link.exe.
  // There is no default padding for ARM platforms.
  if (ctx.config.machine == I386) {
    ctx.config.functionPadMin = 5;
  } else if (ctx.config.machine == AMD64) {
    ctx.config.functionPadMin = 6;
  } else if (ctx.config.machine == RISCV64) {
    ctx.config.functionPadMin = 8;
  } else {
    Err(ctx) << "/functionpadmin: invalid argument for this machine: " << arg;
  }
}

// Parses /exportpadmin option argument.
void LinkerDriver::parseExportPadMin(llvm::opt::Arg *a) {
  StringRef arg = a->getNumValues() ? a->getValue() : "";
  if (!arg.empty()) {
    if (arg.getAsInteger(0, ctx.config.exportPadMin)) {
      Err(ctx) << "/exportpadmin: invalid argument: " << arg;
      return;
    }
    if (ctx.config.exportPadMin != 0)
      return;
  }
  if (ctx.config.machine == I386) {
    ctx.config.exportPadMin = 5;
  } else if (ctx.config.machine == AMD64) {
    ctx.config.exportPadMin = 6;
  } else if (ctx.config.machine == RISCV64) {
    ctx.config.exportPadMin = 8;
  } else {
    Err(ctx) << "/exportpadmin: invalid argument for this machine: " << arg;
  }
}

// Parses /dependentloadflag option argument.
void LinkerDriver::parseDependentLoadFlags(llvm::opt::Arg *a) {
  StringRef arg = a->getNumValues() ? a->getValue() : "";
  if (!arg.empty()) {
    if (arg.getAsInteger(0, ctx.config.dependentLoadFlags))
      Err(ctx) << "/dependentloadflag: invalid argument: " << arg;
    return;
  }
  // MSVC linker reports error "no argument specified", although MSDN describes
  // argument as optional.
  Err(ctx) << "/dependentloadflag: no argument specified";
}

// Parses a string in the form of "EMBED[,=<integer>]|NO".
// Results are directly written to
// Config.
void LinkerDriver::parseManifest(StringRef arg) {
  if (arg.equals_insensitive("no")) {
    ctx.config.manifest = Configuration::No;
    return;
  }
  if (!arg.starts_with_insensitive("embed"))
    Fatal(ctx) << "invalid option " << arg;
  ctx.config.manifest = Configuration::Embed;
  arg = arg.substr(strlen("embed"));
  if (arg.empty())
    return;
  if (!arg.starts_with_insensitive(",id="))
    Fatal(ctx) << "invalid option " << arg;
  arg = arg.substr(strlen(",id="));
  if (arg.getAsInteger(0, ctx.config.manifestID))
    Fatal(ctx) << "invalid option " << arg;
}

// Parses a string in the form of "level=<string>|uiAccess=<string>|NO".
// Results are directly written to Config.
void LinkerDriver::parseManifestUAC(StringRef arg) {
  if (arg.equals_insensitive("no")) {
    ctx.config.manifestUAC = false;
    return;
  }
  for (;;) {
    arg = arg.ltrim();
    if (arg.empty())
      return;
    if (arg.consume_front_insensitive("level=")) {
      std::tie(ctx.config.manifestLevel, arg) = arg.split(" ");
      continue;
    }
    if (arg.consume_front_insensitive("uiaccess=")) {
      std::tie(ctx.config.manifestUIAccess, arg) = arg.split(" ");
      continue;
    }
    Fatal(ctx) << "invalid option " << arg;
  }
}

// Parses a string in the form of "cd|net[,(cd|net)]*"
// Results are directly written to Config.
void LinkerDriver::parseSwaprun(StringRef arg) {
  do {
    auto [swaprun, newArg] = arg.split(',');
    if (swaprun.equals_insensitive("cd"))
      ctx.config.swaprunCD = true;
    else if (swaprun.equals_insensitive("net"))
      ctx.config.swaprunNet = true;
    else if (swaprun.empty())
      Err(ctx) << "/swaprun: missing argument";
    else
      Err(ctx) << "/swaprun: invalid argument: " << swaprun;
    // To catch trailing commas, e.g. `/spawrun:cd,`
    if (newArg.empty() && arg.ends_with(","))
      Err(ctx) << "/swaprun: missing argument";
    arg = newArg;
  } while (!arg.empty());
}

void LinkerDriver::parseSameAddress(StringRef arg) {
  auto mangledName = getArm64ECMangledFunctionName(arg);
  Symbol *sym = ctx.symtab.addUndefined(mangledName ? *mangledName : arg);

  // MSVC appears to generate thunks even for non-hybrid ARM64EC images.
  // As a side effect, the native symbol is pulled in. Since this is used
  // in the CRT for thread-local constructors, it results in the image
  // containing unnecessary native code. As these thunks don't appear to
  // be useful, we limit this behavior to actual hybrid targets. This may
  // change if compatibility becomes necessary.
  if (ctx.config.machine != ARM64X)
    return;
  Symbol *nativeSym = ctx.hybridSymtab->addUndefined(arg);
  ctx.config.sameAddresses.emplace_back(sym, nativeSym);
}

// An RAII temporary file class that automatically removes a temporary file.
namespace {
class TemporaryFile {
public:
  TemporaryFile(COFFLinkerContext &ctx, StringRef prefix, StringRef extn,
                StringRef contents = "")
      : ctx(ctx) {
    SmallString<128> s;
    if (auto ec = sys::fs::createTemporaryFile("lld-" + prefix, extn, s))
      Fatal(ctx) << "cannot create a temporary file: " << ec.message();
    path = std::string(s);

    if (!contents.empty()) {
      std::error_code ec;
      raw_fd_ostream os(path, ec, sys::fs::OF_None);
      if (ec)
        Fatal(ctx) << "failed to open " << path << ": " << ec.message();
      os << contents;
    }
  }

  TemporaryFile(TemporaryFile &&obj) noexcept : ctx(obj.ctx) {
    std::swap(path, obj.path);
  }

  ~TemporaryFile() {
    if (path.empty())
      return;
    if (sys::fs::remove(path))
      Fatal(ctx) << "failed to remove " << path;
  }

  // Returns a memory buffer of this temporary file.
  // Note that this function does not leave the file open,
  // so it is safe to remove the file immediately after this function
  // is called (you cannot remove an opened file on Windows.)
  std::unique_ptr<MemoryBuffer> getMemoryBuffer() {
    // IsVolatile=true forces MemoryBuffer to not use mmap().
    return CHECK(MemoryBuffer::getFile(path, /*IsText=*/false,
                                       /*RequiresNullTerminator=*/false,
                                       /*IsVolatile=*/true),
                 "could not open " + path);
  }

  COFFLinkerContext &ctx;
  std::string path;
};
}

std::string LinkerDriver::createDefaultXml() {
  std::string ret;
  raw_string_ostream os(ret);

  // Emit the XML. Note that we do *not* verify that the XML attributes are
  // syntactically correct. This is intentional for link.exe compatibility.
  os << "<?xml version=\"1.0\" standalone=\"yes\"?>\n"
     << "<assembly xmlns=\"urn:schemas-microsoft-com:asm.v1\"\n"
     << "          manifestVersion=\"1.0\">\n";
  if (ctx.config.manifestUAC) {
    os << "  <trustInfo xmlns=\"urn:schemas-microsoft-com:asm.v3\">\n"
       << "    <security>\n"
       << "      <requestedPrivileges>\n"
       << "         <requestedExecutionLevel level=" << ctx.config.manifestLevel
       << " uiAccess=" << ctx.config.manifestUIAccess << "/>\n"
       << "      </requestedPrivileges>\n"
       << "    </security>\n"
       << "  </trustInfo>\n";
  }
  for (auto manifestDependency : ctx.config.manifestDependencies) {
    os << "  <dependency>\n"
       << "    <dependentAssembly>\n"
       << "      <assemblyIdentity " << manifestDependency << " />\n"
       << "    </dependentAssembly>\n"
       << "  </dependency>\n";
  }
  os << "</assembly>\n";
  return ret;
}

std::string
LinkerDriver::createManifestXmlWithInternalMt(StringRef defaultXml) {
  std::unique_ptr<MemoryBuffer> defaultXmlCopy =
      MemoryBuffer::getMemBufferCopy(defaultXml);

  windows_manifest::WindowsManifestMerger merger;
  if (auto e = merger.merge(*defaultXmlCopy))
    Fatal(ctx) << "internal manifest tool failed on default xml: "
               << toString(std::move(e));

  for (StringRef filename : ctx.config.manifestInput) {
    std::unique_ptr<MemoryBuffer> manifest =
        check(MemoryBuffer::getFile(filename));
    // Call takeBuffer to include in /reproduce: output if applicable.
    if (auto e = merger.merge(takeBuffer(std::move(manifest))))
      Fatal(ctx) << "internal manifest tool failed on file " << filename << ": "
                 << toString(std::move(e));
  }

  return std::string(merger.getMergedManifest()->getBuffer());
}

std::string
LinkerDriver::createManifestXmlWithExternalMt(StringRef defaultXml) {
  // Create the default manifest file as a temporary file.
  TemporaryFile Default(ctx, "defaultxml", "manifest");
  std::error_code ec;
  raw_fd_ostream os(Default.path, ec, sys::fs::OF_TextWithCRLF);
  if (ec)
    Fatal(ctx) << "failed to open " << Default.path << ": " << ec.message();
  os << defaultXml;
  os.close();

  // Merge user-supplied manifests if they are given.  Since libxml2 is not
  // enabled, we must shell out to Microsoft's mt.exe tool.
  TemporaryFile user(ctx, "user", "manifest");

  Executor e("mt.exe");
  e.add("/manifest");
  e.add(Default.path);
  for (StringRef filename : ctx.config.manifestInput) {
    e.add("/manifest");
    e.add(filename);

    // Manually add the file to the /reproduce: tar if needed.
    if (tar)
      if (auto mbOrErr = MemoryBuffer::getFile(filename))
        takeBuffer(std::move(*mbOrErr));
  }
  e.add("/nologo");
  e.add("/out:" + StringRef(user.path));
  e.run();

  return std::string(
      CHECK(MemoryBuffer::getFile(user.path), "could not open " + user.path)
          .get()
          ->getBuffer());
}

std::string LinkerDriver::createManifestXml() {
  std::string defaultXml = createDefaultXml();
  if (ctx.config.manifestInput.empty())
    return defaultXml;

  if (windows_manifest::isAvailable())
    return createManifestXmlWithInternalMt(defaultXml);

  return createManifestXmlWithExternalMt(defaultXml);
}

std::unique_ptr<WritableMemoryBuffer>
LinkerDriver::createMemoryBufferForManifestRes(size_t manifestSize) {
  size_t resSize = alignTo(
      object::WIN_RES_MAGIC_SIZE + object::WIN_RES_NULL_ENTRY_SIZE +
          sizeof(object::WinResHeaderPrefix) + sizeof(object::WinResIDs) +
          sizeof(object::WinResHeaderSuffix) + manifestSize,
      object::WIN_RES_DATA_ALIGNMENT);
  return WritableMemoryBuffer::getNewMemBuffer(resSize, ctx.config.outputFile +
                                                            ".manifest.res");
}

static void writeResFileHeader(char *&buf) {
  memcpy(buf, COFF::WinResMagic, sizeof(COFF::WinResMagic));
  buf += sizeof(COFF::WinResMagic);
  memset(buf, 0, object::WIN_RES_NULL_ENTRY_SIZE);
  buf += object::WIN_RES_NULL_ENTRY_SIZE;
}

static void writeResEntryHeader(char *&buf, size_t manifestSize,
                                int manifestID) {
  // Write the prefix.
  auto *prefix = reinterpret_cast<object::WinResHeaderPrefix *>(buf);
  prefix->DataSize = manifestSize;
  prefix->HeaderSize = sizeof(object::WinResHeaderPrefix) +
                       sizeof(object::WinResIDs) +
                       sizeof(object::WinResHeaderSuffix);
  buf += sizeof(object::WinResHeaderPrefix);

  // Write the Type/Name IDs.
  auto *iDs = reinterpret_cast<object::WinResIDs *>(buf);
  iDs->setType(RT_MANIFEST);
  iDs->setName(manifestID);
  buf += sizeof(object::WinResIDs);

  // Write the suffix.
  auto *suffix = reinterpret_cast<object::WinResHeaderSuffix *>(buf);
  suffix->DataVersion = 0;
  suffix->MemoryFlags = object::WIN_RES_PURE_MOVEABLE;
  suffix->Language = SUBLANG_ENGLISH_US;
  suffix->Version = 0;
  suffix->Characteristics = 0;
  buf += sizeof(object::WinResHeaderSuffix);
}

// Create a resource file containing a manifest XML.
std::unique_ptr<MemoryBuffer> LinkerDriver::createManifestRes() {
  std::string manifest = createManifestXml();

  std::unique_ptr<WritableMemoryBuffer> res =
      createMemoryBufferForManifestRes(manifest.size());

  char *buf = res->getBufferStart();
  writeResFileHeader(buf);
  writeResEntryHeader(buf, manifest.size(), ctx.config.manifestID);

  // Copy the manifest data into the .res file.
  std::copy(manifest.begin(), manifest.end(), buf);
  return std::move(res);
}

static std::string extractEmbeddedIDL(ArrayRef<ArrayRef<uint8_t>> blobs) {
  std::vector<std::string> imports;
  StringSet<> seenImports;
  std::string topBlocks;
  std::string libName;
  std::string libAttrs;
  std::string libBlocks;
  std::string rawText;

  auto readU32 = [](ArrayRef<uint8_t> d, size_t &pos, uint32_t &out) -> bool {
    if (pos + 4 > d.size())
      return false;
    out = support::endian::read32le(d.data() + pos);
    pos += 4;
    return true;
  };
  auto readLenStr = [&](ArrayRef<uint8_t> d, size_t &pos,
                        StringRef &out) -> bool {
    uint32_t len = 0;
    if (!readU32(d, pos, len) || pos + len > d.size())
      return false;
    StringRef s(reinterpret_cast<const char *>(d.data() + pos), len);
    pos += len;
    while (!s.empty() && s.back() == '\0')
      s = s.drop_back();
    out = s;
    return true;
  };

  for (ArrayRef<uint8_t> blob : blobs) {
    if (blob.size() >= 9 && blob[0] == '>' && blob[1] == '\n' &&
        blob[2] == '1' && blob[3] == 0x01) {
      size_t pos = 5; // 4-byte magic + 1-byte flags/version
      uint32_t numImports = 0;
      if (!readU32(blob, pos, numImports))
        continue;
      bool ok = true;
      for (uint32_t i = 0; i < numImports; ++i) {
        if (pos >= blob.size()) {
          ok = false;
          break;
        }
        ++pos; // import kind byte
        StringRef imp;
        if (!readLenStr(blob, pos, imp)) {
          ok = false;
          break;
        }
        if (!imp.empty() && seenImports.insert(imp).second)
          imports.push_back(imp.str());
      }
      if (!ok)
        continue;

      uint32_t numBlocks = 0;
      if (!readU32(blob, pos, numBlocks))
        continue;
      for (uint32_t i = 0; i < numBlocks; ++i) {
        if (pos >= blob.size()) {
          ok = false;
          break;
        }
        ++pos; // block kind byte
        StringRef blk;
        if (!readLenStr(blob, pos, blk)) {
          ok = false;
          break;
        }
        topBlocks += blk;
        if (!blk.ends_with("\n"))
          topBlocks += '\n';
      }
      if (!ok)
        continue;

      StringRef curLibName, curLibAttrs;
      if (readLenStr(blob, pos, curLibName)) {
        if (!curLibName.empty() && libName.empty())
          libName = curLibName.str();
        if (readLenStr(blob, pos, curLibAttrs)) {
          if (!curLibAttrs.empty() && libAttrs.empty())
            libAttrs = curLibAttrs.str();
          uint32_t numLibBlocks = 0;
          if (readU32(blob, pos, numLibBlocks)) {
            for (uint32_t i = 0; i < numLibBlocks; ++i) {
              if (pos < blob.size())
                ++pos; // kind byte
              StringRef lb;
              if (!readLenStr(blob, pos, lb))
                break;
              libBlocks += lb;
              if (!lb.ends_with("\n"))
                libBlocks += '\n';
            }
          }
        }
      }
    } else {
      StringRef s(reinterpret_cast<const char *>(blob.data()), blob.size());
      while (!s.empty() && s.back() == '\0')
        s = s.drop_back();
      if (!s.empty()) {
        rawText += s;
        if (!s.ends_with("\n"))
          rawText += '\n';
      }
    }
  }

  std::string result;
  for (const std::string &imp : imports)
    result += "import \"" + imp + "\";\n";
  if (!imports.empty())
    result += '\n';
  result += topBlocks;
  if (!libName.empty()) {
    if (!libAttrs.empty()) {
      result += libAttrs;
      if (!StringRef(libAttrs).ends_with("\n"))
        result += '\n';
    }
    result += "library " + libName + "\n{\n\timportlib(\"stdole2.tlb\");\n";
    result += libBlocks;
    result += "}\n";
  }
  result += rawText;
  return result;
}

static std::unique_ptr<MemoryBuffer>
createTypeLibRes(COFFLinkerContext &ctx, ArrayRef<uint8_t> tlbData,
                 uint16_t tlbID) {
  static constexpr uint16_t typeLibName[] = {'T', 'Y', 'P', 'E',
                                             'L', 'I', 'B', 0};
  const size_t typeBytes = sizeof(typeLibName); // 16 bytes (UTF-16LE + NUL)
  const size_t nameBytes = 4;                   // 0xFFFF + uint16_t(tlbID)
  const size_t headerSize =
      alignTo(sizeof(object::WinResHeaderPrefix) + typeBytes + nameBytes,
              object::WIN_RES_HEADER_ALIGNMENT) +
      sizeof(object::WinResHeaderSuffix);
  const size_t totalSize =
      alignTo(object::WIN_RES_MAGIC_SIZE + object::WIN_RES_NULL_ENTRY_SIZE +
                  headerSize + tlbData.size(),
              object::WIN_RES_DATA_ALIGNMENT);

  auto res = WritableMemoryBuffer::getNewMemBuffer(
      totalSize, ctx.config.outputFile + ".tlb.res");
  char *buf = res->getBufferStart();
  memset(buf, 0, totalSize);

  writeResFileHeader(buf);

  auto *prefix = reinterpret_cast<object::WinResHeaderPrefix *>(buf);
  prefix->DataSize = static_cast<uint32_t>(tlbData.size());
  prefix->HeaderSize = static_cast<uint32_t>(headerSize);
  buf += sizeof(object::WinResHeaderPrefix);

  for (uint16_t ch : typeLibName) {
    support::endian::write16le(buf, ch);
    buf += 2;
  }

  support::endian::write16le(buf, 0xFFFF);
  buf += 2;
  support::endian::write16le(buf, tlbID);
  buf += 2;

  auto *suffix = reinterpret_cast<object::WinResHeaderSuffix *>(buf);
  suffix->DataVersion = 0;
  suffix->MemoryFlags = object::WIN_RES_PURE_MOVEABLE;
  suffix->Language = SUBLANG_ENGLISH_US;
  suffix->Version = 0;
  suffix->Characteristics = 0;
  buf += sizeof(object::WinResHeaderSuffix);

  memcpy(buf, tlbData.data(), tlbData.size());
  return std::move(res);
}

void LinkerDriver::processEmbeddedIDL(StringRef argv0) {
  if (ctx.config.ignoreIDL || ctx.idlsymBlobs.empty())
    return;

  std::string idlText = extractEmbeddedIDL(ctx.idlsymBlobs);
  if (idlText.empty())
    return;

  std::optional<TemporaryFile> tmpIdl;
  std::string idlPath;
  if (!ctx.config.idlOut.empty()) {
    idlPath = ctx.config.idlOut;
    std::error_code ec;
    raw_fd_ostream os(idlPath, ec, sys::fs::OF_None);
    if (ec) {
      Err(ctx) << "cannot open " << idlPath << ": " << ec.message();
      return;
    }
    os << idlText;
    os.flush();
    if (os.has_error()) {
      Err(ctx) << "failed to write " << idlPath << ": " << os.error().message();
      os.clear_error();
      return;
    }
  } else {
    tmpIdl.emplace(ctx, "embedded", "idl", idlText);
    idlPath = tmpIdl->path;
  }

  std::optional<TemporaryFile> tmpTlb;
  std::string tlbPath;
  if (!ctx.config.tlbOut.empty()) {
    tlbPath = ctx.config.tlbOut;
  } else {
    tmpTlb.emplace(ctx, "embedded", "tlb");
    tlbPath = tmpTlb->path;
  }

  // Locate llvm-midl (prefer sibling binary directory, then PATH), falling back
  // to midl.exe.
  std::string midlExe;
  std::string lldPath = sys::fs::getMainExecutable(
      std::string(argv0).c_str(), (void *)(intptr_t)createTypeLibRes);
  if (!lldPath.empty()) {
    StringRef binDir = sys::path::parent_path(lldPath);
    if (ErrorOr<std::string> found =
            sys::findProgramByName("llvm-midl", {binDir}))
      midlExe = *found;
  }
  if (midlExe.empty()) {
    if (ErrorOr<std::string> found = sys::findProgramByName("llvm-midl"))
      midlExe = *found;
  }
  if (midlExe.empty()) {
    if (ErrorOr<std::string> found = sys::findProgramByName("midl"))
      midlExe = *found;
  }
  if (midlExe.empty()) {
    Err(ctx) << "cannot find llvm-midl or midl to process embedded IDL "
                "[LNK1158]";
    return;
  }

  SmallVector<StringRef, 16> cmdArgs;
  cmdArgs.push_back(midlExe);
  cmdArgs.push_back("/nologo");
  switch (ctx.config.machine) {
  case I386:
    cmdArgs.push_back("/env");
    cmdArgs.push_back("win32");
    break;
  case AMD64:
    cmdArgs.push_back("/env");
    cmdArgs.push_back("x64");
    break;
  case IA64:
    cmdArgs.push_back("/env");
    cmdArgs.push_back("ia64");
    break;
  case ARMNT:
    cmdArgs.push_back("/env");
    cmdArgs.push_back("arm32");
    break;
  case ARM64:
  case ARM64EC:
  case ARM64X:
    cmdArgs.push_back("/env");
    cmdArgs.push_back("arm64");
    break;
  case RISCV64:
    cmdArgs.push_back("/env");
    cmdArgs.push_back("riscv64");
    break;
  default:
    break;
  }
  cmdArgs.push_back("/tlb");
  cmdArgs.push_back(tlbPath);
  cmdArgs.push_back("/h");
  cmdArgs.push_back("NUL");
  cmdArgs.push_back("/iid");
  cmdArgs.push_back("NUL");
  cmdArgs.push_back("/proxy");
  cmdArgs.push_back("NUL");
  cmdArgs.push_back("/dlldata");
  cmdArgs.push_back("NUL");

  for (const std::string &arg : ctx.config.midlArgs) {
    cmdArgs.push_back(arg);
    if (tar && StringRef(arg).starts_with("@")) {
      StringRef rspPath = StringRef(arg).drop_front();
      if (auto mbOrErr = MemoryBuffer::getFile(rspPath))
        takeBuffer(std::move(*mbOrErr));
    }
  }
  cmdArgs.push_back(idlPath);

  std::string errMsg;
  int ret = sys::ExecuteAndWait(midlExe, cmdArgs, std::nullopt, {}, 0, 0,
                                &errMsg);
  if (ret != 0) {
    Err(ctx) << "MIDL failed while processing embedded IDL (exit code " << ret
             << ")" << (errMsg.empty() ? "" : ": " + errMsg) << " [LNK1158]";
    return;
  }

  if (!sys::fs::exists(tlbPath))
    return;

  ErrorOr<std::unique_ptr<MemoryBuffer>> tlbOrErr = MemoryBuffer::getFile(
      tlbPath, /*IsText=*/false, /*RequiresNullTerminator=*/false,
      /*IsVolatile=*/true);
  if (!tlbOrErr) {
    Err(ctx) << "could not open generated type library '" << tlbPath
             << "': " << tlbOrErr.getError().message();
    return;
  }
  if ((*tlbOrErr)->getBufferSize() == 0)
    return;

  ArrayRef<uint8_t> tlbBytes(
      reinterpret_cast<const uint8_t *>((*tlbOrErr)->getBufferStart()),
      (*tlbOrErr)->getBufferSize());
  addBuffer(createTypeLibRes(ctx, tlbBytes, ctx.config.tlbID), false, false);
}

void LinkerDriver::createSideBySideManifest() {
  std::string path = std::string(ctx.config.manifestFile);
  if (path == "")
    path = ctx.config.outputFile + ".manifest";
  std::error_code ec;
  raw_fd_ostream out(path, ec, sys::fs::OF_TextWithCRLF);
  if (ec)
    Fatal(ctx) << "failed to create manifest: " << ec.message();
  out << createManifestXml();
}

// Parse a string in the form of
// "<name>[=<internalname>][,@ordinal[,NONAME]][,DATA][,PRIVATE]"
// or "<name>=<dllname>.<name>".
// Used for parsing /export arguments.
Export LinkerDriver::parseExport(StringRef arg) {
  Export e;
  e.source = ExportSource::Export;

  StringRef rest;
  std::tie(e.name, rest) = arg.split(",");
  if (e.name.empty())
    goto err;

  if (e.name.contains('=')) {
    auto [x, y] = e.name.split("=");

    // If "<name>=<dllname>.<name>".
    if (y.contains(".")) {
      e.name = x;
      e.forwardTo = y;
    } else {
      e.extName = x;
      e.name = y;
      if (e.name.empty())
        goto err;
    }
  }

  // Optional parameters
  // "[,@ordinal[,NONAME]][,DATA][,PRIVATE][,EXPORTAS,exportname]"
  while (!rest.empty()) {
    StringRef tok;
    std::tie(tok, rest) = rest.split(",");
    if (tok.equals_insensitive("noname")) {
      if (e.ordinal == 0)
        goto err;
      e.noname = true;
      continue;
    }
    if (tok.equals_insensitive("data")) {
      e.data = true;
      continue;
    }
    if (tok.equals_insensitive("constant")) {
      e.constant = true;
      continue;
    }
    if (tok.equals_insensitive("private")) {
      e.isPrivate = true;
      continue;
    }
    if (tok.equals_insensitive("exportas")) {
      if (!rest.empty() && !rest.contains(','))
        e.exportAs = rest;
      else
        Err(ctx) << "invalid EXPORTAS value: " << rest;
      break;
    }
    if (tok.starts_with("@")) {
      int32_t ord;
      if (tok.substr(1).getAsInteger(0, ord))
        goto err;
      if (ord <= 0 || 65535 < ord)
        goto err;
      e.ordinal = ord;
      continue;
    }
    goto err;
  }
  return e;

err:
  Fatal(ctx) << "invalid /export: " << arg;
  llvm_unreachable("");
}

// Parses a string in the form of "key=value" and check
// if value matches previous values for the same key.
void LinkerDriver::checkFailIfMismatch(StringRef arg, InputFile *source) {
  auto [k, v] = arg.split('=');
  if (k.empty() || v.empty())
    Fatal(ctx) << "/failifmismatch: invalid argument: " << arg;
  std::pair<StringRef, InputFile *> existing = ctx.config.mustMatch[k];
  if (!existing.first.empty() && v != existing.first) {
    std::string sourceStr = source ? toString(source) : "cmd-line";
    std::string existingStr =
        existing.second ? toString(existing.second) : "cmd-line";
    Fatal(ctx) << "/failifmismatch: mismatch detected for '" << k << "':\n>>> "
               << existingStr << " has value " << existing.first << "\n>>> "
               << sourceStr << " has value " << v;
  }
  ctx.config.mustMatch[k] = {v, source};
}

// Convert Windows resource files (.res files) to a .obj file.
// Does what cvtres.exe does, but in-process and cross-platform.
MemoryBufferRef LinkerDriver::convertResToCOFF(ArrayRef<MemoryBufferRef> mbs,
                                               ArrayRef<ObjFile *> objs) {
  object::WindowsResourceParser parser(/* MinGW */ ctx.config.mingw);

  std::vector<std::string> duplicates;
  for (MemoryBufferRef mb : mbs) {
    std::unique_ptr<object::Binary> bin = check(object::createBinary(mb));
    object::WindowsResource *rf = dyn_cast<object::WindowsResource>(bin.get());
    if (!rf)
      Fatal(ctx) << "cannot compile non-resource file as resource";

    if (auto ec = parser.parse(rf, duplicates))
      Fatal(ctx) << toString(std::move(ec));
  }

  // Note: This processes all .res files before all objs. Ideally they'd be
  // handled in the same order they were linked (to keep the right one, if
  // there are duplicates that are tolerated due to forceMultipleRes).
  for (ObjFile *f : objs) {
    object::ResourceSectionRef rsf;
    if (auto ec = rsf.load(f->getCOFFObj()))
      Fatal(ctx) << toString(f) << ": " << toString(std::move(ec));

    if (auto ec = parser.parse(rsf, f->getName(), duplicates))
      Fatal(ctx) << toString(std::move(ec));
  }

  if (ctx.config.mingw)
    parser.cleanUpManifests(duplicates);

  for (const auto &dupeDiag : duplicates)
    if (ctx.config.forceMultipleRes)
      Warn(ctx) << dupeDiag;
    else
      Err(ctx) << dupeDiag;

  Expected<std::unique_ptr<MemoryBuffer>> e =
      llvm::object::writeWindowsResourceCOFF(ctx.config.machine, parser,
                                             ctx.config.timestamp);
  if (!e)
    Fatal(ctx) << "failed to write .res to COFF: " << toString(e.takeError());

  MemoryBufferRef mbref = **e;
  make<std::unique_ptr<MemoryBuffer>>(std::move(*e)); // take ownership
  return mbref;
}

// Create OptTable

#define OPTTABLE_CODE
#include "Options.inc"

COFFOptTable::COFFOptTable() : OptTable(optionTables(), true) {}

// Set color diagnostics according to --color-diagnostics={auto,always,never}
// or --no-color-diagnostics flags.
static void handleColorDiagnostics(COFFLinkerContext &ctx,
                                   opt::InputArgList &args) {
  auto *arg = args.getLastArg(OPT_color_diagnostics, OPT_color_diagnostics_eq,
                              OPT_no_color_diagnostics);
  if (!arg)
    return;
  if (arg->getOption().getID() == OPT_color_diagnostics) {
    ctx.e.errs().enable_colors(true);
  } else if (arg->getOption().getID() == OPT_no_color_diagnostics) {
    ctx.e.errs().enable_colors(false);
  } else {
    StringRef s = arg->getValue();
    if (s == "always")
      ctx.e.errs().enable_colors(true);
    else if (s == "never")
      ctx.e.errs().enable_colors(false);
    else if (s != "auto")
      Err(ctx) << "unknown option: --color-diagnostics=" << s;
  }
}

static cl::TokenizerCallback getQuotingStyle(COFFLinkerContext &ctx,
                                             opt::InputArgList &args) {
  if (auto *arg = args.getLastArg(OPT_rsp_quoting)) {
    StringRef s = arg->getValue();
    if (s != "windows" && s != "posix")
      Err(ctx) << "invalid response file quoting: " << s;
    if (s == "windows")
      return cl::TokenizeWindowsCommandLine;
    return cl::TokenizeGNUCommandLine;
  }
  // The COFF linker always defaults to Windows quoting.
  return cl::TokenizeWindowsCommandLine;
}

ArgParser::ArgParser(COFFLinkerContext &c) : ctx(c) {}

// Parses a given list of options.
opt::InputArgList ArgParser::parse(ArrayRef<const char *> argv) {
  // Make InputArgList from string vectors.
  unsigned missingIndex;
  unsigned missingCount;

  // We need to get the quoting style for response files before parsing all
  // options so we parse here before and ignore all the options but
  // --rsp-quoting and /lldignoreenv.
  // (This means --rsp-quoting can't be added through %LINK%.)
  opt::InputArgList args =
      ctx.optTable.ParseArgs(argv, missingIndex, missingCount);

  // Expand response files (arguments in the form of @<filename>) and insert
  // flags from %LINK% and %_LINK_%, and then parse the argument again.
  SmallVector<const char *, 256> expandedArgv(argv.data(),
                                              argv.data() + argv.size());
  if (!args.hasArg(OPT_lldignoreenv))
    addLINK(expandedArgv);
  cl::ExpandResponseFiles(saver(), getQuotingStyle(ctx, args), expandedArgv);
  args = ctx.optTable.ParseArgs(ArrayRef(expandedArgv).drop_front(),
                                missingIndex, missingCount);

  // Print the real command line if response files are expanded.
  if (args.hasArg(OPT_verbose) && argv.size() != expandedArgv.size()) {
    std::string msg = "Command line:";
    for (const char *s : expandedArgv)
      msg += " " + std::string(s);
    Msg(ctx) << msg;
  }

  // Save the command line after response file expansion so we can write it to
  // the PDB if necessary. Mimic MSVC, which skips input files.
  ctx.config.argv = {argv[0]};
  for (opt::Arg *arg : args) {
    if (arg->getOption().getKind() != opt::Option::InputClass) {
      ctx.config.argv.emplace_back(args.getArgString(arg->getIndex()));
    }
  }

  // Handle /ignore:<codes> early for numeric warning codes (e.g. LNK4044).
  for (opt::Arg *arg : args.filtered(OPT_ignore)) {
    StringRef val = arg->getValue();
    if (val.empty()) {
      Err(ctx) << "no argument specified with option '"
               << arg->getAsString(args) << "'";
      continue;
    }
    SmallVector<StringRef, 8> vec;
    val.split(vec, ',');
    for (StringRef s : vec) {
      uint32_t code = 0;
      if (!s.empty() && llvm::all_of(s, isDigit) && !s.getAsInteger(10, code))
        ctx.config.ignoredWarnings.insert(code);
    }
  }

  // Handle /WX, /WX:NO, and /WX:nnnn[,nnnn...] early since they convert
  // missing argument and unknown option warnings to errors.
  for (opt::Arg *arg : args.filtered(OPT_WX, OPT_WX_no, OPT_WX_opt)) {
    switch (arg->getOption().getID()) {
    case OPT_WX:
      ctx.e.fatalWarnings = true;
      ctx.config.fatalWarningCodes.clear();
      break;
    case OPT_WX_no:
      ctx.e.fatalWarnings = false;
      ctx.config.fatalWarningCodes.clear();
      break;
    case OPT_WX_opt: {
      StringRef val = arg->getValue();
      ctx.e.fatalWarnings = false;
      if (val.equals_insensitive("no")) {
        ctx.config.fatalWarningCodes.clear();
        break;
      }
      SmallVector<StringRef, 4> codes;
      val.split(codes, ',');
      for (StringRef tok : codes) {
        uint32_t code = 0;
        if (tok.empty() || !llvm::all_of(tok, isDigit) ||
            tok.getAsInteger(10, code)) {
          Err(ctx) << "invalid number specified with option '"
                   << arg->getAsString(args) << "'";
          break;
        }
        ctx.config.fatalWarningCodes.insert(code);
      }
      break;
    }
    }
  }

  if (missingCount)
    Fatal(ctx) << args.getArgString(missingIndex) << ": missing argument";

  handleColorDiagnostics(ctx, args);

  for (opt::Arg *arg : args.filtered(OPT_UNKNOWN)) {
    std::string nearest;
    if (ctx.optTable.findNearest(arg->getAsString(args), nearest) > 1)
      Warn(ctx, 4044) << "ignoring unknown argument '" << arg->getAsString(args)
                      << "'";
    else
      Warn(ctx, 4044) << "ignoring unknown argument '" << arg->getAsString(args)
                      << "', did you mean '" << nearest << "'";
  }

  if (args.hasArg(OPT_link))
    Warn(ctx) << "ignoring /link, did you pass it multiple times?";

  if (args.hasArg(OPT_lib))
    Warn(ctx) << "ignoring /lib since it's not the first argument";

  return args;
}

// Tokenizes and parses a given string as command line in .drective section.
ParsedDirectives ArgParser::parseDirectives(StringRef s) {
  ParsedDirectives result;
  SmallVector<const char *, 16> rest;

  // Handle /EXPORT and /INCLUDE in a fast path. These directives can appear for
  // potentially every symbol in the object, so they must be handled quickly.
  SmallVector<StringRef, 16> tokens;
  cl::TokenizeWindowsCommandLineNoCopy(s, saver(), tokens);
  for (StringRef tok : tokens) {
    if (tok.starts_with_insensitive("/export:") ||
        tok.starts_with_insensitive("-export:"))
      result.exports.push_back(tok.substr(strlen("/export:")));
    else if (tok.starts_with_insensitive("/include:") ||
             tok.starts_with_insensitive("-include:"))
      result.includes.push_back(tok.substr(strlen("/include:")));
    else if (tok.starts_with_insensitive("/exclude-symbols:") ||
             tok.starts_with_insensitive("-exclude-symbols:"))
      result.excludes.push_back(tok.substr(strlen("/exclude-symbols:")));
    else {
      // Copy substrings that are not valid C strings. The tokenizer may have
      // already copied quoted arguments for us, so those do not need to be
      // copied again.
      bool HasNul = tok.end() != s.end() && tok.data()[tok.size()] == '\0';
      rest.push_back(HasNul ? tok.data() : saver().save(tok).data());
    }
  }

  // Make InputArgList from unparsed string vectors.
  unsigned missingIndex;
  unsigned missingCount;

  result.args = ctx.optTable.ParseArgs(rest, missingIndex, missingCount);

  if (missingCount)
    Fatal(ctx) << result.args.getArgString(missingIndex)
               << ": missing argument";
  for (auto *arg : result.args.filtered(OPT_UNKNOWN))
    Warn(ctx) << "ignoring unknown argument: " << arg->getAsString(result.args);
  return result;
}

// link.exe has an interesting feature. If LINK or _LINK_ environment
// variables exist, their contents are handled as command line strings.
// So you can pass extra arguments using them.
void ArgParser::addLINK(SmallVector<const char *, 256> &argv) {
  // Concatenate LINK env and command line arguments, and then parse them.
  if (std::optional<std::string> s = Process::GetEnv("LINK")) {
    std::vector<const char *> v = tokenize(*s);
    argv.insert(std::next(argv.begin()), v.begin(), v.end());
  }
  if (std::optional<std::string> s = Process::GetEnv("_LINK_")) {
    std::vector<const char *> v = tokenize(*s);
    argv.insert(std::next(argv.begin()), v.begin(), v.end());
  }
}

std::vector<const char *> ArgParser::tokenize(StringRef s) {
  SmallVector<const char *, 16> tokens;
  cl::TokenizeWindowsCommandLine(s, saver(), tokens);
  return std::vector<const char *>(tokens.begin(), tokens.end());
}

void LinkerDriver::printHelp(const char *argv0) {
  ctx.optTable.printHelp(ctx.e.outs(),
                         (std::string(argv0) + " [options] file...").c_str(),
                         "LLVM Linker", false);
}

} // namespace coff
} // namespace lld
