; REQUIRES: aarch64-registered-target, arm-registered-target
; RUN: llc -mtriple=x86_64-pc-windows-msvc < %s | FileCheck %s --check-prefix=X64
; RUN: sed -e 's/__C_specific_handler/_except_handler3/' %s | \
; RUN:   llc -mtriple=i686-pc-windows-msvc | FileCheck %s --check-prefix=X86
; RUN: llc -mtriple=aarch64-pc-windows-msvc < %s | \
; RUN:   FileCheck %s --check-prefix=ARM64
; RUN: llc -mtriple=arm64ec-pc-windows-msvc < %s | \
; RUN:   FileCheck %s --check-prefix=ARM64EC
; RUN: llc -mtriple=thumbv7-pc-windows-msvc < %s | \
; RUN:   FileCheck %s --check-prefix=ARM

declare void @may_throw()
declare void @set_bailout()
declare i32 @__C_specific_handler(...)
declare void @llvm.seh.localunwind()

define internal i32 @local_unwind_filter(ptr %0, ptr %1) nounwind {
entry:
  ret i32 0
}

define void @local_unwind() personality ptr @__C_specific_handler {
entry:
  invoke void @may_throw()
          to label %return unwind label %cleanup

return:
  ret void

cleanup:
  %cleanup.pad = cleanuppad within none []
  invoke void @set_bailout() [ "funclet"(token %cleanup.pad) ]
          to label %transfer unwind label %catch.dispatch

transfer:
  invoke void @llvm.seh.localunwind()
          to label %unreachable unwind label %catch.dispatch

unreachable:
  unreachable

catch.dispatch:
  %catch.switch = catchswitch within none [label %local.unwind] unwind to caller

local.unwind:
  %catch.pad = catchpad within %catch.switch [ptr @local_unwind_filter]
  catchret from %catch.pad to label %resume

resume:
  ret void
}

; X64-LABEL: local_unwind_filter:
; X64:       xorl %eax, %eax
; X64-NEXT:  retq

; X64-LABEL: local_unwind:
; X64: [[DESTINATION:\.Ltmp[0-9]+]]:{{.*}}# Block address taken
; X64: .Llsda_begin{{[0-9]+}}:
; X64-NEXT: .long
; X64-NEXT: .long
; X64-NEXT: .long "?dtor$
; X64: # Null
; X64-NEXT: .Llsda_end{{[0-9]+}}:
; X64: .seh_proc "?dtor$
; X64: leaq {{.*}}, %rcx
; X64-NEXT: leaq [[DESTINATION]](%rip), %rdx
; X64-NEXT: callq _local_unwind

; X86-LABEL: _local_unwind:
; X86: movl %esp, [[SAVED_SP:-[0-9]+]](%ebp)
; X86: [[LOCAL_UNWIND:LBB[0-9]+_[0-9]+]]:{{.*}}# %local.unwind
; X86: movl -24(%ebp), %esp
; X86-NEXT: addl $12, %ebp
; X86: .def "?dtor$
; X86: leal {{.*}}(%ebp), [[REG:%e[a-z]+]]
; X86: movl [[REG]], %fs:0
; X86-NEXT: addl $-12, %ebp
; X86-NEXT: jmp [[LOCAL_UNWIND]]
; X86: L__ehtable$local_unwind:
; X86-NEXT: .long -1
; X86-NEXT: .long 0
; X86-NEXT: .long "?dtor$

; ARM64-LABEL: local_unwind_filter:
; ARM64:       mov w0, wzr
; ARM64-NEXT:  ret

; ARM64-LABEL: local_unwind:
; ARM64: .Llsda_begin{{[0-9]+}}:
; ARM64: .word "?dtor$
; ARM64-NEXT: .word 0
; ARM64-NEXT: .Llsda_end{{[0-9]+}}:
; ARM64: .seh_proc "?dtor$
; ARM64: mov x29, x1
; ARM64: adrp x1,
; ARM64-NEXT: add x1, x1,
; ARM64-NEXT: add x0, x29, #32
; ARM64-NEXT: bl _local_unwind

; ARM64EC-LABEL: "#local_unwind":
; ARM64EC: .seh_proc "?dtor$
; ARM64EC: mov x29, x1
; ARM64EC: adrp x1,
; ARM64EC-NEXT: add x1, x1,
; ARM64EC-NEXT: add x0, x29, #32
; ARM64EC-NEXT: bl "#_local_unwind"

; ARM-LABEL: local_unwind_filter:
; ARM:       movs r0, #0
; ARM-NEXT:  bx lr

; ARM-LABEL: local_unwind:
; ARM: .seh_proc "?dtor$
; ARM: ldr r1,
; ARM: add{{(.w)?}} r0, r6, #{{[0-9]+}}
; ARM-NEXT: bl __jump_unwind

define void @nested_local_unwind() personality ptr @__C_specific_handler {
entry:
  invoke void @may_throw()
          to label %done unwind label %inner.cleanup

inner.cleanup:
  %inner.cp = cleanuppad within none []
  invoke void @set_bailout() [ "funclet"(token %inner.cp) ]
          to label %transfer unwind label %local.dispatch

transfer:
  invoke void @llvm.seh.localunwind()
          to label %unreach unwind label %local.dispatch

unreach:
  unreachable

local.dispatch:
  %cs = catchswitch within none [label %local.unwind] unwind label %outer.cleanup

local.unwind:
  %cp = catchpad within %cs [ptr @local_unwind_filter]
  catchret from %cp to label %resume

resume:
  ret void

outer.cleanup:
  %outer.cp = cleanuppad within none []
  call void @set_bailout() [ "funclet"(token %outer.cp) ]
  cleanupret from %outer.cp unwind to caller

done:
  ret void
}

; ARM64-LABEL: nested_local_unwind:
; ARM64:       .seh_handlerdata
; ARM64:       .word local_unwind_filter@IMGREL

; ARM-LABEL: nested_local_unwind:
; ARM:       .seh_handlerdata
; ARM:       .long local_unwind_filter(imgrel)

declare void @touch(ptr)

; Verify dynamic alloca and over-aligned frames pass parent SP_entry
; (EstablisherFrame) to _local_unwind / #_local_unwind / __jump_unwind.
define void @local_unwind_alloca(i32 %n) personality ptr @__C_specific_handler {
entry:
  %buf = alloca i8, i32 %n, align 8
  call void @touch(ptr %buf)
  invoke void @may_throw()
          to label %return unwind label %cleanup

return:
  ret void

cleanup:
  %cp = cleanuppad within none []
  invoke void @set_bailout() [ "funclet"(token %cp) ]
          to label %transfer unwind label %catch.dispatch

transfer:
  invoke void @llvm.seh.localunwind()
          to label %unreachable unwind label %catch.dispatch

unreachable:
  unreachable

catch.dispatch:
  %cs = catchswitch within none [label %local.unwind] unwind to caller

local.unwind:
  %cat = catchpad within %cs [ptr @local_unwind_filter]
  catchret from %cat to label %resume

resume:
  ret void
}

; ARM64-LABEL: local_unwind_alloca:
; ARM64:       .seh_proc "?dtor$
; ARM64:       mov x29, x1
; ARM64:       add x0, x29, #{{[0-9]+}}
; ARM64-NEXT:  bl _local_unwind

; ARM64EC-LABEL: "#local_unwind_alloca":
; ARM64EC:       .seh_proc "?dtor$
; ARM64EC:       mov x29, x1
; ARM64EC:       add x0, x29, #{{[0-9]+}}
; ARM64EC-NEXT:  bl "#_local_unwind"

; ARM-LABEL: local_unwind_alloca:
; ARM:       .seh_proc "?dtor$
; ARM:       .seh_endprologue
; ARM-NOT:   r11
; ARM:       add{{(.w)?}} r0, r6, #{{[0-9]+}}
; ARM-NEXT:  bl __jump_unwind

define void @local_unwind_realign() personality ptr @__C_specific_handler {
entry:
  %buf = alloca [64 x i8], align 64
  call void @touch(ptr %buf)
  invoke void @may_throw()
          to label %return unwind label %cleanup

return:
  ret void

cleanup:
  %cp = cleanuppad within none []
  invoke void @set_bailout() [ "funclet"(token %cp) ]
          to label %transfer unwind label %catch.dispatch

transfer:
  invoke void @llvm.seh.localunwind()
          to label %unreachable unwind label %catch.dispatch

unreachable:
  unreachable

catch.dispatch:
  %cs = catchswitch within none [label %local.unwind] unwind to caller

local.unwind:
  %cat = catchpad within %cs [ptr @local_unwind_filter]
  catchret from %cat to label %resume

resume:
  ret void
}

; ARM64-LABEL: local_unwind_realign:
; ARM64:       .seh_proc "?dtor$
; ARM64:       mov x29, x1
; ARM64:       add x0, x29, #{{[0-9]+}}
; ARM64-NEXT:  bl _local_unwind

; ARM64EC-LABEL: "#local_unwind_realign":
; ARM64EC:       .seh_proc "?dtor$
; ARM64EC:       mov x29, x1
; ARM64EC:       add x0, x29, #{{[0-9]+}}
; ARM64EC-NEXT:  bl "#_local_unwind"

; ARM-LABEL: local_unwind_realign:
; ARM:       .seh_proc "?dtor$
; ARM:       .seh_endprologue
; ARM-NEXT:  sub.w r11, r1, #[[FPDEPTH:[0-9]+]]
; ARM:       add.w r0, r11, #[[FPDEPTH]]
; ARM-NEXT:  bl __jump_unwind
