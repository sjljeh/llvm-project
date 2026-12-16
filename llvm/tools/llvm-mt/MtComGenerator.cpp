//===- MtComGenerator.cpp - MSFT TLB & ATL RGS manifest generator ---------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Pure-C++ MSFT v2 .tlb binary reader and ATL .rgs script parser for llvm-mt
// (-tlb:, -rgs:, -replacements:, -dll:).
//
//===----------------------------------------------------------------------===//

#include "MtGenerators.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/Object/MsftTypeLib.h"
#include "llvm/Support/WindowsGUID.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/WindowsManifest/WindowsManifestMerger.h"

#include <algorithm>
#include <cctype>
#include <memory>
#include <optional>
#include <vector>

using namespace llvm;
using namespace llvm::object;

namespace {

constexpr const char *PSDispatchClsid =
    "{00020420-0000-0000-C000-000000000046}";
constexpr const char *PSOAInterfaceClsid =
    "{00020424-0000-0000-C000-000000000046}";

struct ComClassEntry {
  std::string Clsid;
  std::string Tlbid;
  std::string Description;
  std::string ThreadingModel;
  std::string VersionIndependentProgId; // progid attribute
  std::vector<std::string> ProgIds;     // <progid> child elements
};

struct TypeLibEntry {
  std::string Tlbid;
  uint16_t Major = 0;
  uint16_t Minor = 0;
  bool HasDiskImageFlag = false;
};

struct ExternalProxyStubEntry {
  std::string Name;
  std::string Iid;
  std::string Tlbid;
  std::string BaseInterface;
  std::string NumMethods;
  std::string ProxyStubClsid32;
  std::string ThreadingModel;
};

struct ComManifestModel {
  std::vector<ComClassEntry> Classes;
  std::vector<TypeLibEntry> TypeLibs;
  std::vector<ExternalProxyStubEntry> ProxyStubs;

  ComClassEntry *findClassByClsid(StringRef Clsid) {
    for (auto &C : Classes)
      if (StringRef(C.Clsid).equals_insensitive(Clsid))
        return &C;
    return nullptr;
  }

  ExternalProxyStubEntry *findProxyStubByIid(StringRef Iid) {
    for (auto &P : ProxyStubs)
      if (StringRef(P.Iid).equals_insensitive(Iid))
        return &P;
    return nullptr;
  }
};

//===----------------------------------------------------------------------===//
// MSFT v2 Binary TypeLib Reader (delegates to llvm::object::msft)
//===----------------------------------------------------------------------===//

static Error loadMsftTypeLibIntoModel(ArrayRef<uint8_t> Data, StringRef Path,
                                      ComManifestModel &Model) {
  auto TLOrErr = msft::parseMsftTypeLib(Data, Path);
  if (!TLOrErr)
    return TLOrErr.takeError();
  const msft::TypeLibFile &TLFile = *TLOrErr;
  if (!TLFile.HasLibGuid)
    return createStringError(inconvertibleErrorCode(),
                             "%s: missing or invalid library GUID",
                             Path.str().c_str());

  std::string LibGuid =
      TLFile.LibGuid.formatCanonical(/*Upper=*/true, /*Braced=*/true);

  for (const msft::TypeInfoSummary &TI : TLFile.TypeInfos) {
    if (!TI.Guid)
      continue;
    std::string GuidStr =
        TI.Guid->formatCanonical(/*Upper=*/true, /*Braced=*/true);

    if (TI.Kind == msft::TKIND_COCLASS) {
      if (auto *Existing = Model.findClassByClsid(GuidStr)) {
        if (Existing->Tlbid.empty())
          Existing->Tlbid = LibGuid;
        if (Existing->Description.empty() && !TI.HelpString.empty())
          Existing->Description = TI.HelpString;
      } else {
        ComClassEntry Entry;
        Entry.Clsid = std::move(GuidStr);
        Entry.Tlbid = LibGuid;
        Entry.Description = TI.HelpString;
        Model.Classes.push_back(std::move(Entry));
      }
    } else if (TI.Kind == msft::TKIND_INTERFACE ||
               TI.Kind == msft::TKIND_DISPATCH) {
      std::string ProxyClsid;
      if (TI.Kind == msft::TKIND_DISPATCH &&
          (TI.Flags & msft::TYPEFLAG_FDUAL) == 0)
        ProxyClsid = PSDispatchClsid;
      else if ((TI.Flags &
                (msft::TYPEFLAG_FDUAL | msft::TYPEFLAG_FOLEAUTOMATION)) != 0)
        ProxyClsid = PSOAInterfaceClsid;
      else
        ProxyClsid = GuidStr;

      if (auto *Existing = Model.findProxyStubByIid(GuidStr)) {
        if (Existing->Name.empty())
          Existing->Name = TI.Name;
        if (Existing->Tlbid.empty())
          Existing->Tlbid = LibGuid;
        if (Existing->ProxyStubClsid32.empty())
          Existing->ProxyStubClsid32 = ProxyClsid;
      } else {
        ExternalProxyStubEntry PS;
        PS.Name = TI.Name;
        PS.Iid = std::move(GuidStr);
        PS.Tlbid = LibGuid;
        PS.ProxyStubClsid32 = std::move(ProxyClsid);
        Model.ProxyStubs.push_back(std::move(PS));
      }
    }
  }

  TypeLibEntry TL;
  TL.Tlbid = std::move(LibGuid);
  TL.Major = TLFile.MajorVersion;
  TL.Minor = TLFile.MinorVersion;
  // Real 10.0.28000.0 x64 mt.exe emits flags="HASDISKIMAGE" only when none of
  // the restricted/control/hidden LIBFLAG_F* bits (0x1/0x2/0x4) are set
  // (verified across 28/28 Windows SDK .tlb files).
  TL.HasDiskImageFlag = ((TLFile.LibFlags & 0x7u) == 0);
  Model.TypeLibs.push_back(std::move(TL));
  return Error::success();
}

//===----------------------------------------------------------------------===//
// ATL .rgs Script Parser & Replacements
//===----------------------------------------------------------------------===//

struct RgsToken {
  enum Kind { Eof, LBrace, RBrace, Equals, String, Word };
  Kind K = Eof;
  std::string Text;
};

static Expected<std::vector<RgsToken>> tokenizeRgs(StringRef Src,
                                                   StringRef Path) {
  std::vector<RgsToken> Tokens;
  size_t Pos = 0;
  // Strip UTF-8 BOM if present.
  if (Src.starts_with("\xEF\xBB\xBF"))
    Pos = 3;

  while (Pos < Src.size()) {
    char C = Src[Pos];
    if (std::isspace(static_cast<unsigned char>(C))) {
      ++Pos;
      continue;
    }
    if (C == '{') {
      // Only tokenize '{...}' as a single Word when its interior is a valid
      // GUID or a %PLACEHOLDER% token, not arbitrary Key{SubKey} blocks.
      size_t End = Src.find('}', Pos + 1);
      if (End != StringRef::npos) {
        StringRef Candidate = Src.slice(Pos, End + 1);
        StringRef Inner = Candidate.drop_front().drop_back();
        bool IsPlaceholder =
            Inner.size() >= 3 && Inner.front() == '%' && Inner.back() == '%' &&
            llvm::all_of(Inner.drop_front().drop_back(), [](char Ch) {
              unsigned char U = static_cast<unsigned char>(Ch);
              return std::isalnum(U) || U == '_' || U == '-';
            });
        if (WindowsGUID::isValid(Candidate, /*RequireBraces=*/true) ||
            IsPlaceholder) {
          Tokens.push_back({RgsToken::Word, Candidate.str()});
          Pos = End + 1;
          continue;
        }
      }
      Tokens.push_back({RgsToken::LBrace, "{"});
      ++Pos;
      continue;
    }
    if (C == '}') {
      Tokens.push_back({RgsToken::RBrace, "}"});
      ++Pos;
      continue;
    }
    if (C == '=') {
      Tokens.push_back({RgsToken::Equals, "="});
      ++Pos;
      continue;
    }
    if (C == '\'') {
      ++Pos;
      std::string Val;
      bool Closed = false;
      while (Pos < Src.size()) {
        if (Src[Pos] == '\'') {
          if (Pos + 1 < Src.size() && Src[Pos + 1] == '\'') {
            Val.push_back('\'');
            Pos += 2;
          } else {
            ++Pos;
            Closed = true;
            break;
          }
        } else {
          Val.push_back(Src[Pos++]);
        }
      }
      if (!Closed)
        return createStringError(inconvertibleErrorCode(),
                                 "%s: unterminated string literal in RGS",
                                 Path.str().c_str());
      Tokens.push_back({RgsToken::String, std::move(Val)});
      continue;
    }
    size_t Start = Pos;
    while (Pos < Src.size()) {
      char Ch = Src[Pos];
      if (std::isspace(static_cast<unsigned char>(Ch)) || Ch == '{' ||
          Ch == '}' || Ch == '=' || Ch == '\'')
        break;
      ++Pos;
    }
    Tokens.push_back({RgsToken::Word, Src.slice(Start, Pos).str()});
  }
  Tokens.push_back({RgsToken::Eof, ""});
  return Tokens;
}

struct RgsKeyNode {
  std::string Name;
  std::optional<std::string> DefaultValue;
  std::vector<std::pair<std::string, std::string>> Values;
  std::vector<std::unique_ptr<RgsKeyNode>> SubKeys;

  RgsKeyNode *findSubKey(StringRef KeyName) const {
    for (const auto &Sub : SubKeys)
      if (StringRef(Sub->Name).equals_insensitive(KeyName))
        return Sub.get();
    return nullptr;
  }

  RgsKeyNode *getOrCreateSubKey(StringRef KeyName) {
    if (auto *Existing = findSubKey(KeyName))
      return Existing;
    auto Node = std::make_unique<RgsKeyNode>();
    Node->Name = KeyName.str();
    RgsKeyNode *Ptr = Node.get();
    SubKeys.push_back(std::move(Node));
    return Ptr;
  }

  std::optional<StringRef> findValue(StringRef ValName) const {
    for (const auto &KV : Values)
      if (StringRef(KV.first).equals_insensitive(ValName))
        return StringRef(KV.second);
    return std::nullopt;
  }

  void setValue(StringRef ValName, std::string Val) {
    for (auto &KV : Values) {
      if (StringRef(KV.first).equals_insensitive(ValName)) {
        KV.second = std::move(Val);
        return;
      }
    }
    Values.emplace_back(ValName.str(), std::move(Val));
  }
};

class RgsParser {
public:
  RgsParser(ArrayRef<RgsToken> Tokens, StringRef Path)
      : Tokens(Tokens), Path(Path) {}

  Error parseRoot(RgsKeyNode &Root) {
    if (Error E = parseBlock(Root, false, /*Depth=*/0))
      return E;
    if (peek().K != RgsToken::Eof)
      return createStringError(inconvertibleErrorCode(),
                               "%s: unexpected token '%s' in RGS",
                               Path.str().c_str(), peek().Text.c_str());
    return Error::success();
  }

private:
  ArrayRef<RgsToken> Tokens;
  StringRef Path;
  size_t Pos = 0;

  const RgsToken &peek() const { return Tokens[Pos]; }
  const RgsToken &advance() { return Tokens[Pos++]; }

  bool isNameToken(const RgsToken &Tok) const {
    return Tok.K == RgsToken::Word || Tok.K == RgsToken::String;
  }

  Error parseTypedValue(std::string &OutVal) {
    if (peek().K != RgsToken::Equals)
      return createStringError(inconvertibleErrorCode(),
                               "%s: expected '=' in RGS value assignment",
                               Path.str().c_str());
    advance(); // '='
    if (!isNameToken(peek()))
      return createStringError(inconvertibleErrorCode(),
                               "%s: expected RGS value type (s/d/b/m)",
                               Path.str().c_str());
    std::string TypeTok = advance().Text;
    StringRef TypeRef(TypeTok);
    if (!TypeRef.equals_insensitive("s") && !TypeRef.equals_insensitive("d") &&
        !TypeRef.equals_insensitive("b") && !TypeRef.equals_insensitive("m"))
      return createStringError(inconvertibleErrorCode(),
                               "%s: invalid RGS value type '%s'",
                               Path.str().c_str(), TypeTok.c_str());
    if (!isNameToken(peek()))
      return createStringError(inconvertibleErrorCode(),
                               "%s: expected value after RGS type '%s'",
                               Path.str().c_str(), TypeTok.c_str());
    OutVal = advance().Text;
    return Error::success();
  }

  Error skipBlock() {
    if (peek().K != RgsToken::LBrace)
      return Error::success();
    advance();
    unsigned Depth = 1;
    while (Depth > 0 && peek().K != RgsToken::Eof) {
      if (peek().K == RgsToken::LBrace)
        ++Depth;
      else if (peek().K == RgsToken::RBrace)
        --Depth;
      advance();
    }
    if (Depth != 0)
      return createStringError(inconvertibleErrorCode(),
                               "%s: unclosed '{' in RGS", Path.str().c_str());
    return Error::success();
  }

  static constexpr unsigned MaxNestingDepth = 256;

  Error parseBlock(RgsKeyNode &Parent, bool ExpectRBrace, unsigned Depth) {
    if (Depth > MaxNestingDepth)
      return createStringError(inconvertibleErrorCode(),
                               "%s: RGS nesting depth exceeds maximum (%u)",
                               Path.str().c_str(), MaxNestingDepth);
    while (peek().K != RgsToken::Eof && peek().K != RgsToken::RBrace) {
      if (peek().K == RgsToken::Word &&
          StringRef(peek().Text).equals_insensitive("val")) {
        advance(); // 'val'
        if (!isNameToken(peek()))
          return createStringError(inconvertibleErrorCode(),
                                   "%s: expected value name after 'val'",
                                   Path.str().c_str());
        std::string ValName = advance().Text;
        std::string ValData;
        if (Error E = parseTypedValue(ValData))
          return E;
        Parent.setValue(ValName, std::move(ValData));
        continue;
      }

      bool IsDelete = false;
      while (peek().K == RgsToken::Word) {
        StringRef W(peek().Text);
        if (W.equals_insensitive("NoRemove") ||
            W.equals_insensitive("ForceRemove")) {
          advance();
        } else if (W.equals_insensitive("Delete")) {
          IsDelete = true;
          advance();
        } else {
          break;
        }
      }

      if (!isNameToken(peek()))
        return createStringError(inconvertibleErrorCode(),
                                 "%s: unexpected token '%s' in RGS",
                                 Path.str().c_str(), peek().Text.c_str());
      std::string KeyName = advance().Text;

      if (IsDelete) {
        if (peek().K == RgsToken::Equals) {
          std::string Dummy;
          if (Error E = parseTypedValue(Dummy))
            return E;
        }
        if (peek().K == RgsToken::LBrace) {
          if (Error E = skipBlock())
            return E;
        }
        continue;
      }

      RgsKeyNode *Child = Parent.getOrCreateSubKey(KeyName);
      if (peek().K == RgsToken::Equals) {
        std::string DefaultVal;
        if (Error E = parseTypedValue(DefaultVal))
          return E;
        Child->DefaultValue = std::move(DefaultVal);
      }
      if (peek().K == RgsToken::LBrace) {
        advance(); // '{'
        if (Error E = parseBlock(*Child, true, Depth + 1))
          return E;
      }
    }

    if (ExpectRBrace) {
      if (peek().K != RgsToken::RBrace)
        return createStringError(inconvertibleErrorCode(),
                                 "%s: expected '}' in RGS", Path.str().c_str());
      advance(); // '}'
    }
    return Error::success();
  }
};

static std::string normalizeGuidUpper(StringRef S) {
  if (auto G = WindowsGUID::parse(S))
    return G->formatCanonical(/*Upper=*/true, /*Braced=*/true);
  return S.trim().upper();
}

static std::string applyReplacements(
    StringRef Text,
    ArrayRef<std::pair<std::string, std::string>> Replacements) {
  if (Replacements.empty())
    return Text.str();
  StringMap<StringRef> Map;
  for (const auto &KV : Replacements)
    if (!KV.first.empty())
      Map[KV.first] = KV.second;

  std::string Result;
  Result.reserve(Text.size());
  size_t Pos = 0;
  while (Pos < Text.size()) {
    if (Text[Pos] == '%') {
      size_t End = Text.find('%', Pos + 1);
      if (End != StringRef::npos && End > Pos + 1) {
        StringRef Token = Text.slice(Pos, End + 1);
        auto It = Map.find(Token);
        if (It != Map.end()) {
          Result += It->second;
          Pos = End + 1;
          continue;
        }
      }
    }
    Result.push_back(Text[Pos++]);
  }
  return Result;
}

static bool isReservedHkcrSection(StringRef Name) {
  for (StringRef Reserved :
       {"CLSID", "Interface", "TypeLib", "AppID", "Component Categories",
        "Record", "MIME", "Media Type", "Licenses", "Installer"}) {
    if (Name.equals_insensitive(Reserved))
      return true;
  }
  return false;
}

static Error processRgsIntoModel(
    StringRef RgsText, StringRef Path,
    ArrayRef<std::pair<std::string, std::string>> Replacements,
    ComManifestModel &Model) {
  std::string Expanded = applyReplacements(RgsText, Replacements);
  auto TokensOrErr = tokenizeRgs(Expanded, Path);
  if (!TokensOrErr)
    return TokensOrErr.takeError();

  RgsKeyNode Root;
  RgsParser Parser(*TokensOrErr, Path);
  if (Error E = Parser.parseRoot(Root))
    return E;

  // Locate HKCR / HKEY_CLASSES_ROOT.
  std::vector<RgsKeyNode *> HkcrNodes;
  for (const auto &Child : Root.SubKeys) {
    if (StringRef(Child->Name).equals_insensitive("HKCR") ||
        StringRef(Child->Name).equals_insensitive("HKEY_CLASSES_ROOT"))
      HkcrNodes.push_back(Child.get());
  }
  if (HkcrNodes.empty())
    return Error::success();

  struct RgsClsidInfo {
    std::string Clsid;
    std::string Description;
    std::string ProgId;
    std::string VersionIndependentProgId;
    std::string ThreadingModel;
    std::string TypeLib;
  };
  StringMap<RgsClsidInfo> ClsidMap;
  std::vector<std::string> ClsidOrder;

  for (RgsKeyNode *Hkcr : HkcrNodes) {
    RgsKeyNode *ClsidSection = Hkcr->findSubKey("CLSID");
    if (!ClsidSection)
      continue;
    for (const auto &Entry : ClsidSection->SubKeys) {
      std::string UpperClsid = normalizeGuidUpper(Entry->Name);
      if (UpperClsid.empty())
        continue;
      auto [It, Inserted] = ClsidMap.try_emplace(UpperClsid);
      if (Inserted) {
        It->second.Clsid = UpperClsid;
        ClsidOrder.push_back(UpperClsid);
      }
      RgsClsidInfo &Info = It->second;
      if (Entry->DefaultValue && !Entry->DefaultValue->empty())
        Info.Description = *Entry->DefaultValue;
      if (auto *ProgKey = Entry->findSubKey("ProgID"))
        if (ProgKey->DefaultValue)
          Info.ProgId = *ProgKey->DefaultValue;
      if (auto *VIKey = Entry->findSubKey("VersionIndependentProgID"))
        if (VIKey->DefaultValue)
          Info.VersionIndependentProgId = *VIKey->DefaultValue;
      if (auto *Inproc = Entry->findSubKey("InprocServer32"))
        if (auto TM = Inproc->findValue("ThreadingModel"))
          Info.ThreadingModel = TM->str();
      if (auto *TLKey = Entry->findSubKey("TypeLib"))
        if (TLKey->DefaultValue && !TLKey->DefaultValue->empty())
          Info.TypeLib = normalizeGuidUpper(*TLKey->DefaultValue);
    }
  }

  // 1. Process HKCR\Interface entries (must match an entry in HKCR\CLSID).
  StringSet<> InterfaceClsids;
  for (RgsKeyNode *Hkcr : HkcrNodes) {
    RgsKeyNode *IfaceSection = Hkcr->findSubKey("Interface");
    if (!IfaceSection)
      continue;
    for (const auto &Entry : IfaceSection->SubKeys) {
      std::string UpperIid = normalizeGuidUpper(Entry->Name);
      std::string IfaceName = Entry->DefaultValue.value_or("");
      auto ClsidIt = ClsidMap.find(UpperIid);
      if (ClsidIt == ClsidMap.end()) {
        return createStringError(
            inconvertibleErrorCode(),
            "Interface %s (%s) has no matching entry in the CLSID section.",
            UpperIid.c_str(), IfaceName.c_str());
      }
      InterfaceClsids.insert(UpperIid);

      std::string PsClsid = UpperIid;
      if (auto *PSKey = Entry->findSubKey("ProxyStubClsid32"))
        if (PSKey->DefaultValue && !PSKey->DefaultValue->empty())
          PsClsid = normalizeGuidUpper(*PSKey->DefaultValue);

      std::string NumMethods;
      if (auto *NMKey = Entry->findSubKey("NumMethods"))
        if (NMKey->DefaultValue)
          NumMethods = *NMKey->DefaultValue;

      std::string BaseIface;
      if (auto *BIKey = Entry->findSubKey("BaseInterface")) {
        if (BIKey->DefaultValue && !BIKey->DefaultValue->empty()) {
          std::string Norm = normalizeGuidUpper(*BIKey->DefaultValue);
          if (Norm != "{00000000-0000-0000-C000-000000000046}")
            BaseIface = std::move(Norm);
        }
      }

      std::string Tlbid;
      if (auto *TLKey = Entry->findSubKey("TypeLib"))
        if (TLKey->DefaultValue && !TLKey->DefaultValue->empty())
          Tlbid = normalizeGuidUpper(*TLKey->DefaultValue);

      std::string ThreadingModel = ClsidIt->second.ThreadingModel;

      if (auto *Existing = Model.findProxyStubByIid(UpperIid)) {
        if (Existing->Name.empty())
          Existing->Name = IfaceName;
        if (Existing->Tlbid.empty())
          Existing->Tlbid = Tlbid;
        if (Existing->BaseInterface.empty())
          Existing->BaseInterface = BaseIface;
        if (Existing->NumMethods.empty())
          Existing->NumMethods = NumMethods;
        if (Existing->ProxyStubClsid32.empty())
          Existing->ProxyStubClsid32 = PsClsid;
        if (Existing->ThreadingModel.empty())
          Existing->ThreadingModel = ThreadingModel;
      } else {
        ExternalProxyStubEntry PS;
        PS.Name = std::move(IfaceName);
        PS.Iid = UpperIid;
        PS.Tlbid = std::move(Tlbid);
        PS.BaseInterface = std::move(BaseIface);
        PS.NumMethods = std::move(NumMethods);
        PS.ProxyStubClsid32 = std::move(PsClsid);
        PS.ThreadingModel = std::move(ThreadingModel);
        Model.ProxyStubs.push_back(std::move(PS));
      }
    }
  }

  // 2. Discover CLSIDs referenced by top-level ProgIDs under HKCR.
  StringSet<> TopLevelReferencedClsids;
  std::vector<std::string> ReferencedOrder;
  for (RgsKeyNode *Hkcr : HkcrNodes) {
    for (const auto &Child : Hkcr->SubKeys) {
      if (isReservedHkcrSection(Child->Name))
        continue;
      if (auto *ClsidSub = Child->findSubKey("CLSID")) {
        if (ClsidSub->DefaultValue && !ClsidSub->DefaultValue->empty()) {
          std::string Target = normalizeGuidUpper(*ClsidSub->DefaultValue);
          if (TopLevelReferencedClsids.insert(Target).second)
            ReferencedOrder.push_back(Target);
        }
      }
    }
  }

  auto mergeRgsClsidIntoClass = [](ComClassEntry &Dst,
                                   const RgsClsidInfo &Src) {
    if (Dst.Tlbid.empty() && !Src.TypeLib.empty())
      Dst.Tlbid = Src.TypeLib;
    if (Dst.Description.empty() && !Src.Description.empty())
      Dst.Description = Src.Description;
    if (Dst.ThreadingModel.empty() && !Src.ThreadingModel.empty())
      Dst.ThreadingModel = Src.ThreadingModel;
    if (Dst.VersionIndependentProgId.empty() &&
        !Src.VersionIndependentProgId.empty())
      Dst.VersionIndependentProgId = Src.VersionIndependentProgId;
    if (!Src.ProgId.empty() && !llvm::is_contained(Dst.ProgIds, Src.ProgId))
      Dst.ProgIds.push_back(Src.ProgId);
  };

  // First merge into any existing TLB coclass entries with matching CLSID.
  StringSet<> HandledClsids;
  for (const std::string &Clsid : ClsidOrder) {
    if (InterfaceClsids.contains(Clsid))
      continue;
    if (auto *Existing = Model.findClassByClsid(Clsid)) {
      mergeRgsClsidIntoClass(*Existing, ClsidMap[Clsid]);
      HandledClsids.insert(Clsid);
    }
  }

  // Then emit new <comClass> entries for CLSIDs referenced by top-level ProgIDs.
  for (const std::string &Clsid : ReferencedOrder) {
    if (InterfaceClsids.contains(Clsid) || HandledClsids.contains(Clsid))
      continue;
    auto It = ClsidMap.find(Clsid);
    if (It == ClsidMap.end())
      continue;
    ComClassEntry Entry;
    Entry.Clsid = It->second.Clsid;
    mergeRgsClsidIntoClass(Entry, It->second);
    Model.Classes.push_back(std::move(Entry));
    HandledClsids.insert(Clsid);
  }

  return Error::success();
}

} // namespace

std::string mt::xmlEscapeAttr(StringRef S) {
  std::string Out;
  Out.reserve(S.size());
  for (char C : S) {
    switch (C) {
    case '&': Out += "&amp;"; break;
    case '<': Out += "&lt;"; break;
    case '>': Out += "&gt;"; break;
    case '"': Out += "&quot;"; break;
    default: Out.push_back(C); break;
    }
  }
  return Out;
}

std::string mt::xmlEscapeText(StringRef S) {
  std::string Out;
  Out.reserve(S.size());
  for (char C : S) {
    switch (C) {
    case '&': Out += "&amp;"; break;
    case '<': Out += "&lt;"; break;
    case '>': Out += "&gt;"; break;
    default: Out.push_back(C); break;
    }
  }
  return Out;
}

Expected<std::unique_ptr<MemoryBuffer>>
mt::generateManifestFromComInputs(ArrayRef<std::string> TlbPaths,
                                  ArrayRef<std::string> RgsPaths,
                                  StringRef ReplacementsPath,
                                  StringRef DllName) {
  std::vector<std::pair<std::string, std::string>> Replacements;
  if (!ReplacementsPath.empty()) {
    ErrorOr<std::unique_ptr<MemoryBuffer>> RepBufOrErr =
        MemoryBuffer::getFile(ReplacementsPath);
    if (!RepBufOrErr)
      return createStringError(RepBufOrErr.getError(), "%s: %s",
                               ReplacementsPath.str().c_str(),
                               RepBufOrErr.getError().message().c_str());
    auto RepOrErr =
        windows_manifest::parseReplacementsXML((*RepBufOrErr)->getMemBufferRef());
    if (!RepOrErr)
      return RepOrErr.takeError();
    Replacements = std::move(*RepOrErr);
  }

  ComManifestModel Model;

  // Parse TLB inputs first so TLB metadata (tlbid, description) takes priority
  // when merging same-CLSID entries with RGS.
  for (const std::string &TlbPath : TlbPaths) {
    ErrorOr<std::unique_ptr<MemoryBuffer>> BufOrErr =
        MemoryBuffer::getFile(TlbPath);
    if (!BufOrErr)
      return createStringError(BufOrErr.getError(), "%s: %s", TlbPath.c_str(),
                               BufOrErr.getError().message().c_str());
    if (Error E = loadMsftTypeLibIntoModel(
            arrayRefFromStringRef((*BufOrErr)->getBuffer()), TlbPath, Model))
      return std::move(E);
  }

  for (const std::string &RgsPath : RgsPaths) {
    ErrorOr<std::unique_ptr<MemoryBuffer>> BufOrErr =
        MemoryBuffer::getFile(RgsPath);
    if (!BufOrErr)
      return createStringError(BufOrErr.getError(), "%s: %s", RgsPath.c_str(),
                               BufOrErr.getError().message().c_str());
    if (Error E = processRgsIntoModel((*BufOrErr)->getBuffer(), RgsPath,
                                      Replacements, Model))
      return std::move(E);
  }

  std::string XML;
  raw_string_ostream OS(XML);
  OS << "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
     << "<assembly xmlns=\"urn:schemas-microsoft-com:asm.v1\" "
        "manifestVersion=\"1.0\">"
     << "<file name=\"" << xmlEscapeAttr(DllName) << "\" hashalg=\"SHA1\">";

  for (const ComClassEntry &C : Model.Classes) {
    OS << "<comClass clsid=\"" << xmlEscapeAttr(C.Clsid) << "\"";
    if (!C.Tlbid.empty())
      OS << " tlbid=\"" << xmlEscapeAttr(C.Tlbid) << "\"";
    if (!C.Description.empty())
      OS << " description=\"" << xmlEscapeAttr(C.Description) << "\"";
    if (!C.ThreadingModel.empty())
      OS << " threadingModel=\"" << xmlEscapeAttr(C.ThreadingModel) << "\"";
    if (!C.VersionIndependentProgId.empty())
      OS << " progid=\"" << xmlEscapeAttr(C.VersionIndependentProgId) << "\"";
    OS << ">";
    for (const std::string &P : C.ProgIds)
      OS << "<progid>" << xmlEscapeText(P) << "</progid>";
    OS << "</comClass>";
  }

  for (const TypeLibEntry &TL : Model.TypeLibs) {
    OS << "<typelib tlbid=\"" << xmlEscapeAttr(TL.Tlbid) << "\" version=\""
       << TL.Major << "." << TL.Minor << "\" helpdir=\"\"";
    if (TL.HasDiskImageFlag)
      OS << " flags=\"HASDISKIMAGE\"";
    OS << "></typelib>";
  }

  OS << "</file>";

  for (const ExternalProxyStubEntry &PS : Model.ProxyStubs) {
    OS << "<comInterfaceExternalProxyStub name=\"" << xmlEscapeAttr(PS.Name)
       << "\" iid=\"" << xmlEscapeAttr(PS.Iid) << "\"";
    if (!PS.Tlbid.empty())
      OS << " tlbid=\"" << xmlEscapeAttr(PS.Tlbid) << "\"";
    if (!PS.BaseInterface.empty())
      OS << " baseInterface=\"" << xmlEscapeAttr(PS.BaseInterface) << "\"";
    if (!PS.NumMethods.empty())
      OS << " numMethods=\"" << xmlEscapeAttr(PS.NumMethods) << "\"";
    if (!PS.ProxyStubClsid32.empty())
      OS << " proxyStubClsid32=\"" << xmlEscapeAttr(PS.ProxyStubClsid32)
         << "\"";
    if (!PS.ThreadingModel.empty())
      OS << " threadingModel=\"" << xmlEscapeAttr(PS.ThreadingModel) << "\"";
    OS << "></comInterfaceExternalProxyStub>";
  }

  OS << "</assembly>\n";
  return MemoryBuffer::getMemBufferCopy(OS.str(), "com_manifest");
}
