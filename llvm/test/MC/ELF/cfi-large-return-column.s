// REQUIRES: x86-registered-target
// RUN: llvm-mc -triple=x86_64-unknown-linux-gnu -dwarf-version=2 -filetype=obj %s -o %t
// RUN: llvm-dwarfdump --debug-frame --eh-frame %t | FileCheck %s --implicit-check-not=WARNING

// A return-address register above 255 needs the ULEB128 field in CIE v3,
// including .eh_frame and DWARF v2 .debug_frame. Ordinary registers should
// continue to use CIE v1. IA-64's b0 has DWARF register number 320.
.cfi_sections .eh_frame, .debug_frame
.text
normal:
.cfi_startproc
.cfi_return_column 16
nop
.cfi_endproc

large:
.cfi_startproc
.cfi_return_column 320
nop
.cfi_endproc

// CHECK: .debug_frame contents:
// CHECK: CIE
// CHECK: Version: 1
// CHECK: Return address column: 16
// CHECK: CIE
// CHECK: Version: 3
// CHECK: Return address column: 320
// CHECK: .eh_frame contents:
// CHECK: CIE
// CHECK: Version: 1
// CHECK: Return address column: 16
// CHECK: CIE
// CHECK: Version: 3
// CHECK: Return address column: 320
