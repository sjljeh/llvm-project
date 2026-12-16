// RUN: llvm-mc -triple=aarch64-windows-msvc -filetype=obj %s -o %t.obj
// RUN: llvm-readobj --hex-dump=.xdata %t.obj | FileCheck %s

// Verify that non-FT_Data fragments (.zero, .p2align, .uleb128) inside
// .seh_handlerdata are preserved when replicated across >1MB AArch64 segments.
.text
.globl func_hd_frags
.seh_proc func_hd_frags
func_hd_frags:
  stp x29, x30, [sp, #-16]!
  .seh_save_fplr_x 16
  .seh_endprologue
.L1:
  .space 1048580, 0
.L2:
  .seh_startepilogue
  ldp x29, x30, [sp], #16
  .seh_save_fplr_x 16
  .seh_endepilogue
  ret
  .seh_handler __C_specific_handler, @except
  .seh_handlerdata
  .long 0xAAAAAAAA
  .zero 16
  .uleb128 .L2 - .L1
  .p2align 2
  .long 0xBBBBBBBB
  .seh_endproc

// Both segment 0 and segment 1 must contain 0xAAAAAAAA, 16 zero bytes,
// uleb128(1048580 = 0x100004 => 84 80 40), alignment padding (00), and 0xBBBBBBBB.
// CHECK:      aaaaaaaa
// CHECK-NEXT: 00000000 00000000 00000000 00000000
// CHECK-NEXT: 84804000 bbbbbbbb
// CHECK-NEXT: 00000000 aaaaaaaa 00000000 00000000
// CHECK-NEXT: 00000000 00000000 84804000 bbbbbbbb
