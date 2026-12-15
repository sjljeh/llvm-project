//===--- SHA512.h - SHA-384 and SHA-512 implementation ----------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file implements the SHA-384 and SHA-512 Secure Hash Algorithms as
// defined in FIPS 180-4 / RFC 6234.
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_SUPPORT_SHA512_H
#define LLVM_SUPPORT_SHA512_H

#include "llvm/Support/Compiler.h"
#include <array>
#include <cstdint>

namespace llvm {

template <typename T> class ArrayRef;
class StringRef;

/// Computes SHA-512 hashes (64-byte / 512-bit digest).
class SHA512 {
public:
  explicit SHA512() { init(); }

  /// Reinitialize the internal state.
  LLVM_ABI void init();

  /// Digest more data.
  LLVM_ABI void update(ArrayRef<uint8_t> Data);

  /// Digest more data.
  LLVM_ABI void update(StringRef Str);

  /// Return the current raw 512-bit SHA-512 digest for the digested data since
  /// the last call to init(). This call pads and finalizes the internal state
  /// and is not suited for getting an intermediate result (see result()).
  LLVM_ABI std::array<uint8_t, 64> final();

  /// Return the current raw 512-bit SHA-512 digest without invalidating the
  /// internal state so that further calls to update() can be made.
  LLVM_ABI std::array<uint8_t, 64> result() const;

  /// Returns a raw 512-bit SHA-512 hash for the given data.
  LLVM_ABI static std::array<uint8_t, 64> hash(ArrayRef<uint8_t> Data);

protected:
  explicit SHA512(bool /*SkipInit*/) {}
  enum { BLOCK_LENGTH = 128 };
  enum { HASH_LENGTH = 64 };

  struct {
    uint8_t Buffer[BLOCK_LENGTH];
    uint64_t State[8];
    uint64_t ByteCountLow;
    uint64_t ByteCountHigh;
    uint8_t BufferOffset;
  } InternalState;

  void initWithIV(const uint64_t IV[8]);
  void hashBlock(const uint8_t *Block);
  void pad();
};

/// Computes SHA-384 hashes (48-byte / 384-bit digest).
class SHA384 : private SHA512 {
public:
  explicit SHA384() : SHA512(/*SkipInit=*/true) { init(); }

  /// Reinitialize the internal state.
  LLVM_ABI void init();

  /// Digest more data.
  using SHA512::update;

  /// Return the current raw 384-bit SHA-384 digest for the digested data since
  /// the last call to init(). This call pads and finalizes the internal state
  /// and is not suited for getting an intermediate result (see result()).
  LLVM_ABI std::array<uint8_t, 48> final();

  /// Return the current raw 384-bit SHA-384 digest without invalidating the
  /// internal state so that further calls to update() can be made.
  LLVM_ABI std::array<uint8_t, 48> result() const;

  /// Returns a raw 384-bit SHA-384 hash for the given data.
  LLVM_ABI static std::array<uint8_t, 48> hash(ArrayRef<uint8_t> Data);
};

} // namespace llvm

#endif // LLVM_SUPPORT_SHA512_H
