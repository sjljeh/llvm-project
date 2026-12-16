; RUN: split-file %s %t
; RUN: llc -mtriple=x86_64-pc-windows-msvc < %t/ehsc.ll | FileCheck %s --check-prefix=X64-EHSC
; RUN: llc -mtriple=x86_64-pc-windows-msvc < %t/eha.ll | FileCheck %s --check-prefix=X64-EHA
; RUN: llc -mtriple=i686-pc-windows-msvc < %t/ehsc.ll | FileCheck %s --check-prefix=X86-EHSC
; RUN: llc -mtriple=i686-pc-windows-msvc < %t/eha.ll | FileCheck %s --check-prefix=X86-EHA

;--- ehsc.ll
declare i32 @__CxxFrameHandler3(...)
declare void @may_throw()

; Verify funclet-free FH3 noexcept functions under /EHsc emit FuncInfo3 with
; EHFlags = 5 (0x1 | 0x4 isNoExcept), UnwindHelp initialized to -2 on Win64,
; and %fs:0 EH registration + __ehhandler$ thunk on x86-32.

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

; X86-EHSC-LABEL: _fh3_noexcept:
; X86-EHSC:       movl $-1,
; X86-EHSC:       movl $___ehhandler$fh3_noexcept,
; X86-EHSC:       movl %fs:0, {{%e[a-z]+}}
; X86-EHSC:       movl {{%e[a-z]+}}, %fs:0
; X86-EHSC:       calll _may_throw
; X86-EHSC:       L__ehtable$fh3_noexcept:
; X86-EHSC-NEXT:  .long 429065506 # MagicNumber
; X86-EHSC-NEXT:  .long 0 # MaxState
; X86-EHSC-NEXT:  .long 0 # UnwindMap
; X86-EHSC-NEXT:  .long 0 # NumTryBlocks
; X86-EHSC-NEXT:  .long 0 # TryBlockMap
; X86-EHSC-NEXT:  .long 0 # IPMapEntries
; X86-EHSC-NEXT:  .long 0 # IPToStateXData
; X86-EHSC-NEXT:  .long 0 # ESTypeList
; X86-EHSC-NEXT:  .long 5 # EHFlags
; X86-EHSC:       ___ehhandler$fh3_noexcept:
; X86-EHSC:       movl $L__ehtable$fh3_noexcept, %eax
; X86-EHSC-NEXT:  jmp ___CxxFrameHandler3

define void @fh3_noexcept() nounwind "msvc-cxx-eh-noexcept" personality ptr @__CxxFrameHandler3 {
entry:
  call void @may_throw()
  ret void
}

;--- eha.ll
declare i32 @__CxxFrameHandler3(...)
declare void @may_throw()

; Under /EHa (eh-asynch), EHFlags = 4 (isNoExcept only, without synchronous bit 1).

; X64-EHA-LABEL: fh3_noexcept_eha:
; X64-EHA:       .Lfunc_begin0:
; X64-EHA:       .seh_handler __CxxFrameHandler3, @unwind, @except
; X64-EHA:       movq $-2, 32(%rsp)
; X64-EHA:       $cppxdata$fh3_noexcept_eha:
; X64-EHA:       .long 32 # UnwindHelp
; X64-EHA-NEXT:  .long 0 # ESTypeList
; X64-EHA-NEXT:  .long 4 # EHFlags
; X64-EHA-NEXT:  $ip2state$fh3_noexcept_eha:
; X64-EHA-NEXT:  .long .Lfunc_begin0@IMGREL # IP
; X64-EHA-NEXT:  .long -1 # ToState

; X86-EHA-LABEL: _fh3_noexcept_eha:
; X86-EHA:       movl $-1,
; X86-EHA:       movl $___ehhandler$fh3_noexcept_eha,
; X86-EHA:       movl %fs:0, {{%e[a-z]+}}
; X86-EHA:       movl {{%e[a-z]+}}, %fs:0
; X86-EHA:       calll _may_throw
; X86-EHA:       L__ehtable$fh3_noexcept_eha:
; X86-EHA-NEXT:  .long 429065506 # MagicNumber
; X86-EHA-NEXT:  .long 0 # MaxState
; X86-EHA-NEXT:  .long 0 # UnwindMap
; X86-EHA-NEXT:  .long 0 # NumTryBlocks
; X86-EHA-NEXT:  .long 0 # TryBlockMap
; X86-EHA-NEXT:  .long 0 # IPMapEntries
; X86-EHA-NEXT:  .long 0 # IPToStateXData
; X86-EHA-NEXT:  .long 0 # ESTypeList
; X86-EHA-NEXT:  .long 4 # EHFlags
; X86-EHA:       ___ehhandler$fh3_noexcept_eha:
; X86-EHA:       movl $L__ehtable$fh3_noexcept_eha, %eax
; X86-EHA-NEXT:  jmp ___CxxFrameHandler3

define void @fh3_noexcept_eha() nounwind "msvc-cxx-eh-noexcept" personality ptr @__CxxFrameHandler3 {
entry:
  call void @may_throw()
  ret void
}

!llvm.module.flags = !{!0}
!0 = !{i32 2, !"eh-asynch", i32 1}
