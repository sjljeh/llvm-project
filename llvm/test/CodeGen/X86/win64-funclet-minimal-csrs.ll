; RUN: llc -mtriple=x86_64-pc-windows-msvc -verify-machineinstrs -O2 < %s | FileCheck %s --check-prefix=ASM
; RUN: llc -mtriple=x86_64-pc-windows-msvc -verify-machineinstrs -O2 -filetype=obj -o - %s | llvm-readobj --unwind - | FileCheck %s --check-prefix=OBJ

declare i32 @__CxxFrameHandler4(...)
declare i32 @get_i32()
declare double @get_dbl(double)
declare void @use_i32s(i32, i32, i32, i32)
declare void @may_throw()

; Parent uses multiple GPR CSRs and XMM6/XMM7, while:
; - catch0 uses NO CSRs (only rbp pushed, sub rsp, 32, dispFrame == 56)
; - catch1 uses 1 GPR CSR (rbp + 1 GPR pushed, sub rsp, 40, dispFrame == 72)
; - catch2 uses 1 XMM CSR (rbp pushed, 1 XMM saved at 32(%rsp), sub rsp, 64,
;   dispFrame == 88)
define double @minimal_funclet_csrs(double %x, double %y) personality ptr @__CxxFrameHandler4 {
; ASM-LABEL: minimal_funclet_csrs:
; ASM: pushq %rbp
; ASM: pushq %r14
; ASM: pushq %rsi
; ASM: pushq %rdi
; ASM: pushq %rbx

; catch0: zero GPR/XMM CSRs beyond %rbp
; ASM-LABEL: "?catch$2@?0?minimal_funclet_csrs@4HA":
; ASM: pushq %rbp
; ASM-NOT: pushq
; ASM-NOT: .seh_savexmm
; ASM: subq $32, %rsp
; ASM: .seh_endprologue
; ASM: addq $32, %rsp
; ASM-NOT: popq %r{{[a-z0-9]+}}
; ASM: popq %rbp
; ASM: retq # CATCHRET

; catch1: 1 GPR CSR only
; ASM-LABEL: "?catch$3@?0?minimal_funclet_csrs@4HA":
; ASM: pushq %rbp
; ASM: pushq %{{[a-z0-9]+}}
; ASM-NOT: pushq
; ASM-NOT: .seh_savexmm
; ASM: subq $40, %rsp
; ASM: .seh_endprologue
; ASM: addq $40, %rsp
; ASM: popq %{{[a-z0-9]+}}
; ASM: popq %rbp
; ASM: retq # CATCHRET

; catch2: 1 XMM CSR only (no GPR CSRs beyond %rbp)
; ASM-LABEL: "?catch$4@?0?minimal_funclet_csrs@4HA":
; ASM: pushq %rbp
; ASM-NOT: pushq
; ASM: subq $48, %rsp
; ASM: .seh_savexmm %xmm{{[0-9]+}}, 32
; ASM-NOT: .seh_savexmm
; ASM: .seh_endprologue
; ASM: addq $48, %rsp
; ASM-NOT: popq %r{{[a-z0-9]+}}
; ASM: popq %rbp
; ASM: retq # CATCHRET

; Verify per-funclet UnwindInfo has minimal unwind codes in the object file.
; OBJ: StartAddress: ?catch$2@?0?minimal_funclet_csrs@4HA
; OBJ: UnwindCodes [
; OBJ-NEXT: ALLOC_SMALL size=32
; OBJ-NEXT: PUSH_NONVOL reg=RBP
; OBJ-NEXT: ]
; OBJ: StartAddress: ?catch$3@?0?minimal_funclet_csrs@4HA
; OBJ: UnwindCodes [
; OBJ-NEXT: ALLOC_SMALL size=40
; OBJ-NEXT: PUSH_NONVOL reg=
; OBJ-NEXT: PUSH_NONVOL reg=RBP
; OBJ-NEXT: ]
; OBJ: StartAddress: ?catch$4@?0?minimal_funclet_csrs@4HA
; OBJ: UnwindCodes [
; OBJ-NEXT: SAVE_XMM128 reg=XMM{{[0-9]+}}, offset=0x20
; OBJ-NEXT: ALLOC_SMALL size=48
; OBJ-NEXT: PUSH_NONVOL reg=RBP
; OBJ-NEXT: ]
entry:
  %a = call i32 @get_i32()
  %b = call i32 @get_i32()
  %c = call i32 @get_i32()
  %d = call i32 @get_i32()
  %f1 = call double @get_dbl(double %x)
  %f2 = call double @get_dbl(double %y)
  call void @use_i32s(i32 %a, i32 %b, i32 %c, i32 %d)
  %fsum = fadd double %f1, %f2
  invoke void @may_throw()
          to label %done unwind label %dispatch

dispatch:
  %cs = catchswitch within none [label %catch0, label %catch1, label %catch2] unwind to caller

catch0:
  %cp0 = catchpad within %cs [ptr null, i32 0, ptr null]
  call void @may_throw() [ "funclet"(token %cp0) ]
  catchret from %cp0 to label %done

catch1:
  %cp1 = catchpad within %cs [ptr null, i32 1, ptr null]
  %k = call i32 @get_i32() [ "funclet"(token %cp1) ]
  call void @may_throw() [ "funclet"(token %cp1) ]
  call void @use_i32s(i32 %k, i32 %k, i32 %k, i32 %k) [ "funclet"(token %cp1) ]
  catchret from %cp1 to label %done

catch2:
  %cp2 = catchpad within %cs [ptr null, i32 64, ptr null]
  %v1 = call double @get_dbl(double 1.0) [ "funclet"(token %cp2) ]
  %v2 = call double @get_dbl(double %v1) [ "funclet"(token %cp2) ]
  %v3 = fadd double %v1, %v2
  %v4 = call double @get_dbl(double %v3) [ "funclet"(token %cp2) ]
  catchret from %cp2 to label %done

done:
  ret double %fsum
}

declare void @use_i64_5(i64, i64, i64, i64, i64)

; Verify 5 outgoing args (MaxCallFrameSize == 40) + XMM6/XMM7 save in a funclet:
; XMM saves must start at alignTo(40, 16) = 48 (0x30), disjoint from arg 5 at 32(%rsp),
; and when 1 GPR CSR is also pushed, stack alloc leaves room so XMMs never overlap the pushed GPR.
define double @funclet_5args_xmm_no_overlap(double %x, i32 %k) personality ptr @__CxxFrameHandler4 {
; ASM-LABEL: funclet_5args_xmm_no_overlap:
; ASM-LABEL: "?catch$2@?0?funclet_5args_xmm_no_overlap@4HA":
; ASM: pushq %rbp
; ASM: pushq %{{[a-z0-9]+}}
; ASM: subq $88, %rsp
; ASM: .seh_savexmm %xmm{{[0-9]+}}, 48
; ASM: .seh_savexmm %xmm{{[0-9]+}}, 64
; ASM: .seh_endprologue
; ASM: movq $5, 32(%rsp)
; ASM: callq use_i64_5
; ASM: addq $88, %rsp
; ASM: popq %{{[a-z0-9]+}}
; ASM: popq %rbp
; ASM: retq # CATCHRET
entry:
  %f1 = call double @get_dbl(double %x)
  invoke void @may_throw()
          to label %done unwind label %dispatch

dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null, i32 64, ptr null]
  %g = call i32 @get_i32() [ "funclet"(token %cp) ]
  %v1 = call double @get_dbl(double 1.0) [ "funclet"(token %cp) ]
  %v2 = call double @get_dbl(double %v1) [ "funclet"(token %cp) ]
  call void @use_i64_5(i64 1, i64 2, i64 3, i64 4, i64 5) [ "funclet"(token %cp) ]
  %v3 = fadd double %v1, %v2
  %v4 = call double @get_dbl(double %v3) [ "funclet"(token %cp) ]
  call void @use_i32s(i32 %g, i32 %g, i32 %g, i32 %g) [ "funclet"(token %cp) ]
  catchret from %cp to label %done

done:
  ret double %f1
}
