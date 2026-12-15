//===- llvm/unittest/DebugInfo/CodeView/SymbolRecordMappingTest.cpp -------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "llvm/DebugInfo/CodeView/SymbolRecordMapping.h"
#include "llvm/DebugInfo/CodeView/CodeView.h"
#include "gtest/gtest.h"

using namespace llvm;
using namespace llvm::codeview;

TEST(SymbolRecordMappingTest, ARMNTFramePtrReg) {
  EXPECT_EQ(decodeFramePtrReg(EncodedFramePtrReg::None, CPUType::ARMNT),
            RegisterId::ARM_NOREG);
  EXPECT_EQ(decodeFramePtrReg(EncodedFramePtrReg::StackPtr, CPUType::ARMNT),
            RegisterId::ARM_SP);
  EXPECT_EQ(decodeFramePtrReg(EncodedFramePtrReg::FramePtr, CPUType::ARMNT),
            RegisterId::ARM_R7);
  EXPECT_EQ(decodeFramePtrReg(EncodedFramePtrReg::BasePtr, CPUType::ARMNT),
            RegisterId::ARM_R11);

  EXPECT_EQ(encodeFramePtrReg(RegisterId::ARM_NOREG, CPUType::ARMNT),
            EncodedFramePtrReg::None);
  EXPECT_EQ(encodeFramePtrReg(RegisterId::ARM_SP, CPUType::ARMNT),
            EncodedFramePtrReg::StackPtr);
  EXPECT_EQ(encodeFramePtrReg(RegisterId::ARM_R7, CPUType::ARMNT),
            EncodedFramePtrReg::FramePtr);
  EXPECT_EQ(encodeFramePtrReg(RegisterId::ARM_R11, CPUType::ARMNT),
            EncodedFramePtrReg::BasePtr);
  EXPECT_EQ(encodeFramePtrReg(RegisterId::ARM_R0, CPUType::ARMNT),
            EncodedFramePtrReg::None);
}

TEST(SymbolRecordMappingTest, ARM64FramePtrReg) {
  for (CPUType CPU : {CPUType::ARM64, CPUType::ARM64EC, CPUType::ARM64X}) {
    EXPECT_EQ(decodeFramePtrReg(EncodedFramePtrReg::None, CPU),
              RegisterId::ARM64_NOREG);
    EXPECT_EQ(decodeFramePtrReg(EncodedFramePtrReg::StackPtr, CPU),
              RegisterId::ARM64_SP);
    EXPECT_EQ(decodeFramePtrReg(EncodedFramePtrReg::FramePtr, CPU),
              RegisterId::ARM64_FP);
    EXPECT_EQ(decodeFramePtrReg(EncodedFramePtrReg::BasePtr, CPU),
              RegisterId::ARM64_X27);

    EXPECT_EQ(encodeFramePtrReg(RegisterId::ARM64_NOREG, CPU),
              EncodedFramePtrReg::None);
    EXPECT_EQ(encodeFramePtrReg(RegisterId::ARM64_SP, CPU),
              EncodedFramePtrReg::StackPtr);
    EXPECT_EQ(encodeFramePtrReg(RegisterId::ARM64_FP, CPU),
              EncodedFramePtrReg::FramePtr);
    EXPECT_EQ(encodeFramePtrReg(RegisterId::ARM64_X27, CPU),
              EncodedFramePtrReg::BasePtr);
    EXPECT_EQ(encodeFramePtrReg(RegisterId::ARM64_X0, CPU),
              EncodedFramePtrReg::None);
  }
}
