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
