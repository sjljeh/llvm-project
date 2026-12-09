//===--- SHA512.cpp - SHA-384 and SHA-512 implementation --------*- C++ -*-===//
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

#include "llvm/Support/SHA512.h"
#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Endian.h"
#include <algorithm>
#include <cstring>

namespace llvm {

namespace {

constexpr uint64_t K[80] = {
    0x428a2f98d728ae22ULL, 0x7137449123ef65cdULL, 0xb5c0fbcfec4d3b2fULL,
    0xe9b5dba58189dbbcULL, 0x3956c25bf348b538ULL, 0x59f111f1b605d019ULL,
    0x923f82a4af194f9bULL, 0xab1c5ed5da6d8118ULL, 0xd807aa98a3030242ULL,
    0x12835b0145706fbeULL, 0x243185be4ee4b28cULL, 0x550c7dc3d5ffb4e2ULL,
    0x72be5d74f27b896fULL, 0x80deb1fe3b1696b1ULL, 0x9bdc06a725c71235ULL,
    0xc19bf174cf692694ULL, 0xe49b69c19ef14ad2ULL, 0xefbe4786384f25e3ULL,
    0x0fc19dc68b8cd5b5ULL, 0x240ca1cc77ac9c65ULL, 0x2de92c6f592b0275ULL,
    0x4a7484aa6ea6e483ULL, 0x5cb0a9dcbd41fbd4ULL, 0x76f988da831153b5ULL,
    0x983e5152ee66dfabULL, 0xa831c66d2db43210ULL, 0xb00327c898fb213fULL,
    0xbf597fc7beef0ee4ULL, 0xc6e00bf33da88fc2ULL, 0xd5a79147930aa725ULL,
    0x06ca6351e003826fULL, 0x142929670a0e6e70ULL, 0x27b70a8546d22ffcULL,
    0x2e1b21385c26c926ULL, 0x4d2c6dfc5ac42aedULL, 0x53380d139d95b3dfULL,
    0x650a73548baf63deULL, 0x766a0abb3c77b2a8ULL, 0x81c2c92e47edaee6ULL,
    0x92722c851482353bULL, 0xa2bfe8a14cf10364ULL, 0xa81a664bbc423001ULL,
    0xc24b8b70d0f89791ULL, 0xc76c51a30654be30ULL, 0xd192e819d6ef5218ULL,
    0xd69906245565a910ULL, 0xf40e35855771202aULL, 0x106aa07032bbd1b8ULL,
    0x19a4c116b8d2d0c8ULL, 0x1e376c085141ab53ULL, 0x2748774cdf8eeb99ULL,
    0x34b0bcb5e19b48a8ULL, 0x391c0cb3c5c95a63ULL, 0x4ed8aa4ae3418acbULL,
    0x5b9cca4f7763e373ULL, 0x682e6ff3d6b2b8a3ULL, 0x748f82ee5defb2fcULL,
    0x78a5636f43172f60ULL, 0x84c87814a1f0ab72ULL, 0x8cc702081a6439ecULL,
    0x90befffa23631e28ULL, 0xa4506cebde82bde9ULL, 0xbef9a3f7b2c67915ULL,
    0xc67178f2e372532bULL, 0xca273eceea26619cULL, 0xd186b8c721c0c207ULL,
    0xeada7dd6cde0eb1eULL, 0xf57d4f7fee6ed178ULL, 0x06f067aa72176fbaULL,
    0x0a637dc5a2c898a6ULL, 0x113f9804bef90daeULL, 0x1b710b35131c471bULL,
    0x28db77f523047d84ULL, 0x32caab7b40c72493ULL, 0x3c9ebe0a15c9bebcULL,
    0x431d67c49c100d4cULL, 0x4cc5d4becb3e42b6ULL, 0x597f299cfc657e2aULL,
    0x5fcb6fab3ad6faecULL, 0x6c44198c4a475817ULL,
};

constexpr uint64_t SHA512IV[8] = {
    0x6a09e667f3bcc908ULL, 0xbb67ae8584caa73bULL, 0x3c6ef372fe94f82bULL,
    0xa54ff53a5f1d36f1ULL, 0x510e527fade682d1ULL, 0x9b05688c2b3e6c1fULL,
    0x1f83d9abfb41bd6bULL, 0x5be0cd19137e2179ULL,
};

constexpr uint64_t SHA384IV[8] = {
    0xcbbb9d5dc1059ed8ULL, 0x629a292a367cd507ULL, 0x9159015a3070dd17ULL,
    0x152fecd8f70e5939ULL, 0x67332667ffc00b31ULL, 0x8eb44a8768581511ULL,
    0xdb0c2e0d64f98fa7ULL, 0x47b5481dbefa4fa4ULL,
};

inline uint64_t rotr64(uint64_t X, unsigned N) {
  return (X >> N) | (X << (64 - N));
}

inline uint64_t ch64(uint64_t X, uint64_t Y, uint64_t Z) {
  return (X & Y) ^ (~X & Z);
}

inline uint64_t maj64(uint64_t X, uint64_t Y, uint64_t Z) {
  return (X & Y) ^ (X & Z) ^ (Y & Z);
}

inline uint64_t bigSigma0(uint64_t X) {
  return rotr64(X, 28) ^ rotr64(X, 34) ^ rotr64(X, 39);
}

inline uint64_t bigSigma1(uint64_t X) {
  return rotr64(X, 14) ^ rotr64(X, 18) ^ rotr64(X, 41);
}

inline uint64_t smallSigma0(uint64_t X) {
  return rotr64(X, 1) ^ rotr64(X, 8) ^ (X >> 7);
}

inline uint64_t smallSigma1(uint64_t X) {
  return rotr64(X, 19) ^ rotr64(X, 61) ^ (X >> 6);
}

} // namespace

void SHA512::initWithIV(const uint64_t IV[8]) {
  std::memcpy(InternalState.State, IV, sizeof(InternalState.State));
  InternalState.ByteCountLow = 0;
  InternalState.ByteCountHigh = 0;
  InternalState.BufferOffset = 0;
}

void SHA512::init() { initWithIV(SHA512IV); }

void SHA512::hashBlock(const uint8_t *Block) {
  uint64_t W[80];
  for (unsigned I = 0; I < 16; ++I)
    W[I] = support::endian::read64be(Block + I * 8);
  for (unsigned I = 16; I < 80; ++I)
    W[I] = smallSigma1(W[I - 2]) + W[I - 7] + smallSigma0(W[I - 15]) +
           W[I - 16];

  uint64_t A = InternalState.State[0];
  uint64_t B = InternalState.State[1];
  uint64_t C = InternalState.State[2];
  uint64_t D = InternalState.State[3];
  uint64_t E = InternalState.State[4];
  uint64_t F = InternalState.State[5];
  uint64_t G = InternalState.State[6];
  uint64_t H = InternalState.State[7];

  for (unsigned I = 0; I < 80; ++I) {
    uint64_t T1 = H + bigSigma1(E) + ch64(E, F, G) + K[I] + W[I];
    uint64_t T2 = bigSigma0(A) + maj64(A, B, C);
    H = G;
    G = F;
    F = E;
    E = D + T1;
    D = C;
    C = B;
    B = A;
    A = T1 + T2;
  }

  InternalState.State[0] += A;
  InternalState.State[1] += B;
  InternalState.State[2] += C;
  InternalState.State[3] += D;
  InternalState.State[4] += E;
  InternalState.State[5] += F;
  InternalState.State[6] += G;
  InternalState.State[7] += H;
}

void SHA512::update(ArrayRef<uint8_t> Data) {
  const uint8_t *Ptr = Data.data();
  size_t Remaining = Data.size();
  if (Remaining == 0)
    return;

  uint64_t OldLow = InternalState.ByteCountLow;
  InternalState.ByteCountLow += Remaining;
  if (InternalState.ByteCountLow < OldLow)
    ++InternalState.ByteCountHigh;

  if (InternalState.BufferOffset > 0) {
    size_t ToCopy = std::min<size_t>(
        BLOCK_LENGTH - InternalState.BufferOffset, Remaining);
    std::memcpy(InternalState.Buffer + InternalState.BufferOffset, Ptr, ToCopy);
    InternalState.BufferOffset += static_cast<uint8_t>(ToCopy);
    Ptr += ToCopy;
    Remaining -= ToCopy;
    if (InternalState.BufferOffset == BLOCK_LENGTH) {
      hashBlock(InternalState.Buffer);
      InternalState.BufferOffset = 0;
    }
  }

  while (Remaining >= BLOCK_LENGTH) {
    hashBlock(Ptr);
    Ptr += BLOCK_LENGTH;
    Remaining -= BLOCK_LENGTH;
  }

  if (Remaining > 0) {
    std::memcpy(InternalState.Buffer, Ptr, Remaining);
    InternalState.BufferOffset = static_cast<uint8_t>(Remaining);
  }
}

void SHA512::update(StringRef Str) {
  update(ArrayRef<uint8_t>(Str.bytes_begin(), Str.size()));
}

void SHA512::pad() {
  uint64_t BitsHigh =
      (InternalState.ByteCountHigh << 3) | (InternalState.ByteCountLow >> 61);
  uint64_t BitsLow = InternalState.ByteCountLow << 3;

  InternalState.Buffer[InternalState.BufferOffset++] = 0x80;
  if (InternalState.BufferOffset > BLOCK_LENGTH - 16) {
    std::memset(InternalState.Buffer + InternalState.BufferOffset, 0,
                BLOCK_LENGTH - InternalState.BufferOffset);
    hashBlock(InternalState.Buffer);
    InternalState.BufferOffset = 0;
  }
  std::memset(InternalState.Buffer + InternalState.BufferOffset, 0,
              (BLOCK_LENGTH - 16) - InternalState.BufferOffset);
  support::endian::write64be(InternalState.Buffer + BLOCK_LENGTH - 16,
                             BitsHigh);
  support::endian::write64be(InternalState.Buffer + BLOCK_LENGTH - 8, BitsLow);
  hashBlock(InternalState.Buffer);
  InternalState.BufferOffset = 0;
}

std::array<uint8_t, 64> SHA512::final() {
  pad();
  std::array<uint8_t, 64> Hash;
  for (unsigned I = 0; I < 8; ++I)
    support::endian::write64be(Hash.data() + I * 8, InternalState.State[I]);
  return Hash;
}

std::array<uint8_t, 64> SHA512::result() const {
  SHA512 Copy = *this;
  return Copy.final();
}

std::array<uint8_t, 64> SHA512::hash(ArrayRef<uint8_t> Data) {
  SHA512 Hasher;
  Hasher.update(Data);
  return Hasher.final();
}

void SHA384::init() { initWithIV(SHA384IV); }

std::array<uint8_t, 48> SHA384::final() {
  pad();
  std::array<uint8_t, 48> Hash;
  for (unsigned I = 0; I < 6; ++I)
    support::endian::write64be(Hash.data() + I * 8, InternalState.State[I]);
  return Hash;
}

std::array<uint8_t, 48> SHA384::result() const {
  SHA384 Copy = *this;
  return Copy.final();
}

std::array<uint8_t, 48> SHA384::hash(ArrayRef<uint8_t> Data) {
  SHA384 Hasher;
  Hasher.update(Data);
  return Hasher.final();
}

} // namespace llvm
