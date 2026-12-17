; RUN: llc -mtriple=alpha64-pc-windows-msvc -O2 < %s | FileCheck %s
; RUN: llc -mtriple=alpha64-pc-windows-msvc -O2 -filetype=obj < %s -o /dev/null

@imp_var = external dllimport global i32
declare dllimport i32 @imp_fn(i32)
declare void @many8(i64, i64, i64, i64, i64, i64, i64, i64)
declare void @may_throw()
declare i32 @__C_specific_handler(...)
declare ptr @llvm.frameaddress.p0(i32 immarg)

; C10: 32-bit and 64-bit atomics emit ldl_l/stl_c and ldq_l/stq_c + mb.
define i32 @atomic_add32(ptr %p, i32 %v) {
; CHECK-LABEL: atomic_add32:
; CHECK:       mb
; CHECK:       ldl_l
; CHECK:       addl
; CHECK:       stl_c
; CHECK:       mb
; CHECK:       ret
  %r = atomicrmw add ptr %p, i32 %v seq_cst
  ret i32 %r
}

define i64 @atomic_cas64(ptr %p, i64 %cmp, i64 %swp) {
; CHECK-LABEL: atomic_cas64:
; CHECK:       mb
; CHECK:       ldq_l
; CHECK:       cmpeq
; CHECK:       stq_c
; CHECK:       mb
; CHECK:       ret
  %pair = cmpxchg ptr %p, i64 %cmp, i64 %swp seq_cst seq_cst
  %val = extractvalue { i64, i1 } %pair, 0
  ret i64 %val
}

; H10: Windows COFF dllimport globals and calls go through __imp_* and JSR.
define i32 @use_dllimport() {
; CHECK-LABEL: use_dllimport:
; CHECK:       lda ${{[0-9]+}},__imp_imp_var($31) !refq3
; CHECK:       ldah ${{[0-9]+}},__imp_imp_var(
; CHECK:       ldq ${{[0-9]+}},__imp_imp_var(
; CHECK:       lda ${{[0-9]+}},__imp_imp_fn($31) !refq3
; CHECK:       ldah ${{[0-9]+}},__imp_imp_fn(
; CHECK:       ldq ${{[0-9]+}},__imp_imp_fn(
; CHECK:       jsr $26,($27),0
; CHECK-NOT:   bsr $26,$imp_fn
; CHECK:       ret
  %v = load i32, ptr @imp_var, align 4
  %r = call i32 @imp_fn(i32 %v)
  ret i32 %r
}

; C14: Windows EH funclets must never adjust $30 around calls with >= 7 args.
define void @funclet_many_args() personality ptr @__C_specific_handler {
; CHECK-LABEL: "?dtor$
; CHECK:       .seh_endprologue
; CHECK-NOT:   lda $30,-
; CHECK:       bsr $26,$many8..ng
; CHECK:       ret
entry:
  invoke void @may_throw()
          to label %done unwind label %cleanup

cleanup:
  %pad = cleanuppad within none []
  call void @many8(i64 1, i64 2, i64 3, i64 4, i64 5, i64 6, i64 7, i64 8) [ "funclet"(token %pad) ]
  cleanupret from %pad unwind to caller

done:
  ret void
}

; Domain 09 HIGH-04 / M06: llvm.frameaddress(0) lowers cleanly on Windows Alpha.
define ptr @get_frame_addr() {
; CHECK-LABEL: get_frame_addr:
; CHECK:       bis $30,$30,$15
; CHECK:       lda $0,{{[0-9]+}}($15)
; CHECK:       ret
  %fp = call ptr @llvm.frameaddress.p0(i32 0)
  ret ptr %fp
}
