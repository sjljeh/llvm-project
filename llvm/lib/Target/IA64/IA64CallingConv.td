//===-- IA64CallingConv.td - IA-64 Calling Conventions -----*- tablegen -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Intel Itanium Software Conventions and Runtime Architecture (SCRA) calling
// conventions shared across Windows IA-64 (PE/COFF) and Linux IA-64 (ELF64):
//   - 8 parameter slots (R32..R39 incoming / OUT0..OUT7 outgoing)
//   - 8 FP argument registers (F8..F15) consuming parameter slots in order
//   - Stack overflow arguments starting above the 16-byte caller scratch area
//     ([sp + 16]), 8-byte aligned (16-byte aligned for i128 / f80)
//   - Return values in R8..R11 (up to 32 bytes) or F8..F15 (up to 8-elem HFA)
//   - Input-only hidden sret pointer in R8 (does not consume parameter slots)
//
//===----------------------------------------------------------------------===//

//===----------------------------------------------------------------------===//
// IA-64 Argument Calling Convention
//===----------------------------------------------------------------------===//

def CC_IA64 : CallingConv<[
  // Hidden sret pointer arrives in R8 (input-only) without consuming any of
  // the 8 stacked parameter slots (R32..R39), unless marked `inreg` (Windows
  // C++ instance methods and non-POD returns pass sret in a stacked parameter
  // slot and return it in R8).
  CCIfSRet<CCIf<"!ArgFlags.isInReg()", CCIfType<[i64], CCAssignToReg<[R8]>>>>,

  // By-value non-HFA aggregates occupy consecutive 8-byte parameter slots in
  // R32..R39 and straddle onto [entry_sp + 16] beyond slot 7 (with even-slot /
  // 16-byte stack alignment when OrigAlign >= 16).
  CCIfByVal<CCCustom<"CC_IA64_ByVal">>,

  // Promote sub-64-bit integer arguments to 64 bits.
  CCIfType<[i1, i8, i16, i32], CCPromoteToType<i64>>,

  // 64-bit packed integer SIMD vectors pass in a single GR parameter slot.
  CCIfType<[v8i8, v4i16, v2i32], CCBitConvertToType<i64>>,

  // 16-byte aligned integer / split i128 arguments must start on an even
  // parameter slot (R32, R34, R36, R38) or a 16-byte aligned stack slot.
  CCIfType<[i64], CCCustom<"CC_IA64_AlignEvenSlot">>,

  // Floating-point scalar and HFA arguments consume parameter slots from
  // R32..R39 (1 slot for f32/f64, 2 aligned slots for f80). Fixed FP args
  // within slots 0..7 are passed sequentially in F8..F15; variadic FP args
  // within slots 0..7 are passed in the integer slot R32..R39 (MVT::i64 BCvt).
  CCIfType<[f32, f64, f80], CCCustom<"CC_IA64_AssignFP">>,

  // Integer / pointer / generic arguments in the first 8 slots.
  CCIfType<[i64], CCAssignToReg<[R32, R33, R34, R35, R36, R37, R38, R39]>>,

  // Stack overflow arguments (offset 0 here maps to [entry_sp + 16], above the
  // mandatory 16-byte caller scratch area).
  CCIfType<[f80], CCAssignToStack<16, 16>>,
  CCIfType<[i64, f32, f64], CCAssignToStack<8, 8>>
]>;

//===----------------------------------------------------------------------===//
// IA-64 Return Value Calling Convention
//===----------------------------------------------------------------------===//

def RetCC_IA64 : CallingConv<[
  // Promote sub-64-bit integer returns to 64 bits.
  CCIfType<[i1, i8, i16, i32], CCPromoteToType<i64>>,

  // 64-bit packed integer SIMD vectors return in R8..R11.
  CCIfType<[v8i8, v4i16, v2i32], CCBitConvertToType<i64>>,

  // Integer and non-HFA aggregate returns up to 32 bytes in R8..R11.
  CCIfType<[i64], CCAssignToReg<[R8, R9, R10, R11]>>,

  // Scalar FP and up to 8-element HFA returns in F8..F15.
  CCIfType<[f32, f64, f80], CCAssignToReg<[F8, F9, F10, F11, F12, F13, F14, F15]>>
]>;

//===----------------------------------------------------------------------===//
// Callee-Saved Register Lists and Call-Preserved Register Masks
//===----------------------------------------------------------------------===//

// Static callee-saved registers spilled/restored by PEI when modified.
// Stacked registers R32..R119 are hardware-preserved by RSE (never spilled in
// CSR_IA64), R1 (gp) is explicitly saved/restored in a stacked local, and
// preserved predicates P1..P5, P16..P63 are bulk-saved in a stacked local via
// `mov loc_pr = pr` / `mov pr = loc_pr, 0x1003e` (zero stack frame cost).
def CSR_IA64 : CalleeSavedRegs<
    (add R4, R5, R6, R7,
         F2, F3, F4, F5,
         (sequence "F%u", 16, 31),
         B1, B2, B3, B4, B5,
         (sequence "P%u", 1, 5),
         (sequence "P%u", 16, 63))>;

// Call-preserved mask for normal IA-64 calls: includes static callee-saved
// registers (including preserved predicates p1..p5, p16..p63) PLUS stacked
// locals R32..R119 (R32..R112 allocatable locals + up to 7 Save*Reg slots,
// automatically preserved by hardware RSE across br.call/brl.call) AND
// ABI-preserved system/application registers (sp, tp, ar.unat, ar.fpsr, ar.lc).
def CSR_IA64_CallPreserved : CalleeSavedRegs<
    (add CSR_IA64,
         R12, R13,
         (sequence "R%u", 32, 119),
         AR36, AR40, AR65)>;

// Empty preserved mask for noreturn / unwound frames.
def CSR_IA64_NoRegs : CalleeSavedRegs<(add)>;
