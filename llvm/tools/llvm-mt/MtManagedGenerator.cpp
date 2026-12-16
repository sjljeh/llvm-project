//===- MtManagedGenerator.cpp - Managed .NET & identity manifest helpers --===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Implements -managedassemblyname: (with -nodependency and -category),
// -identity:, and -makecdfs for llvm-mt.
//
//===----------------------------------------------------------------------===//

#include "MtGenerators.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/Object/WinMD.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/FileOutputBuffer.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/WindowsGUID.h"
#include "llvm/Support/raw_ostream.h"

#include <array>
#include <optional>
#include <string>
#include <vector>

using namespace llvm;
using namespace llvm::object::winmd;

namespace {

static std::string normalizeBracedGuidUpper(StringRef Raw) {
  if (auto G = WindowsGUID::parse(Raw))
    return G->formatCanonical(/*Upper=*/true, /*Braced=*/true);
  StringRef Trimmed = Raw.trim();
  std::string Upper = Trimmed.upper();
  if (!Upper.empty() && Upper.front() != '{')
    Upper.insert(Upper.begin(), '{');
  if (!Upper.empty() && Upper.back() != '}')
    Upper.push_back('}');
  return Upper;
}

static std::string computeDeterministicTypeGuid(StringRef FullTypeName,
                                                StringRef AsmName,
                                                StringRef Version,
                                                StringRef Culture,
                                                StringRef PublicKeyToken) {
  std::string Seed = (FullTypeName + "|" + AsmName + "|" + Version + "|" +
                      Culture + "|" + PublicKeyToken)
                         .str();
  return WindowsGUID::computeSHA1UUID({}, arrayRefFromStringRef(Seed),
                                      /*Version=*/3)
      .formatCanonical(/*Upper=*/true, /*Braced=*/true);
}

static StringRef mapProcessorArchitecture(uint16_t Machine, uint32_t CorFlags) {
  switch (Machine) {
  case COFF::IMAGE_FILE_MACHINE_AMD64:
    return "amd64";
  case COFF::IMAGE_FILE_MACHINE_ARM64:
    return "arm64";
  case COFF::IMAGE_FILE_MACHINE_IA64:
    return "ia64";
  case COFF::IMAGE_FILE_MACHINE_ARMNT:
    return "arm";
  case COFF::IMAGE_FILE_MACHINE_I386:
  default:
    if ((CorFlags & COMIMAGE_FLAGS_ILONLY) != 0 &&
        (CorFlags & COMIMAGE_FLAGS_32BITREQUIRED) == 0)
      return "msil";
    return "x86";
  }
}

} // namespace

Expected<std::unique_ptr<MemoryBuffer>>
mt::generateManifestFromManagedAssembly(StringRef AssemblyPath,
                                        bool NoDependency, bool Category,
                                        raw_ostream &WarnOS) {
  ErrorOr<std::unique_ptr<MemoryBuffer>> BufOrErr =
      MemoryBuffer::getFile(AssemblyPath);
  if (!BufOrErr)
    return createStringError(BufOrErr.getError(), "%s: %s",
                             AssemblyPath.str().c_str(),
                             BufOrErr.getError().message().c_str());

  auto Bytes = arrayRefFromStringRef((*BufOrErr)->getBuffer());
  Expected<WinMDFile> MDOrErr = parseWinMD(Bytes);
  if (!MDOrErr)
    return createStringError(inconvertibleErrorCode(), "%s: %s",
                             AssemblyPath.str().c_str(),
                             toString(MDOrErr.takeError()).c_str());
  const WinMDFile &MD = *MDOrErr;

  if (MD.Tables.Assemblies.empty())
    return createStringError(inconvertibleErrorCode(),
                             "%s: missing ECMA-335 Assembly metadata row",
                             AssemblyPath.str().c_str());

  const AssemblyRow &Asm = MD.Tables.Assemblies[0];
  StringRef AsmName = MD.getString(Asm.Name);
  std::string AsmVersion = (Twine(Asm.MajorVersion) + "." +
                            Twine(Asm.MinorVersion) + "." +
                            Twine(Asm.BuildNumber) + "." +
                            Twine(Asm.RevisionNumber))
                               .str();
  StringRef AsmCulture = MD.getString(Asm.Culture);
  std::string AsmPublicKeyToken;
  if (Asm.PublicKey != 0) {
    ArrayRef<uint8_t> PKBlob = MD.getBlob(Asm.PublicKey);
    if (!PKBlob.empty()) {
      std::array<uint8_t, 8> Token = computePublicKeyToken(PKBlob);
      AsmPublicKeyToken = toHex(Token, /*LowerCase=*/true);
    }
  }
  StringRef Arch = mapProcessorArchitecture(MD.Machine, MD.CorFlags);
  StringRef RuntimeVersion = MD.VersionString;

  // Map NestedClass -> EnclosingClass (1-based TypeDef indices).
  DenseMap<uint32_t, uint32_t> EnclosingOf;
  for (const NestedClassRow &NC : MD.Tables.NestedClasses)
    EnclosingOf[NC.NestedClass] = NC.EnclosingClass;

  // Identify generic TypeDefs (open generic types are not COM-visible).
  DenseSet<uint32_t> GenericTypeDefs;
  for (const GenericParamRow &GP : MD.Tables.GenericParams) {
    auto [OwnerTbl, OwnerRow] =
        decodeCodedIndex(CodedIndexKind::TypeOrMethodDef, GP.Owner);
    if (OwnerTbl == TableId::TypeDef && OwnerRow != 0)
      GenericTypeDefs.insert(OwnerRow);
  }

  // Extract Assembly-level and TypeDef-level COM custom attributes.
  struct TypeComAttrs {
    std::optional<bool> ComVisible;
    std::optional<std::string> Guid;
    std::optional<std::string> ProgId;
  };
  bool AssemblyComVisible = true;
  std::vector<TypeComAttrs> TypeAttrs(MD.Tables.TypeDefs.size());

  for (const CustomAttributeRow &CA : MD.Tables.CustomAttributes) {
    auto AttrInfo = MD.resolveCustomAttributeType(CA.Type);
    if (!AttrInfo || AttrInfo->Namespace != "System.Runtime.InteropServices")
      continue;
    StringRef AttrName = AttrInfo->Name;

    ArrayRef<uint8_t> Blob = MD.getBlob(CA.Value);
    if (Blob.size() < 3 || support::endian::read16le(Blob.data()) != 0x0001u)
      continue;

    auto [ParentTbl, ParentRow] =
        decodeCodedIndex(CodedIndexKind::HasCustomAttribute, CA.Parent);

    if (AttrName == "ComVisibleAttribute") {
      bool Visible = (Blob[2] != 0);
      if (ParentTbl == TableId::Assembly && ParentRow == 1) {
        AssemblyComVisible = Visible;
      } else if (ParentTbl == TableId::TypeDef && ParentRow >= 1 &&
                 ParentRow <= MD.Tables.TypeDefs.size()) {
        TypeAttrs[ParentRow - 1].ComVisible = Visible;
      }
    } else if (AttrName == "GuidAttribute") {
      if (ParentTbl == TableId::TypeDef && ParentRow >= 1 &&
          ParentRow <= MD.Tables.TypeDefs.size()) {
        size_t Pos = 2;
        std::optional<StringRef> Str;
        if (decodeSerString(Blob, Pos, Str) && Str && !Str->empty())
          TypeAttrs[ParentRow - 1].Guid = normalizeBracedGuidUpper(*Str);
      }
    } else if (AttrName == "ProgIdAttribute") {
      if (ParentTbl == TableId::TypeDef && ParentRow >= 1 &&
          ParentRow <= MD.Tables.TypeDefs.size()) {
        size_t Pos = 2;
        std::optional<StringRef> Str;
        if (decodeSerString(Blob, Pos, Str) && Str && !Str->empty())
          TypeAttrs[ParentRow - 1].ProgId = Str->str();
      }
    }
  }

  auto isPubliclyAccessible = [&](uint32_t Row1Based) -> bool {
    unsigned Depth = 0;
    uint32_t Cur = Row1Based;
    while (Cur >= 1 && Cur <= MD.Tables.TypeDefs.size() && Depth < 64) {
      ++Depth;
      uint32_t Vis = MD.Tables.TypeDefs[Cur - 1].Flags & 0x7u;
      auto It = EnclosingOf.find(Cur);
      if (It == EnclosingOf.end())
        return Vis == tdPublic;
      if (Vis != tdNestedPublic)
        return false;
      Cur = It->second;
    }
    return false;
  };

  auto getFullTypeName = [&](uint32_t Row1Based) -> std::string {
    SmallVector<uint32_t, 4> Chain;
    uint32_t Cur = Row1Based;
    unsigned Depth = 0;
    while (Cur >= 1 && Cur <= MD.Tables.TypeDefs.size() && Depth < 64) {
      ++Depth;
      Chain.push_back(Cur);
      auto It = EnclosingOf.find(Cur);
      if (It == EnclosingOf.end())
        break;
      Cur = It->second;
    }
    std::string Out;
    for (auto It = Chain.rbegin(); It != Chain.rend(); ++It) {
      const TypeDefRow &TD = MD.Tables.TypeDefs[*It - 1];
      StringRef NS = MD.getString(TD.TypeNamespace);
      StringRef Name = MD.getString(TD.TypeName);
      if (Out.empty()) {
        Out = NS.empty() ? Name.str() : (NS + "." + Name).str();
      } else {
        Out.push_back('+');
        Out += Name;
      }
    }
    return Out;
  };

  std::string XML;
  raw_string_ostream OS(XML);
  OS << "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
     << "<assembly xmlns=\"urn:schemas-microsoft-com:asm.v1\" "
        "manifestVersion=\"1.0\">";

  // 1. <assemblyIdentity>
  OS << "<assemblyIdentity name=\"" << xmlEscapeAttr(AsmName) << "\" version=\""
     << xmlEscapeAttr(AsmVersion) << "\"";
  if (!AsmCulture.empty())
    OS << " language=\"" << xmlEscapeAttr(AsmCulture) << "\"";
  if (!AsmPublicKeyToken.empty())
    OS << " publicKeyToken=\"" << xmlEscapeAttr(AsmPublicKeyToken) << "\"";
  OS << " processorArchitecture=\"" << xmlEscapeAttr(Arch)
     << "\"></assemblyIdentity>";

  // 2. COM-visible <clrClass> and <clrSurrogate> (plus optional -category).
  for (uint32_t I = 0; I < MD.Tables.TypeDefs.size(); ++I) {
    uint32_t Row1 = I + 1;
    const TypeDefRow &TD = MD.Tables.TypeDefs[I];
    StringRef Name = MD.getString(TD.TypeName);
    if (Name.empty() || Name == "<Module>")
      continue;
    if ((TD.Flags & tdInterface) != 0 || (TD.Flags & tdAbstract) != 0)
      continue;
    if (GenericTypeDefs.contains(Row1))
      continue;
    if (!isPubliclyAccessible(Row1))
      continue;

    bool ComVisible = TypeAttrs[I].ComVisible.value_or(AssemblyComVisible);
    if (!ComVisible)
      continue;

    std::string FullName = getFullTypeName(Row1);
    StringRef NS = MD.getString(TD.TypeNamespace);
    std::string SimpleOrNsName =
        NS.empty() ? Name.str() : (NS + "." + Name).str();

    std::string Clsid;
    if (TypeAttrs[I].Guid) {
      Clsid = *TypeAttrs[I].Guid;
    } else {
      WarnOS << "llvm-mt: warning: Explicit guid not defined for type '"
             << FullName << "'\n";
      Clsid = computeDeterministicTypeGuid(FullName, AsmName, AsmVersion,
                                           AsmCulture, AsmPublicKeyToken);
    }

    auto [BaseNS, BaseName] = MD.resolveTypeDefOrRef(TD.Extends);
    bool IsValueOrEnum =
        (BaseNS == "System" && (BaseName == "ValueType" || BaseName == "Enum"));
    bool IsComImport = (TD.Flags & tdImport) != 0;

    if (IsValueOrEnum || IsComImport) {
      OS << "<clrSurrogate clsid=\"" << xmlEscapeAttr(Clsid) << "\" name=\""
         << xmlEscapeAttr(FullName) << "\"></clrSurrogate>";
      if (Category) {
        OS << "<category identity=\"Microsoft.CLR.Surrogate,version=1.0.0.0\" "
              "subcategory=\""
           << xmlEscapeAttr(Clsid) << "\"><clrSurrogateData name=\""
           << xmlEscapeAttr(FullName) << "\"></clrSurrogateData></category>";
      }
    } else {
      std::string ProgId = TypeAttrs[I].ProgId.value_or(FullName);
      OS << "<clrClass clsid=\"" << xmlEscapeAttr(Clsid) << "\" progid=\""
         << xmlEscapeAttr(ProgId) << "\" threadingModel=\"Both\" name=\""
         << xmlEscapeAttr(FullName) << "\" runtimeVersion=\""
         << xmlEscapeAttr(RuntimeVersion) << "\"></clrClass>";
      if (Category) {
        OS << "<category identity=\"Microsoft.COM.ProgId,version=1.0.0.0\" "
              "subcategory=\""
           << xmlEscapeAttr(ProgId) << "\"><progidData clsid=\""
           << xmlEscapeAttr(Clsid) << "\"></progidData></category>";
        OS << "<category identity=\"Microsoft.CLR.Class,version=1.0.0.0\" "
              "subcategory=\""
           << xmlEscapeAttr(Clsid) << "\"><clrClassData clsid=\""
           << xmlEscapeAttr(Clsid) << "\" progid=\"" << xmlEscapeAttr(ProgId)
           << "\" threadingModel=\"Both\" name=\""
           << xmlEscapeAttr(SimpleOrNsName) << "\" runtimeVersion=\""
           << xmlEscapeAttr(RuntimeVersion) << "\"></clrClassData></category>";
      }
    }
  }

  // 3. <file>
  StringRef BaseName = sys::path::filename(AssemblyPath);
  OS << "<file name=\"" << xmlEscapeAttr(BaseName)
     << "\" hashalg=\"SHA1\"></file>";

  // 4. <dependency> (from AssemblyRef, unless -nodependency).
  if (!NoDependency) {
    for (const AssemblyRefRow &Ref : MD.Tables.AssemblyRefs) {
      StringRef RefName = MD.getString(Ref.Name);
      if (RefName.empty())
        continue;
      std::string RefVer = (Twine(Ref.MajorVersion) + "." +
                            Twine(Ref.MinorVersion) + "." +
                            Twine(Ref.BuildNumber) + "." +
                            Twine(Ref.RevisionNumber))
                               .str();
      StringRef RefCulture = MD.getString(Ref.Culture);
      std::string RefPkt;
      if (Ref.PublicKeyOrToken != 0) {
        ArrayRef<uint8_t> Blob = MD.getBlob(Ref.PublicKeyOrToken);
        if (!Blob.empty()) {
          if ((Ref.Flags & afPublicKey) != 0) {
            std::array<uint8_t, 8> Tok = computePublicKeyToken(Blob);
            RefPkt = toHex(Tok, /*LowerCase=*/true);
          } else {
            RefPkt = toHex(Blob, /*LowerCase=*/true);
          }
        }
      }

      OS << "<dependency><dependentAssembly><assemblyIdentity name=\""
         << xmlEscapeAttr(RefName) << "\" version=\"" << xmlEscapeAttr(RefVer)
         << "\"";
      if (!RefCulture.empty())
        OS << " language=\"" << xmlEscapeAttr(RefCulture) << "\"";
      if (!RefPkt.empty())
        OS << " publicKeyToken=\"" << xmlEscapeAttr(RefPkt) << "\"";
      OS << "></assemblyIdentity></dependentAssembly></dependency>";
    }
  }

  OS << "</assembly>\n";
  return MemoryBuffer::getMemBufferCopy(OS.str(), AssemblyPath);
}

Expected<std::unique_ptr<MemoryBuffer>>
mt::generateManifestFromIdentity(StringRef IdentityStr) {
  SmallVector<StringRef, 8> Tokens;
  IdentityStr.split(Tokens, ',');
  if (Tokens.empty())
    return createStringError(inconvertibleErrorCode(),
                             "empty '-identity:' string");

  StringRef Name = Tokens[0].trim();
  if (Name.empty() || Name.contains('='))
    return createStringError(
        inconvertibleErrorCode(),
        "invalid '-identity:' string: first token must be bare assembly name");

  std::string Culture;
  std::string Type;
  std::string Version;
  std::string PublicKeyToken;
  std::string ProcessorArchitecture;

  for (size_t I = 1; I < Tokens.size(); ++I) {
    StringRef Tok = Tokens[I].trim();
    if (Tok.empty())
      continue;
    size_t Eq = Tok.find('=');
    if (Eq == StringRef::npos)
      return createStringError(
          inconvertibleErrorCode(),
          "invalid attribute '%s' in '-identity:' (expected key=value)",
          Tok.str().c_str());
    StringRef Key = Tok.slice(0, Eq).trim();
    StringRef Val = Tok.slice(Eq + 1, StringRef::npos).trim();
    if ((Val.starts_with("\"") && Val.ends_with("\"") && Val.size() >= 2) ||
        (Val.starts_with("'") && Val.ends_with("'") && Val.size() >= 2))
      Val = Val.drop_front().drop_back();

    if (Key.equals_insensitive("language") ||
        Key.equals_insensitive("culture")) {
      Culture = Val.str();
    } else if (Key.equals_insensitive("type")) {
      Type = Val.str();
    } else if (Key.equals_insensitive("version")) {
      Version = Val.str();
    } else if (Key.equals_insensitive("publicKeyToken")) {
      PublicKeyToken = Val.str();
    } else if (Key.equals_insensitive("processorArchitecture")) {
      ProcessorArchitecture = Val.str();
    } else {
      return createStringError(inconvertibleErrorCode(),
                               "unrecognized attribute '%s' in '-identity:'",
                               Key.str().c_str());
    }
  }

  std::string XML;
  raw_string_ostream OS(XML);
  OS << "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
     << "<assembly xmlns=\"urn:schemas-microsoft-com:asm.v1\">"
     << "<assemblyIdentity name=\"" << xmlEscapeAttr(Name) << "\"";
  if (!Culture.empty())
    OS << " culture=\"" << xmlEscapeAttr(Culture) << "\"";
  if (!Type.empty())
    OS << " type=\"" << xmlEscapeAttr(Type) << "\"";
  if (!Version.empty())
    OS << " version=\"" << xmlEscapeAttr(Version) << "\"";
  if (!PublicKeyToken.empty())
    OS << " publicKeyToken=\"" << xmlEscapeAttr(PublicKeyToken) << "\"";
  if (!ProcessorArchitecture.empty())
    OS << " processorArchitecture=\"" << xmlEscapeAttr(ProcessorArchitecture)
       << "\"";
  OS << "></assemblyIdentity></assembly>\n";
  return MemoryBuffer::getMemBufferCopy(OS.str(), "identity");
}

Error mt::writeCatalogDefinitionFile(StringRef OutManifestPath) {
  SmallString<256> AbsPath(OutManifestPath);
  if (std::error_code EC = sys::fs::make_absolute(AbsPath))
    return createStringError(EC, "failed to resolve path '%s'",
                             OutManifestPath.str().c_str());

  StringRef ResultDir = sys::path::parent_path(AbsPath);
  StringRef FileName = sys::path::filename(OutManifestPath);
  StringRef Stem = sys::path::stem(OutManifestPath);

  std::string CdfContent;
  raw_string_ostream OS(CdfContent);
  OS << "[CatalogHeader]\n"
     << "Name=" << Stem << ".cat\n"
     << "ResultDir=" << ResultDir << "\n"
     << "\n"
     << "[CatalogFiles]\n"
     << "<HASH>" << FileName << "=" << FileName << "\n"
     << FileName << "=" << FileName << "\n";

  std::string CdfPath = (OutManifestPath + ".cdf").str();
  Expected<std::unique_ptr<FileOutputBuffer>> FileOrErr =
      FileOutputBuffer::create(CdfPath, CdfContent.size());
  if (!FileOrErr)
    return FileOrErr.takeError();
  std::unique_ptr<FileOutputBuffer> FileBuffer = std::move(*FileOrErr);
  std::copy(CdfContent.begin(), CdfContent.end(),
            FileBuffer->getBufferStart());
  return FileBuffer->commit();
}
