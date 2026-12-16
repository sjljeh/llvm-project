//===- MIDLTypeLayout.cpp - Shared MIDL type size & alignment layout ------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "MIDLTypeLayout.h"
#include "llvm/Support/MathExtras.h"
#include <algorithm>

using namespace llvm;
using namespace llvm::midl;

namespace {

static std::pair<uint32_t, uint32_t>
applyArrayDims(std::pair<uint32_t, uint32_t> Base, const TypeRef &T) {
  if (!T.ArrayDims.empty()) {
    uint32_t Count = MIDLTypeLayout::parseArrayElementCount(T);
    if (Count > 0)
      return {Base.first * Count, Base.second};
  }
  return Base;
}

static std::optional<std::pair<uint32_t, uint32_t>>
lookupBuiltinSizeAndAlign(StringRef B, uint32_t PtrSize) {
  if (B == "char" || B == "CHAR" || B == "small" || B == "byte" ||
      B == "BYTE" || B == "boolean" || B == "Boolean" || B == "Int8" ||
      B == "UInt8")
    return std::make_pair(1u, 1u);
  if (B == "short" || B == "SHORT" || B == "USHORT" || B == "WORD" ||
      B == "INT16" || B == "UINT16" || B == "Int16" || B == "UInt16" ||
      B == "VARIANT_BOOL" || B == "wchar_t" || B == "WCHAR" || B == "OLECHAR" ||
      B == "Char")
    return std::make_pair(2u, 2u);
  if (B == "long" || B == "LONG" || B == "ULONG" || B == "DWORD" ||
      B == "int" || B == "UINT" || B == "INT32" || B == "UINT32" ||
      B == "Int32" || B == "UInt32" || B == "float" || B == "FLOAT" ||
      B == "Single" || B == "HRESULT" || B == "SCODE" ||
      B == "error_status_t" || B == "LCID" || B == "DISPID" || B == "BOOL")
    return std::make_pair(4u, 4u);
  if (B == "double" || B == "DOUBLE" || B == "Double" || B == "hyper" ||
      B == "__int64" || B == "long long" || B == "INT64" || B == "UINT64" ||
      B == "Int64" || B == "UInt64" || B == "CY" || B == "CURRENCY" ||
      B == "DATE")
    return std::make_pair(8u, 8u);
  if (B == "DECIMAL")
    return std::make_pair(16u, 8u);
  if (B == "GUID" || B == "IID" || B == "CLSID")
    return std::make_pair(16u, 4u);
  if (B == "VARIANT")
    return std::make_pair(PtrSize == 8 ? 24u : 16u, PtrSize);
  if (B == "BSTR" || B == "LPSTR" || B == "LPCSTR" || B == "LPWSTR" ||
      B == "LPCWSTR" || B == "LPOLESTR" || B == "LPCOLESTR" ||
      B == "LPSAFEARRAY" || B == "IUnknown" || B == "IDispatch" ||
      B == "IInspectable" || B == "HWND" || B == "HANDLE" || B == "handle_t" ||
      B == "HINSTANCE" || B == "PVOID" || B == "LPVOID")
    return std::make_pair(PtrSize, PtrSize);
  return std::nullopt;
}

} // namespace

MIDLTypeLayout::MIDLTypeLayout(const MIDLUnit &Unit, uint32_t PtrSize,
                               uint32_t PackAlign, const LibraryDecl *ScopeLib)
    : PtrSize(PtrSize), PackAlign(PackAlign ? PackAlign : 8) {
  auto addTD = [&](const TypedefDecl &TD) {
    if (!TD.Name.empty())
      Typedefs[TD.Name] = &TD;
  };
  auto addS = [&](const StructDecl &S) {
    if (!S.Name.empty())
      Structs[S.Name] = &S;
    if (!S.TypedefName.empty())
      Structs[S.TypedefName] = &S;
  };
  auto addE = [&](const EnumDecl &E) {
    if (!E.Name.empty())
      Enums[E.Name] = &E;
    if (!E.TypedefName.empty())
      Enums[E.TypedefName] = &E;
  };

  auto addI = [&](const InterfaceDecl &I) {
    if (!I.Name.empty() && I.isObjectInterface())
      ObjectInterfaces.insert(I.Name);
  };

  for (const auto &TD : Unit.Typedefs)
    addTD(TD);
  for (const auto &S : Unit.Structs)
    addS(S);
  for (const auto &E : Unit.Enums)
    addE(E);
  for (const auto &I : Unit.Interfaces)
    addI(I);

  for (const auto &L : Unit.Libraries) {
    if (&L == ScopeLib)
      continue;
    for (const auto &TD : L.Typedefs)
      addTD(TD);
    for (const auto &S : L.Structs)
      addS(S);
    for (const auto &E : L.Enums)
      addE(E);
    for (const auto &I : L.Interfaces)
      addI(I);
  }
  // Ensure the active library's declarations take precedence over top-level.
  if (ScopeLib) {
    for (const auto &TD : ScopeLib->Typedefs)
      addTD(TD);
    for (const auto &S : ScopeLib->Structs)
      addS(S);
    for (const auto &E : ScopeLib->Enums)
      addE(E);
    for (const auto &I : ScopeLib->Interfaces)
      addI(I);
  }
}

std::vector<uint32_t> MIDLTypeLayout::resolveArrayDims(const TypeRef &T) {
  std::vector<uint32_t> Dims;
  for (const auto &D : T.ArrayDims) {
    uint64_t V = 0;
    if (!StringRef(D).trim().getAsInteger(0, V) && V > 0)
      Dims.push_back(static_cast<uint32_t>(V));
    else
      return {};
  }
  return Dims;
}

uint32_t MIDLTypeLayout::parseArrayElementCount(const TypeRef &T) {
  auto Dims = resolveArrayDims(T);
  if (Dims.empty())
    return 0;
  uint64_t Total = 1;
  for (uint32_t D : Dims)
    Total *= D;
  return static_cast<uint32_t>(Total);
}

std::pair<uint32_t, uint32_t>
MIDLTypeLayout::computeSizeAndAlign(const TypeRef &T) const {
  std::set<std::string> Visited;
  return computeTypeImpl(T, Visited);
}

std::pair<uint32_t, uint32_t>
MIDLTypeLayout::computeStructSizeAndAlign(const StructDecl &SD) const {
  std::set<std::string> Visited;
  std::string Key = SD.effectiveName();
  if (!Key.empty())
    Visited.insert(Key);
  return computeStructImpl(SD, Visited);
}

std::vector<uint32_t>
MIDLTypeLayout::computeStructFieldOffsets(const StructDecl &SD) const {
  std::vector<uint32_t> Offs;
  Offs.reserve(SD.Fields.size());
  uint32_t CurOff = 0;
  for (const auto &F : SD.Fields) {
    if (SD.IsUnion) {
      Offs.push_back(0);
    } else {
      std::set<std::string> Visited;
      std::string Key = SD.effectiveName();
      if (!Key.empty())
        Visited.insert(Key);
      auto [FSz, FAl] = computeFieldSizeAndAlign(F, Visited);
      FAl = std::max<uint32_t>(1u, std::min(FAl, PackAlign));
      CurOff = static_cast<uint32_t>(alignTo(CurOff, FAl));
      Offs.push_back(CurOff);
      CurOff += FSz;
    }
  }
  return Offs;
}

std::pair<uint32_t, uint32_t>
MIDLTypeLayout::computeFieldSizeAndAlign(const FieldDecl &F,
                                         std::set<std::string> &Visited) const {
  if (F.NestedStruct)
    return applyArrayDims(computeStructImpl(*F.NestedStruct, Visited), F.Type);
  if (F.NestedEnum)
    return applyArrayDims({4u, 4u}, F.Type);
  return computeTypeImpl(F.Type, Visited);
}

std::pair<uint32_t, uint32_t>
MIDLTypeLayout::computeStructImpl(const StructDecl &SD,
                                  std::set<std::string> &Visited) const {
  if (SD.IsEncapsulatedUnion) {
    auto [SwSz, SwAl] = computeTypeImpl(SD.SwitchType, Visited);
    SwAl = std::max<uint32_t>(1u, std::min(SwAl, PackAlign));
    uint32_t UnionSize = 1;
    uint32_t UnionAlign = 1;
    for (const auto &F : SD.Fields) {
      auto [FSz, FAl] = computeFieldSizeAndAlign(F, Visited);
      FAl = std::max<uint32_t>(1u, std::min(FAl, PackAlign));
      UnionAlign = std::max(UnionAlign, FAl);
      UnionSize = std::max(UnionSize, FSz);
    }
    UnionSize = static_cast<uint32_t>(alignTo(UnionSize, UnionAlign));
    uint32_t UnionOff = static_cast<uint32_t>(alignTo(SwSz, UnionAlign));
    uint32_t MaxAlign = std::max(SwAl, UnionAlign);
    uint32_t Total =
        static_cast<uint32_t>(alignTo(UnionOff + UnionSize, MaxAlign));
    return {Total, MaxAlign};
  }

  uint32_t CurOff = 0;
  uint32_t MaxAlign = 1;
  uint32_t MaxSize = 0;
  for (const auto &F : SD.Fields) {
    auto [FSz, FAl] = computeFieldSizeAndAlign(F, Visited);
    FAl = std::max<uint32_t>(1u, std::min(FAl, PackAlign));
    MaxAlign = std::max(MaxAlign, FAl);
    if (SD.IsUnion) {
      MaxSize = std::max(MaxSize, FSz);
    } else {
      CurOff = static_cast<uint32_t>(alignTo(CurOff, FAl));
      CurOff += FSz;
    }
  }
  uint32_t Total = SD.IsUnion ? MaxSize : CurOff;
  Total = static_cast<uint32_t>(
      alignTo(std::max<uint32_t>(Total, 1u), MaxAlign));
  return {Total, MaxAlign};
}

std::pair<uint32_t, uint32_t>
MIDLTypeLayout::computeTypeImpl(const TypeRef &T,
                                std::set<std::string> &Visited) const {
  if (T.PointerDepth > 0 || T.IsSafeArray)
    return applyArrayDims({PtrSize, PtrSize}, T);

  StringRef B = T.BaseName;
  if (auto Builtin = lookupBuiltinSizeAndAlign(B, PtrSize))
    return applyArrayDims(*Builtin, T);

  if (!Visited.insert(B.str()).second)
    return applyArrayDims({4u, 4u}, T);
  struct ScopedErase {
    std::set<std::string> &Set;
    std::string Key;
    ~ScopedErase() { Set.erase(Key); }
  } Guard{Visited, B.str()};

  if (ObjectInterfaces.count(B))
    return applyArrayDims({PtrSize, PtrSize}, T);

  if (Enums.count(B))
    return applyArrayDims({4u, 4u}, T);

  if (auto TDIt = Typedefs.find(B); TDIt != Typedefs.end()) {
    const TypedefDecl *TD = TDIt->second;
    if (TD->Attrs.has("context_handle"))
      return applyArrayDims({PtrSize, PtrSize}, T);
    // For [user_marshal(LocalType)], prefer measuring the named local type
    // when it is known in the translation unit; otherwise fall through to
    // TD->Underlying (which is also exact for [wire_marshal(WireType)]).
    if (auto Local = TD->Attrs.getFirstArg("user_marshal")) {
      StringRef LocalName = StringRef(*Local).trim();
      if (auto LocalBuiltin = lookupBuiltinSizeAndAlign(LocalName, PtrSize))
        return applyArrayDims(*LocalBuiltin, T);
      if (Structs.count(LocalName) || Enums.count(LocalName) ||
          Typedefs.count(LocalName)) {
        TypeRef LocalRef;
        LocalRef.BaseName = LocalName.str();
        return applyArrayDims(computeTypeImpl(LocalRef, Visited), T);
      }
    }
    return applyArrayDims(computeTypeImpl(TD->Underlying, Visited), T);
  }

  if (auto SIt = Structs.find(B); SIt != Structs.end())
    return applyArrayDims(computeStructImpl(*SIt->second, Visited), T);

  return applyArrayDims({4u, 4u}, T);
}
