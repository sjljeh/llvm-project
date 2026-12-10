; REQUIRES: powerpc-registered-target
; RUN: llc -mtriple=powerpcle-pc-windows-msvc -O2 -verify-machineinstrs < %s | FileCheck %s

; Windows PowerPC requires functions with an sret parameter to return the
; sret pointer in r3, even when the function makes intervening calls.

%struct.Pair = type { i32, i32 }

declare i32 @helper(i32)

define void @ret_after_call(ptr dead_on_unwind noalias writable sret(%struct.Pair) align 4 %agg.result, i32 %x) {
; CHECK-LABEL: ..ret_after_call:
; CHECK:       mr [[SRET:(1[4-9]|2[0-9]|30)]], 3
; CHECK:       bl ..helper
; CHECK:       .znop ..helper
; CHECK:       stw {{3|4}}, 4([[SRET]])
; CHECK:       mr 3, [[SRET]]
; CHECK:       blr
entry:
  store i32 %x, ptr %agg.result, align 4
  %call = call i32 @helper(i32 %x)
  %b = getelementptr inbounds %struct.Pair, ptr %agg.result, i32 0, i32 1
  store i32 %call, ptr %b, align 4
  ret void
}
