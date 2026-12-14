; REQUIRES: x86-registered-target
; RUN: split-file %s %t
; RUN: llc -mtriple=aarch64-pc-windows-msvc < %t/ehsc.ll | FileCheck %s --check-prefix=ARM64-EHSC
; RUN: llc -mtriple=x86_64-pc-windows-msvc < %t/ehsc.ll | FileCheck %s --check-prefix=X64-EHSC
; RUN: llc -mtriple=aarch64-pc-windows-msvc < %t/eha.ll | FileCheck %s --check-prefix=ARM64-EHA

;--- ehsc.ll
declare i32 @__CxxFrameHandler3(...)
declare void @may_throw()

; Verify FuncInfo3 sets EHFlags = 5 (0x1 | 0x4 isNoExcept), allocates and
; initializes UnwindHelp (-2), and emits a valid $ip2state$ entry using
; .Lfunc_begin0 for a noexcept function using __CxxFrameHandler3 with zero
; funclets.

; ARM64-EHSC-LABEL: fh3_noexcept:
; ARM64-EHSC:       .Lfunc_begin0:
; ARM64-EHSC:       .seh_handler __CxxFrameHandler3, @unwind, @except
; ARM64-EHSC:       mov x0, #-2
; ARM64-EHSC-NEXT:  stur x0, [sp, #16]
; ARM64-EHSC:       .seh_handlerdata
; ARM64-EHSC-NEXT:  .word $cppxdata$fh3_noexcept@IMGREL
; ARM64-EHSC:       $cppxdata$fh3_noexcept:
; ARM64-EHSC-NEXT:  .word 429065506 // MagicNumber
; ARM64-EHSC-NEXT:  .word 0 // MaxState
; ARM64-EHSC-NEXT:  .word 0 // UnwindMap
; ARM64-EHSC-NEXT:  .word 0 // NumTryBlocks
; ARM64-EHSC-NEXT:  .word 0 // TryBlockMap
; ARM64-EHSC-NEXT:  .word 1 // IPMapEntries
; ARM64-EHSC-NEXT:  .word $ip2state$fh3_noexcept@IMGREL // IPToStateXData
; ARM64-EHSC-NEXT:  .word -16 // UnwindHelp
; ARM64-EHSC-NEXT:  .word 0 // ESTypeList
; ARM64-EHSC-NEXT:  .word 5 // EHFlags
; ARM64-EHSC-NEXT:  $ip2state$fh3_noexcept:
; ARM64-EHSC-NEXT:  .word .Lfunc_begin0@IMGREL // IP
; ARM64-EHSC-NEXT:  .word -1 // ToState

; X64-EHSC-LABEL: fh3_noexcept:
; X64-EHSC:       .Lfunc_begin0:
; X64-EHSC:       .seh_handler __CxxFrameHandler3, @unwind, @except
; X64-EHSC:       movq $-2, 32(%rsp)
; X64-EHSC:       .seh_handlerdata
; X64-EHSC-NEXT:  .long $cppxdata$fh3_noexcept@IMGREL
; X64-EHSC:       $cppxdata$fh3_noexcept:
; X64-EHSC-NEXT:  .long 429065506 # MagicNumber
; X64-EHSC-NEXT:  .long 0 # MaxState
; X64-EHSC-NEXT:  .long 0 # UnwindMap
; X64-EHSC-NEXT:  .long 0 # NumTryBlocks
; X64-EHSC-NEXT:  .long 0 # TryBlockMap
; X64-EHSC-NEXT:  .long 1 # IPMapEntries
; X64-EHSC-NEXT:  .long $ip2state$fh3_noexcept@IMGREL # IPToStateXData
; X64-EHSC-NEXT:  .long 32 # UnwindHelp
; X64-EHSC-NEXT:  .long 0 # ESTypeList
; X64-EHSC-NEXT:  .long 5 # EHFlags
; X64-EHSC-NEXT:  $ip2state$fh3_noexcept:
; X64-EHSC-NEXT:  .long .Lfunc_begin0@IMGREL # IP
; X64-EHSC-NEXT:  .long -1 # ToState

define void @fh3_noexcept() nounwind "msvc-cxx-eh4-noexcept" personality ptr @__CxxFrameHandler3 {
entry:
  call void @may_throw()
  ret void
}

;--- eha.ll
declare i32 @__CxxFrameHandler3(...)
declare void @may_throw()

; Under /EHa (eh-asynch), EHFlags = 4 (isNoExcept only, without synchronous bit 1).
; ARM64-EHA-LABEL: $cppxdata$fh3_noexcept_eha:
; ARM64-EHA:       .word -16 // UnwindHelp
; ARM64-EHA-NEXT:  .word 0 // ESTypeList
; ARM64-EHA-NEXT:  .word 4 // EHFlags
; ARM64-EHA-NEXT:  $ip2state$fh3_noexcept_eha:
; ARM64-EHA-NEXT:  .word .Lfunc_begin0@IMGREL // IP
; ARM64-EHA-NEXT:  .word -1 // ToState
define void @fh3_noexcept_eha() nounwind "msvc-cxx-eh4-noexcept" personality ptr @__CxxFrameHandler3 {
entry:
  call void @may_throw()
  ret void
}

!llvm.module.flags = !{!0}
!0 = !{i32 2, !"eh-asynch", i32 1}
