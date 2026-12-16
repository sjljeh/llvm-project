//===- MIDLTypeLayout.h - Shared MIDL type size & alignment layout -*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_TOOLS_LLVM_MIDL_MIDLTYPELAYOUT_H
#define LLVM_TOOLS_LLVM_MIDL_MIDLTYPELAYOUT_H

#include "MIDLAST.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringSet.h"
#include <cstdint>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace llvm {
namespace midl {

/// Shared type size, alignment, and struct field-offset calculator used by
/// both MIDLTypeLibEmitter and MIDLProxyEmitter.
class MIDLTypeLayout {
public:
  MIDLTypeLayout(const MIDLUnit &Unit, uint32_t PtrSize, uint32_t PackAlign,
                 const LibraryDecl *ScopeLib = nullptr);

  uint32_t getPointerSize() const { return PtrSize; }
  uint32_t getPackAlign() const { return PackAlign; }

  /// Resolve numeric array dimensions on \p T. Returns empty if any dimension
  /// is non-numeric or zero.
  static std::vector<uint32_t> resolveArrayDims(const TypeRef &T);

  /// Return the product of all fixed array dimensions on \p T, or 0 if not a
  /// valid fixed-size array.
  static uint32_t parseArrayElementCount(const TypeRef &T);

  /// Compute (Size, Alignment) in bytes for \p T, applying fixed array
  /// dimensions on all type paths (primitives, enums, typedefs, structs,
  /// encapsulated unions, and fallbacks).
  std::pair<uint32_t, uint32_t> computeSizeAndAlign(const TypeRef &T) const;

  /// Compute (Size, Alignment) in bytes for struct, union, or encapsulated
  /// union \p SD.
  std::pair<uint32_t, uint32_t>
  computeStructSizeAndAlign(const StructDecl &SD) const;

  /// Compute byte offsets for each field of \p SD (all 0 for unions).
  std::vector<uint32_t> computeStructFieldOffsets(const StructDecl &SD) const;

private:
  uint32_t PtrSize = 8;
  uint32_t PackAlign = 8;
  StringMap<const TypedefDecl *> Typedefs;
  StringMap<const StructDecl *> Structs;
  StringMap<const EnumDecl *> Enums;
  StringSet<> ObjectInterfaces;

  std::pair<uint32_t, uint32_t>
  computeTypeImpl(const TypeRef &T, std::set<std::string> &Visited) const;

  std::pair<uint32_t, uint32_t>
  computeFieldSizeAndAlign(const FieldDecl &F,
                           std::set<std::string> &Visited) const;

  std::pair<uint32_t, uint32_t>
  computeStructImpl(const StructDecl &SD, std::set<std::string> &Visited) const;
};

} // namespace midl
} // namespace llvm

#endif // LLVM_TOOLS_LLVM_MIDL_MIDLTYPELAYOUT_H
