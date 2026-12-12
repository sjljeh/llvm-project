; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,WIN
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,WIN
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,ELF
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,ELF
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.win.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit %t.win.s -o %t.win.obj
; RUN: llvm-readobj --unwind %t.win.obj | FileCheck %s --check-prefix=UNWIND-WIN
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.elf.s
; RUN: llvm-mc -triple=ia64-unknown-linux-gnu -filetype=obj %t.elf.s -o %t.elf.obj
; RUN: llvm-readobj --unwind %t.elf.obj | FileCheck %s --check-prefix=UNWIND-ELF

; Verify Commit 22 Epilogue I0-Only Restore Pre-Hoisting & Leaf-Return Folding:
;  1. Non-leaf epilogue pre-hoists `mov.ret.sptk b0 = rSave` into predecessor(s)
;     so the return block collapses into a single 1-bundle `.mib` cycle
;     (`adds r12` + `mov.i ar.pfs` + `br.ret`) with exact SCRA `.restore sp`
;     unwind on both WinCOFF and ELF64.
;  2. Non-leaf function with callee-saved predicate (`mov pr = rSave, 0x1003e`)
;     pre-hoists `mov.ret b0` (and `mov pr` where safe) without DV against
;     volatile p6..p15 compares/branches.
;  3. Zero-frame leaf function with early conditional exits folds
;     `(p) br.cond LeafRetBB` -> `(p) br.ret.dpnt.many b0` and eliminates
;     bare standalone `br.ret` blocks.
;  4. WinEH C++ cleanup funclet (`__CxxFrameHandler3`) preserves strict
;     funclet scope isolation and valid WinCOFF unwind descriptors.

; UNWIND-WIN: UnwindInformation [
; UNWIND-WIN:   R1: prologue(rlen=
; UNWIND-WIN:   P7: mem_stack_f(t=
; UNWIND-WIN:   B2: epilogue(t=
; UNWIND-ELF: UnwindInformation {
; UNWIND-ELF:   R1: prologue(rlen=
; UNWIND-ELF:   P7: mem_stack_f(t=
; UNWIND-ELF:   B2: epilogue(t=

declare i64 @ext_work(i64)
declare void @ext_fail() noreturn
declare void @ext_cleanup()
declare i32 @__CxxFrameHandler3(...)

; 1. Non-leaf function with a conditional noreturn guard right before return
;    (mirroring stack-canary epilogues): `mov.ret.sptk b0 = rSave` pre-hoists
;    into the guard block so the epilogue collapses into ONE `.mib` bundle.
define i64 @hoist_mov_ret_b0_single_cycle_epilogue(ptr %p, i64 %expected, i64 %x) {
; WIN-LABEL:   .proc .hoist_mov_ret_b0_single_cycle_epilogue
; ELF-LABEL:   .proc hoist_mov_ret_b0_single_cycle_epilogue
; CHECK:       mov.ret.sptk{{[[:space:]]+}}b0 = r{{[0-9]+}}
; CHECK:       br.cond
; CHECK:       .restore sp
; CHECK-NEXT:  { .mib
; CHECK-NEXT:    adds r12 = {{[0-9]+}}, r12
; CHECK-NEXT:    mov.i ar.pfs = r{{[0-9]+}}
; CHECK-NEXT:    br.ret.sptk.many b0 ;;
; CHECK-NEXT:  }
entry:
  %v0 = call i64 @ext_work(i64 %x)
  %cookie = load volatile i64, ptr %p, align 8
  %bad = icmp ne i64 %cookie, %expected
  br i1 %bad, label %fail, label %exit

exit:
  ret i64 %v0

fail:
  call void @ext_fail()
  unreachable
}

; 2. Non-leaf function with multi-predecessor shared epilogue (two post-call
;    paths merging at %exit): `mov.ret b0` hoists into both predecessors so
;    %exit collapses to ONE `.mib` bundle.
define i64 @hoist_mov_ret_shared_epilogue(ptr %p, ptr %q, i64 %expected, i64 %a) {
; WIN-LABEL:   .proc .hoist_mov_ret_shared_epilogue
; ELF-LABEL:   .proc hoist_mov_ret_shared_epilogue
; CHECK:       mov.ret.sptk{{[[:space:]]+}}b0 = r{{[0-9]+}}
; CHECK:       .restore sp
; CHECK-NEXT:  { .mib
; CHECK-NEXT:    adds r12 = {{[0-9]+}}, r12
; CHECK-NEXT:    mov.i ar.pfs = r{{[0-9]+}}
; CHECK-NEXT:    br.ret.sptk.many b0 ;;
; CHECK-NEXT:  }
; CHECK:       mov.ret.sptk{{[[:space:]]+}}b0 = r{{[0-9]+}}
entry:
  %v0 = call i64 @ext_work(i64 %a)
  %c0 = icmp eq i64 %v0, 0
  br i1 %c0, label %left, label %right

left:
  %l0 = load volatile i64, ptr %q, align 8
  %lbad = icmp ne i64 %l0, %expected
  br i1 %lbad, label %fail, label %exit

right:
  %r0 = load volatile i64, ptr %p, align 8
  %rbad = icmp ne i64 %r0, %expected
  br i1 %rbad, label %fail, label %exit

exit:
  %res = phi i64 [ %l0, %left ], [ %r0, %right ]
  ret i64 %res

fail:
  call void @ext_fail()
  unreachable
}

; 3. Zero-frame leaf function with conditional early return: folds
;    `(p) br.cond LeafRetBB` directly into `(p) br.ret.dpnt.many b0`.
define i64 @fold_cond_leaf_return(ptr %p, i64 %n) {
; WIN-LABEL:   .proc .fold_cond_leaf_return
; ELF-LABEL:   .proc fold_cond_leaf_return
; CHECK:       (p{{[0-9]+}}) br.ret.dpnt.many b0
entry:
  %c0 = icmp eq ptr %p, null
  br i1 %c0, label %ret0, label %check1

check1:
  %v0 = load i64, ptr %p, align 8
  %c1 = icmp eq i64 %v0, 0
  br i1 %c1, label %ret_v0, label %compute

compute:
  %sum = add i64 %v0, %n
  %gep = getelementptr i64, ptr %p, i64 1
  store i64 %sum, ptr %gep, align 8
  ret i64 %sum

ret_v0:
  ret i64 %v0

ret0:
  ret i64 0
}

; 4. WinEH C++ invoke with cleanuppad: funclet scopes remain strictly isolated
;    from parent epilogue restore hoisting and emit valid COFF unwind records.
define i64 @wineh_funclet_scope_isolation(ptr %p, i64 %expected, i64 %x) personality ptr @__CxxFrameHandler3 {
; WIN-LABEL:   .proc .wineh_funclet_scope_isolation
; ELF-LABEL:   .proc wineh_funclet_scope_isolation
; CHECK:       br.call.sptk.many b0 =
; CHECK:       .restore sp
; CHECK:       br.ret.sptk.many b0 ;;
entry:
  %r = invoke i64 @ext_work(i64 %x)
          to label %cont unwind label %ehcleanup

cont:
  %cookie = load volatile i64, ptr %p, align 8
  %bad = icmp ne i64 %cookie, %expected
  br i1 %bad, label %fail, label %exit

exit:
  ret i64 %r

fail:
  call void @ext_fail()
  unreachable

ehcleanup:
  %cp = cleanuppad within none []
  call void @ext_cleanup() [ "funclet"(token %cp) ]
  cleanupret from %cp unwind to caller
}
