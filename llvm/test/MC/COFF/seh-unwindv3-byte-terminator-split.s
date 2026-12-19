// RUN: llvm-mc -triple=x86_64-pc-windows-msvc -filetype=obj %s -o %t.obj
// RUN: llvm-readobj --unwind %t.obj | FileCheck %s

// X86WinCOFFStreamer only clears PendingV3EpilogAfterTerm
// in emitInstruction/CFI hooks, not `.byte`/`.space`. When an epilog terminator
// is emitted via `.byte 0xc3` followed by `.space 40000`, PendingV3EpilogAfterTerm
// stays stale until the distant `nop`, causing AfterTerminator - Start > 32 KiB
// and splitting `.byte 0xc3` out of the epilogue's .pdata fragment (EndAddress
// becomes +0x8 instead of covering `.byte 0xc3` at +0x8..+0x9).

// CHECK: RuntimeFunction {
// CHECK:   StartAddress: byte_term_epilog (0x0)
// CHECK:   EndAddress: byte_term_epilog +0x9 (0x4)
// CHECK: }

.text
.globl byte_term_epilog
.seh_proc byte_term_epilog
.seh_unwindversion 3
byte_term_epilog:
  subq $40, %rsp
  .seh_stackalloc 40
  .seh_endprologue
  .seh_startepilogue
  .seh_stackalloc 40
  addq $40, %rsp
  .seh_endepilogue
  .byte 0xc3
  .space 40000, 0x90
  nop
  ret
.seh_endproc
