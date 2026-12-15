; RUN: llc -mtriple=thumbv7-pc-windows-msvc -O2 < %s | FileCheck %s --check-prefix=O2
; RUN: llc -mtriple=thumbv7-pc-windows-msvc -O0 < %s | FileCheck %s --check-prefix=O0

%struct.S16 = type { i32, i32, i32, i32 }

declare i32 @helper(i32)

; Member function: `this` in r0, `sret` in r1 -> must return sret in r0.
; O2-LABEL: member_sret:
; O2: mov r0, r1
; O2: bx lr
; O0-LABEL: member_sret:
; O0: mov r0, r{{[0-9]+}}
; O0: bx lr
define void @member_sret(ptr %this, ptr sret(%struct.S16) align 4 %agg.result, i32 %x) {
  %v = load i32, ptr %this, align 4
  %s = add i32 %v, %x
  store i32 %s, ptr %agg.result, align 4
  ret void
}

; Free function calling helper: must preserve sret (r0) across call and return it in r0.
; O2-LABEL: free_sret_call:
; O2: mov r4, r0
; O2: bl helper
; O2: mov r0, r4
; O0-LABEL: free_sret_call:
; O0: bl helper
; O0: ldr r0, [sp, #{{[0-9]+}}]
define void @free_sret_call(ptr sret(%struct.S16) align 4 %agg.result, i32 %x) {
  %r = call i32 @helper(i32 %x)
  store i32 %r, ptr %agg.result, align 4
  ret void
}
