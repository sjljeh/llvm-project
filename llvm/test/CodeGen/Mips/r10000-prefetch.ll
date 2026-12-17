; Verify MIPS IV / R10000 PREF instruction selection for @llvm.prefetch and
; verify both R4000 and R10000 scheduling models compile cleanly.
; RUN: llc -mtriple=mipsel-pc-windows-msvc -mcpu=r10000 -O2 < %s \
; RUN:   | FileCheck %s --check-prefix=PREF
; RUN: llc -mtriple=mipsel-pc-windows-msvc -mcpu=mips4 -O2 < %s \
; RUN:   | FileCheck %s --check-prefix=PREF
; RUN: llc -mtriple=mipsel-pc-windows-msvc -mcpu=r4000 -O2 < %s \
; RUN:   | FileCheck %s --check-prefix=R4000

declare void @llvm.prefetch(ptr nocapture readonly, i32 immarg, i32 immarg, i32 immarg)

; PREF-LABEL: test_pref:
; PREF-DAG:   pref 0, 0($4)
; PREF-DAG:   pref 1, 64($4)
; PREF-DAG:   pref 4, 128($4)
; PREF-DAG:   pref 5, 192($4)
; R4000-LABEL: test_pref:
; R4000-NOT:   {{^\s+}}pref
; R4000:       jr $ra
define dso_local void @test_pref(ptr %p) {
entry:
  call void @llvm.prefetch(ptr %p, i32 0, i32 3, i32 1)
  %p1 = getelementptr i8, ptr %p, i32 64
  call void @llvm.prefetch(ptr %p1, i32 1, i32 3, i32 1)
  %p2 = getelementptr i8, ptr %p, i32 128
  call void @llvm.prefetch(ptr %p2, i32 0, i32 0, i32 1)
  %p3 = getelementptr i8, ptr %p, i32 192
  call void @llvm.prefetch(ptr %p3, i32 1, i32 0, i32 1)
  ret void
}
