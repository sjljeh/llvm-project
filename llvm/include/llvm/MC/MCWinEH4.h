//===- llvm/MC/MCWinEH4.h - Win64 C++ EH4 encoding utilities ----*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Compact unsigned integer encoding used by Microsoft C++ EH4
// (__CxxFrameHandler4) metadata tables.
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_MC_MCWINEH4_H
#define LLVM_MC_MCWINEH4_H

#include <cassert>
#include <cstdint>

namespace llvm {

/// Encode \p Value into Microsoft C++ EH4's 1-to-5-byte unsigned format.
///
/// The low tag bits select the encoded byte length:
///   - xxx0:      1 byte,  7-bit payload (0 .. 2^7 - 1)
///   - xx01:      2 bytes, 14-bit payload (0 .. 2^14 - 1)
///   - x011:      3 bytes, 21-bit payload (0 .. 2^21 - 1)
///   - 0111:      4 bytes, 28-bit payload (0 .. 2^28 - 1)
///   - 0000_1111: 5 bytes, 32-bit little-endian payload in bytes 1..4
///
/// \p MinSize (in [1, 5]) enforces a minimum encoded width so relaxation can
/// keep fragment sizes monotonically non-decreasing (preventing oscillation).
inline unsigned encodeWinEH4Unsigned(uint32_t Value, uint8_t *Buffer,
                                     unsigned MinSize = 1) {
  assert(MinSize >= 1 && MinSize <= 5 && "invalid WinEH4 minimum width");
  if (MinSize <= 1 && Value < (1U << 7)) {
    Buffer[0] = static_cast<uint8_t>(Value << 1);
    return 1;
  }
  if (MinSize <= 2 && Value < (1U << 14)) {
    uint32_t Enc = (Value << 2) | 0x01U;
    Buffer[0] = static_cast<uint8_t>(Enc & 0xFFU);
    Buffer[1] = static_cast<uint8_t>((Enc >> 8) & 0xFFU);
    return 2;
  }
  if (MinSize <= 3 && Value < (1U << 21)) {
    uint32_t Enc = (Value << 3) | 0x03U;
    Buffer[0] = static_cast<uint8_t>(Enc & 0xFFU);
    Buffer[1] = static_cast<uint8_t>((Enc >> 8) & 0xFFU);
    Buffer[2] = static_cast<uint8_t>((Enc >> 16) & 0xFFU);
    return 3;
  }
  if (MinSize <= 4 && Value < (1U << 28)) {
    uint32_t Enc = (Value << 4) | 0x07U;
    Buffer[0] = static_cast<uint8_t>(Enc & 0xFFU);
    Buffer[1] = static_cast<uint8_t>((Enc >> 8) & 0xFFU);
    Buffer[2] = static_cast<uint8_t>((Enc >> 16) & 0xFFU);
    Buffer[3] = static_cast<uint8_t>((Enc >> 24) & 0xFFU);
    return 4;
  }
  Buffer[0] = 0x0FU;
  Buffer[1] = static_cast<uint8_t>(Value & 0xFFU);
  Buffer[2] = static_cast<uint8_t>((Value >> 8) & 0xFFU);
  Buffer[3] = static_cast<uint8_t>((Value >> 16) & 0xFFU);
  Buffer[4] = static_cast<uint8_t>((Value >> 24) & 0xFFU);
  return 5;
}

} // namespace llvm

#endif // LLVM_MC_MCWINEH4_H
