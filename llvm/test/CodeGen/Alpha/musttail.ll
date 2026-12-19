; RUN: llc -mtriple=alpha64-pc-windows-msvc -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=A64
; RUN: llc -mtriple=alpha-pc-windows-msvc -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=A32
; RUN: llc -mtriple=alpha-unknown-linux-gnu -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=ELF
; RUN: llc -mtriple=alpha64-pc-windows-msvc -O2 -filetype=obj < %s -o /dev/null
; RUN: llc -mtriple=alpha-pc-windows-msvc -O2 -filetype=obj < %s -o /dev/null
; RUN: llc -mtriple=alpha-unknown-linux-gnu -O2 -filetype=obj < %s -o /dev/null

declare void @direct_callee(i64, i64)
declare i64 @many_args_callee(i64, i64, i64, i64, i64, i64, i64, i64)

; Indirect variadic musttail thunk (C++ virtual member pointer vcall thunk):
; loads target into $27 and jumps without touching $30 or $17..$21/$f17..$f21.
define void @vcall_thunk_slot0(ptr %this, ...) {
; A64-LABEL: vcall_thunk_slot0:
; A64-NOT:   lda $30,
; A64:       ldq $[[VT:[0-9]+]],0($16)
; A64:       ldq $27,0($[[VT]])
; A64:       jmp $31,($27),0
; A32-LABEL: vcall_thunk_slot0:
; A32-NOT:   lda $30,
; A32:       ldl $[[VT:[0-9]+]],0($16)
; A32:       ldl $27,0($[[VT]])
; A32:       jmp $31,($27),0
; ELF-LABEL: vcall_thunk_slot0:
; ELF:       ldq $[[VT:[0-9]+]],0($16)
; ELF:       ldq $27,0($[[VT]])
; ELF:       jmp $31,($27),0
  %vtable = load ptr, ptr %this, align 8
  %vfn = load ptr, ptr %vtable, align 8
  musttail call void (ptr, ...) %vfn(ptr %this, ...)
  ret void
}

; Adjusted-this vcall thunk (multiple inheritance offset +16, slot +8).
define void @vcall_thunk_mi(ptr %this, ...) {
; A64-LABEL: vcall_thunk_mi:
; A64-NOT:   lda $30,
; A64:       ldq $[[VT:[0-9]+]],0($16)
; A64-DAG:   addq $16,16,$16
; A64-DAG:   ldq $27,8($[[VT]])
; A64:       jmp $31,($27),0
; A32-LABEL: vcall_thunk_mi:
; A32-NOT:   lda $30,
; A32:       ldl $[[VT:[0-9]+]],0($16)
; A32:       ldl $27,8($[[VT]])
; A32:       jmp $31,($27),0
  %vtable = load ptr, ptr %this, align 8
  %slot = getelementptr inbounds i8, ptr %vtable, i64 8
  %vfn = load ptr, ptr %slot, align 8
  %adj = getelementptr inbounds i8, ptr %this, i64 16
  musttail call void (ptr, ...) %vfn(ptr %adj, ...)
  ret void
}

; Direct musttail call: COFF uses `br $31, sym`, ELF loads $27 via !literal and
; jumps via `jmp $31, ($27), 0` so the callee can compute its $gp.
define void @direct_musttail(i64 %a, i64 %b) {
; A64-LABEL: direct_musttail:
; A64:       br $31,direct_callee
; A32-LABEL: direct_musttail:
; A32:       br $31,direct_callee
; ELF-LABEL: direct_musttail:
; ELF:       ldq $27,direct_callee($29) !literal
; ELF:       jmp $31,($27),0
  musttail call void @direct_callee(i64 %a, i64 %b)
  ret void
}

; musttail with stack arguments (8 args: 6 in registers, 2 on incoming stack).
define i64 @musttail_stack_args(i64 %a0, i64 %a1, i64 %a2, i64 %a3, i64 %a4, i64 %a5, i64 %a6, i64 %a7) {
; A64-LABEL: musttail_stack_args:
; A64:       ldq
; A64:       stq
; A64:       br $31,many_args_callee
; A32-LABEL: musttail_stack_args:
; A32:       ldq
; A32:       stq
; A32:       br $31,many_args_callee
; ELF-LABEL: musttail_stack_args:
; ELF:       ldq $27,many_args_callee($29) !literal
; ELF:       jmp $31,($27),0
  %sum = add i64 %a6, 1
  %r = musttail call i64 @many_args_callee(i64 %a0, i64 %a1, i64 %a2, i64 %a3, i64 %a4, i64 %a5, i64 %a7, i64 %sum)
  ret i64 %r
}
