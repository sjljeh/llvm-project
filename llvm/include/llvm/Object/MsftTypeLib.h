//===- MsftTypeLib.h - MSFT v2 binary TypeLib (.tlb) reader -----*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Pure-C++ bounds-checked reader for Microsoft OLE Automation MSFT v2 binary
// type libraries (.tlb), shared by llvm-midl (importlib resolution) and
// llvm-mt (-tlb: COM manifest generation).
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_OBJECT_MSFTTYPELIB_H
#define LLVM_OBJECT_MSFTTYPELIB_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Compiler.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/WindowsGUID.h"
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace llvm {
namespace object {
namespace msft {

constexpr uint32_t MsftMagic = 0x5446534Du; // "MSFT"

enum TypeKind : uint32_t {
  TKIND_ENUM = 0,
  TKIND_RECORD = 1,
  TKIND_MODULE = 2,
  TKIND_INTERFACE = 3,
  TKIND_DISPATCH = 4,
  TKIND_COCLASS = 5,
  TKIND_ALIAS = 6,
  TKIND_UNION = 7,
};

enum TypeFlags : uint32_t {
  TYPEFLAG_FAPPOBJECT = 0x0001,
  TYPEFLAG_FCANCREATE = 0x0002,
  TYPEFLAG_FLICENSED = 0x0004,
  TYPEFLAG_FPREDECLID = 0x0008,
  TYPEFLAG_FHIDDEN = 0x0010,
  TYPEFLAG_FCONTROL = 0x0020,
  TYPEFLAG_FDUAL = 0x0040,
  TYPEFLAG_FNONEXTENSIBLE = 0x0080,
  TYPEFLAG_FOLEAUTOMATION = 0x0100,
  TYPEFLAG_FRESTRICTED = 0x0200,
  TYPEFLAG_FAGGREGATABLE = 0x0400,
  TYPEFLAG_FREPLACEABLE = 0x0800,
  TYPEFLAG_FDISPATCHABLE = 0x1000,
  TYPEFLAG_FREVERSEBIND = 0x2000,
  TYPEFLAG_FPROXY = 0x4000,
};

struct TypeInfoSummary {
  TypeKind Kind = TKIND_INTERFACE;
  uint32_t Flags = 0;
  std::string Name;
  std::string HelpString;
  std::optional<WindowsGUID> Guid;
};

struct TypeLibFile {
  WindowsGUID LibGuid;
  bool HasLibGuid = false;
  uint16_t MajorVersion = 0;
  uint16_t MinorVersion = 0;
  uint32_t Lcid = 0;
  uint32_t Lcid2 = 0;
  uint32_t VarFlags = 0;
  uint32_t LibFlags = 0;
  std::string Name;
  std::vector<TypeInfoSummary> TypeInfos;
};

/// Parse an MSFT v2 binary type library (.tlb) from \p Data.
LLVM_ABI Expected<TypeLibFile> parseMsftTypeLib(ArrayRef<uint8_t> Data,
                                                StringRef SourceName = "<tlb>");

} // end namespace msft
} // end namespace object
} // end namespace llvm

#endif // LLVM_OBJECT_MSFTTYPELIB_H
