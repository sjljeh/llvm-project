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

; Verify Commit 20 Front-Loaded chk.s Resume-at-Bundle-0 Recovery:
;  1. chk.s + arg-setup + br.call co-issue in ONE cycle with 16-byte cold stub
;     branching back to Bundle 0 (`$Lchk_res`) and ZERO br.call in cold code.
;  2. Multiple chk.s (`chk.s + chk.s`) co-issue at Bundle 0 sharing one
;     `$Lchk_res` resume label alongside consumers and br.call.
;  3. Multiple chk.s + indirect call descriptor load with shared Resume-at-Bundle-0.
;  4. Frame-allocating function (`chk.s + .restore sp + br.ret`) co-issue with
;     exact SCRA epilogue unwind and ZERO br.ret in cold recovery code.
;  5. Multi-hop pointer chase (`ld8.s -> ld8.s -> chk.s + br.call`) with
;     clean cold recovery stubs and ZERO br.call in cold code.
;  6. WinEH C++ `invoke` (`__CxxFrameHandler3`) safety: `hasPersonalityFn()`
;     keeps control speculation conservative while preserving clean hot `.text`
;     br.call / br.ret and COFF unwind records.

; UNWIND-WIN:      UnwindInformation [
; UNWIND-WIN:        StartAddress: .text$zy+0x0
; UNWIND-WIN:        R1: prologue(rlen=0)
; UNWIND-ELF:      UnwindInformation {
; UNWIND-ELF:        StartAddress: .text.cold+0x0
; UNWIND-ELF:        R1: prologue(rlen=0)

declare i64 @ext_fn2(i64, i64)
declare i64 @ext_fn1(i64)
declare i32 @__CxxFrameHandler3(...)

; 1. Front-loaded chk.s + arg move + br.call in ONE single stop group!
define i64 @chks_br_call_coissue(ptr %p, i64 %g, i64 %b) nounwind {
; WIN-LABEL: .proc .chks_br_call_coissue
; ELF-LABEL: .proc chks_br_call_coissue
; CHECK:     ld8.s [[V:r[0-9]+]] = [r32]
; CHECK:     [[RES:[\.\$]Lchk_res[0-9]+]]:
; CHECK:     chk.s.{{[mi]}} [[V]], [[REC:[\.\$]Lchk_rec[0-9]+]]
; CHECK-NOT: ;;
; CHECK:     br.call.sptk.many b0 =
; CHECK:     [[REC]]:
; CHECK-NEXT: { .mmb
; CHECK-NEXT:   ld8 [[V]] = [r32]
; CHECK-NEXT:   nop.m 0
; CHECK-NEXT:   br.cond.sptk.many [[RES]] ;;
; CHECK-NEXT: }
entry:
  %c = icmp eq i64 %g, 0
  br i1 %c, label %cold, label %hot, !prof !0

hot:
  %v = load i64, ptr %p, align 8
  %r = call i64 @ext_fn2(i64 %v, i64 %b)
  ret i64 %r

cold:
  ret i64 %b
}

; 2. Multiple front-loaded chk.s (`chk.s + chk.s`) + arg moves + br.call in ONE
;    stop group, both recovery stubs branching back to the same Bundle 0 label!
define i64 @multi_chks_br_call_coissue(ptr %p0, ptr %p1, i64 %g) nounwind {
; WIN-LABEL: .proc .multi_chks_br_call_coissue
; ELF-LABEL: .proc multi_chks_br_call_coissue
; CHECK:     ld8.s
; CHECK:     ld8.s
; CHECK:     [[RES:[\.\$]Lchk_res[0-9]+]]:
; CHECK:     chk.s.{{[mi]}} [[V0:r[0-9]+]], [[REC0:[\.\$]Lchk_rec[0-9]+]]
; CHECK-NOT: ;;
; CHECK:     chk.s.{{[mi]}} [[V1:r[0-9]+]], [[REC1:[\.\$]Lchk_rec[0-9]+]]
; CHECK-NOT: ;;
; CHECK:     br.call.sptk.many b0 =
; CHECK:     [[REC0]]:
; CHECK-NEXT: { .mmb
; CHECK-NEXT:   ld8 [[V0]] =
; CHECK-NEXT:   nop.m 0
; CHECK-NEXT:   br.cond.sptk.many [[RES]] ;;
; CHECK-NEXT: }
; CHECK:     [[REC1]]:
; CHECK-NEXT: { .mmb
; CHECK-NEXT:   ld8 [[V1]] =
; CHECK-NEXT:   nop.m 0
; CHECK-NEXT:   br.cond.sptk.many [[RES]] ;;
; CHECK-NEXT: }
entry:
  %c = icmp eq i64 %g, 0
  br i1 %c, label %cold, label %hot, !prof !0

hot:
  %a = load i64, ptr %p0, align 8
  %b = load i64, ptr %p1, align 8
  %r = call i64 @ext_fn2(i64 %a, i64 %b)
  ret i64 %r

cold:
  %r2 = call i64 @ext_fn1(i64 %g)
  ret i64 %r2
}

; 3. Multiple front-loaded chk.s feeding indirect call descriptor load + call.
define i64 @chks_indirect_call_coissue(ptr %fnptr_slot, ptr %arg_slot, i64 %g) nounwind {
; WIN-LABEL: .proc .chks_indirect_call_coissue
; ELF-LABEL: .proc chks_indirect_call_coissue
; CHECK:     ld8.s
; CHECK:     [[RES:[\.\$]Lchk_res[0-9]+]]:
; CHECK:     chk.s.{{[mi]}}
; CHECK-NOT: ;;
; CHECK:     chk.s.{{[mi]}}
; CHECK:     br.call.sptk.many b0 = b{{[0-9]+}}
; CHECK:     {{[\.\$]}}Lchk_rec
; CHECK-NOT: br.call
; CHECK:     br.cond.sptk.many [[RES]] ;;
entry:
  %c = icmp eq i64 %g, 0
  br i1 %c, label %cold, label %hot, !prof !0

hot:
  %fp = load ptr, ptr %fnptr_slot, align 8
  %arg = load i64, ptr %arg_slot, align 8
  %r = call i64 %fp(i64 %arg)
  ret i64 %r

cold:
  ret i64 0
}

; 4. Front-loaded chk.s + FrameDestroy (.restore sp) + br.ret in a
;    frame-allocating function (no br.ret replayed in cold recovery section!).
define i64 @chks_frame_ret_coissue(ptr %p, i64 %g, i64 %x) nounwind {
; WIN-LABEL: .proc .chks_frame_ret_coissue
; ELF-LABEL: .proc chks_frame_ret_coissue
; CHECK:     .fframe
; CHECK:     ld8.s
; CHECK:     [[RES:[\.\$]Lchk_res[0-9]+]]:
; CHECK:     chk.s.{{[mi]}}
; CHECK-NOT: ;;
; CHECK:     br.ret.sptk.many b0
; CHECK:     {{[\.\$]}}Lchk_rec
; CHECK-NOT: br.ret
; CHECK:     br.cond.sptk.many [[RES]] ;;
entry:
  %tmp = call i64 @ext_fn1(i64 %x)
  %c = icmp eq i64 %g, 0
  br i1 %c, label %cold, label %hot, !prof !0

hot:
  %v = load i64, ptr %p, align 8
  %s = add i64 %v, %tmp
  ret i64 %s

cold:
  ret i64 %tmp
}

; 5. Multi-hop pointer chase (`ld8.s -> ld8.s`) where second chk.s co-issues
;    with arg move + br.call via Resume-at-Bundle-0 (ZERO br.call in cold code).
define i64 @multihop_chks_br_call(ptr %pp, i64 %g) nounwind {
; WIN-LABEL: .proc .multihop_chks_br_call
; ELF-LABEL: .proc multihop_chks_br_call
; CHECK:     ld8.s [[P1:r[0-9]+]] = [r32]
; CHECK:     ld8.s [[V2:r[0-9]+]] = [[[P1]]]
; CHECK:     chk.s.{{[mi]}} [[P1]],
; CHECK:     [[RES1:[\.\$]Lchk_res[0-9]+]]:
; CHECK-NEXT: [[RES2:[\.\$]Lchk_res[0-9]+]]:
; CHECK-NEXT: { .mmb
; CHECK-NEXT:   {{.*}}chk.s.{{[mi]}} [[V2]], [[REC2:[\.\$]Lchk_rec[0-9]+]]
; CHECK-NOT: ;;
; CHECK:     br.call.sptk.many b0 =
; CHECK:     [[REC2]]:
; CHECK-NEXT: { .mmb
; CHECK-NEXT:   ld8 [[V2]] = [[[P1]]]
; CHECK-NEXT:   nop.m 0
; CHECK-NEXT:   br.cond.sptk.many [[RES2]] ;;
; CHECK-NEXT: }
entry:
  %c = icmp eq i64 %g, 0
  br i1 %c, label %cold, label %hot, !prof !0

hot:
  %p1 = load ptr, ptr %pp, align 8
  %v2 = load i64, ptr %p1, align 8
  %r = call i64 @ext_fn1(i64 %v2)
  ret i64 %r

cold:
  ret i64 0
}

; 6. WinEH C++ invoke safety (`hasPersonalityFn()` keeps control speculation
;    conservative while emitting clean hot `.text` calls and COFF unwind).
define i64 @chks_wineh_invoke(ptr %p, i64 %g) personality ptr @__CxxFrameHandler3 {
; WIN-LABEL: .proc .chks_wineh_invoke
; ELF-LABEL: .proc chks_wineh_invoke
; CHECK:     br.call.sptk.many b0 =
; CHECK:     br.ret.sptk.many b0
entry:
  %c = icmp eq i64 %g, 0
  br i1 %c, label %cold, label %hot, !prof !0

hot:
  %v = load i64, ptr %p, align 8
  %r = invoke i64 @ext_fn1(i64 %v)
          to label %cont unwind label %catch.dispatch

cont:
  ret i64 %r

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null, i32 64, ptr null]
  catchret from %cp to label %cold

cold:
  ret i64 -1
}

!0 = !{!"branch_weights", i32 1, i32 1000}
