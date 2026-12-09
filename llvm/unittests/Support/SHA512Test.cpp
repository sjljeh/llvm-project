//===- llvm/unittests/Support/SHA512Test.cpp - SHA-384/SHA-512 tests ------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "llvm/Support/SHA512.h"
#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringExtras.h"
#include "gtest/gtest.h"

using namespace llvm;

namespace {

using KV = std::pair<const char *, const char *>;

TEST(SHA512Test, SHA512Vectors) {
  static constexpr std::array<KV, 4> Vectors = {
      KV{"",
         "cf83e1357eefb8bdf1542850d66d8007d620e4050b5715dc83f4a921d36ce9ce"
         "47d0d13c5d85f2b0ff8318d2877eec2f63b931bd47417a81a538327af927da3e"},
      KV{"a",
         "1f40fc92da241694750979ee6cf582f2d5d7d28e18335de05abc54d0560e0f53"
         "02860c652bf08d560252aa5e74210546f369fbbbce8c12cfc7957b2652fe9a75"},
      KV{"abc",
         "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
         "2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f"},
      KV{"abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmno"
         "ijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu",
         "8e959b75dae313da8cf4f72814fc143f8f7779c6eb9f7fa17299aeadb6889018"
         "501d289e4900f7e4331b99dec4b5433ac7d329eeb6dd26545e96e55b874be909"},
  };

  for (const auto &[Input, Expected] : Vectors) {
    auto Digest = SHA512::hash(arrayRefFromStringRef(Input));
    EXPECT_EQ(toHex(Digest, /*LowerCase=*/true), Expected);
  }

  // Test streaming update, intermediate result(), and 1,000,000 'a's.
  SHA512 Hasher;
  Hasher.update("ab");
  auto Mid = Hasher.result();
  Hasher.update("c");
  EXPECT_EQ(
      toHex(Hasher.final(), /*LowerCase=*/true),
      "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
      "2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f");
  EXPECT_EQ(toHex(Mid, /*LowerCase=*/true),
            toHex(SHA512::hash(arrayRefFromStringRef("ab")), /*LowerCase=*/true));

  Hasher.init();
  std::string Chunk(1000, 'a');
  for (int I = 0; I < 1000; ++I)
    Hasher.update(Chunk);
  EXPECT_EQ(
      toHex(Hasher.final(), /*LowerCase=*/true),
      "e718483d0ce769644e2e42c7bc15b4638e1f98b13b2044285632a803afa973eb"
      "de0ff244877ea60a4cb0432ce577c31beb009c5c2c49aa2e4eadb217ad8cc09b");
}

TEST(SHA512Test, SHA384Vectors) {
  static constexpr std::array<KV, 4> Vectors = {
      KV{"",
         "38b060a751ac96384cd9327eb1b1e36a21fdb71114be0743"
         "4c0cc7bf63f6e1da274edebfe76f65fbd51ad2f14898b95b"},
      KV{"a",
         "54a59b9f22b0b80880d8427e548b7c23abd873486e1f035d"
         "ce9cd697e85175033caa88e6d57bc35efae0b5afd3145f31"},
      KV{"abc",
         "cb00753f45a35e8bb5a03d699ac65007272c32ab0eded163"
         "1a8b605a43ff5bed8086072ba1e7cc2358baeca134c825a7"},
      KV{"abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmno"
         "ijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu",
         "09330c33f71147e83d192fc782cd1b4753111b173b3b05d2"
         "2fa08086e3b0f712fcc7c71a557e2db966c3e9fa91746039"},
  };

  for (const auto &[Input, Expected] : Vectors) {
    auto Digest = SHA384::hash(arrayRefFromStringRef(Input));
    EXPECT_EQ(toHex(Digest, /*LowerCase=*/true), Expected);
  }

  SHA384 Hasher;
  Hasher.update("ab");
  auto Mid = Hasher.result();
  Hasher.update("c");
  EXPECT_EQ(toHex(Hasher.final(), /*LowerCase=*/true),
            "cb00753f45a35e8bb5a03d699ac65007272c32ab0eded163"
            "1a8b605a43ff5bed8086072ba1e7cc2358baeca134c825a7");
  EXPECT_EQ(toHex(Mid, /*LowerCase=*/true),
            toHex(SHA384::hash(arrayRefFromStringRef("ab")), /*LowerCase=*/true));

  Hasher.init();
  std::string Chunk(1000, 'a');
  for (int I = 0; I < 1000; ++I)
    Hasher.update(Chunk);
  EXPECT_EQ(toHex(Hasher.final(), /*LowerCase=*/true),
            "9d0e1809716474cb086e834e310a4a1ced149e9c00f24852"
            "7972cec5704c2a5b07b8b3dc38ecc4ebae97ddd87f3d8985");
}

} // namespace
