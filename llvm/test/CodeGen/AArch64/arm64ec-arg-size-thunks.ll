; RUN: llc -mtriple=arm64ec-pc-windows-msvc < %s | FileCheck %s

; 9..15-byte structs coerced to [2 x i64] carry "arm64ec-arg-size" so that
; ARM64EC entry and exit thunks mangle as $m9/$m12/$m15 and emit exact-sized
; loads/stores rather than 16-byte accesses past the end of the struct.

define dso_local "arm64ec-arg-size"="12" [2 x i64] @entry_12b([2 x i64] "arm64ec-arg-size"="12" %a) {
  ret [2 x i64] %a
}

define dso_local "arm64ec-arg-size"="9" [2 x i64] @entry_9b([2 x i64] "arm64ec-arg-size"="9" %a) {
  ret [2 x i64] %a
}

declare "arm64ec-arg-size"="12" [2 x i64] @ext_12b([2 x i64] "arm64ec-arg-size"="12")

define dso_local "arm64ec-arg-size"="12" [2 x i64] @exit_12b([2 x i64] "arm64ec-arg-size"="12" %a) {
  %r = call "arm64ec-arg-size"="12" [2 x i64] @ext_12b([2 x i64] "arm64ec-arg-size"="12" %a)
  ret [2 x i64] %r
}

; CHECK-LABEL: $ientry_thunk$cdecl$m12$m12:
; CHECK:       ldr x{{[0-9]+}}, [x1]
; CHECK:       ldr w{{[0-9]+}}, [x1, #8]
; CHECK:       blr x9
; CHECK:       str x0, [x{{[0-9]+}}]
; CHECK:       str w1, [x{{[0-9]+}}, #8]

; CHECK-LABEL: $ientry_thunk$cdecl$m9$m9:
; CHECK:       ldr x{{[0-9]+}}, [x1]
; CHECK:       ldrb w{{[0-9]+}}, [x1, #8]
; CHECK:       blr x9
; CHECK:       str x0, [x{{[0-9]+}}]
; CHECK:       strb w1, [x{{[0-9]+}}, #8]

; CHECK-LABEL: $iexit_thunk$cdecl$m12$m12:
; CHECK:       str x0,
; CHECK:       str w1,
; CHECK:       blr x16
; CHECK:       ldur x0,
; CHECK:       ldur w1,
