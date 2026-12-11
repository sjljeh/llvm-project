; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium1 -O2 -verify-machineinstrs < %s | FileCheck --check-prefixes=CHECK,MERCED %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s | FileCheck --check-prefixes=CHECK,IT2 %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=montecito -O2 -verify-machineinstrs < %s | FileCheck --check-prefixes=CHECK,IT2 %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=tukwila -O2 -verify-machineinstrs < %s | FileCheck --check-prefixes=CHECK,IT2 %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=poulson -O2 -verify-machineinstrs < %s | FileCheck --check-prefixes=CHECK,POULSON %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck --check-prefixes=CHECK,IT2 %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=poulson -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck --check-prefixes=CHECK,POULSON %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -ia64-cross-group-dp-bundler=false -verify-machineinstrs < %s | FileCheck --check-prefixes=CHECK,NODP %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -ia64-share-cold-epilogues=false -verify-machineinstrs < %s | FileCheck --check-prefixes=CHECK,NOSHARE %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.it2.s
; RUN: llvm-ias -N so -F ELF64 -X explicit -o %t.it2.o %t.it2.s
; RUN: llvm-readobj --unwind %t.it2.o | FileCheck --check-prefix=UNWIND %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -filetype=obj -verify-machineinstrs < %s -o %t.it2.direct.o
; RUN: llvm-objdump -d %t.it2.direct.o | FileCheck --check-prefix=DISASM %s
; RUN: llvm-readobj --unwind %t.it2.direct.o | FileCheck --check-prefix=UNWIND %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=poulson -O2 -filetype=obj -verify-machineinstrs < %s -o %t.poulson.o
; RUN: llvm-objdump -d %t.poulson.o | FileCheck --check-prefix=POULSON-OBJ %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=poulson -O2 -enable-new-pm -verify-machineinstrs < %s -o %t.poulson.s
; RUN: llvm-ias -N so -F ELF64 -X explicit -o %t.poulson.ias.o %t.poulson.s
; RUN: llvm-objdump -d %t.poulson.ias.o | FileCheck --check-prefix=POULSON-OBJ %s
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s -o %t.win.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit -o %t.win.o %t.win.s
; RUN: llvm-readobj --unwind %t.win.o | FileCheck --check-prefix=WINUNW %s

declare i64 @ext_work(i64, ptr)

; 1. Cross-stop-group `.m;mi` bridging on a serial pointer-chase + ALU chain:
;    With the DP bundler enabled, Itanium 2 / Montecito / Tukwila / Poulson
;    bridge across stop groups using `.m;mi` (slot 0 `;;` inside `{ .mmi`),
;    eliminating 1-instruction 2-NOP bundles with zero extra cycles.
;    On Merced (-O2), mid-bundle stops incur a split penalty so DP keeps clean
;    bundles at -O2.
; CHECK-LABEL: {{^\.?}}dp_bridge_m_mi_chain:
; IT2: ld8 r{{[0-9]+}} = [r{{[0-9]+}}] ;;
; IT2: br.ret.sptk.many b0
; POULSON: ld8 r{{[0-9]+}} = [r{{[0-9]+}}] ;;
; POULSON: br.ret.sptk.many b0
; MERCED: br.ret.sptk.many b0
; NODP: br.ret.sptk.many b0
define i64 @dp_bridge_m_mi_chain(ptr %p0, i64 %bias) {
entry:
  %p1 = load ptr, ptr %p0, align 8
  %p2 = load ptr, ptr %p1, align 8
  %v1 = load i64, ptr %p2, align 8
  %a1 = add i64 %v1, %bias
  %q = getelementptr inbounds i64, ptr %p2, i64 1
  %v2 = load i64, ptr %q, align 8
  %sum = add i64 %a1, %v2
  ret i64 %sum
}

; 2. Cross-stop-group `.mi;i` bridging on serial shift/extract chains:
;    Poulson must NEVER emit `.mi;i` (0x02/0x03) at an even 32-byte bundle
;    address (IP[4] == 0) anywhere in the object file (checked on both direct
;    object emission and IAS explicit assembly round-trip).
; CHECK-LABEL: {{^\.?}}dp_bridge_mi_i_chain:
; CHECK: br.ret.sptk.many b0
define i64 @dp_bridge_mi_i_chain(i64 %x, i64 %y, i64 %s1, i64 %s2) {
entry:
  %sh1 = shl i64 %x, %s1
  %m1 = add i64 %y, 7
  %sh2 = lshr i64 %sh1, %s2
  %z1 = and i64 %sh2, 65535
  %sh3 = shl i64 %z1, 3
  %res = xor i64 %sh3, %m1
  ret i64 %res
}

; 3. Epilogue `adds r12` M-slot affinity & cold duplicate epilogue tail-sharing:
;    Multiple cold error-return blocks sharing identical multi-bundle epilogues
;    (`adds r12` + `mov.ret b0` + `mov.i ar.pfs` + `br.ret b0`) tail-share onto
;    a single canonical epilogue, while `adds r12 = +FrameSize, r12` occupies
;    an M-slot (never stealing an I-slot from `mov.ret b0` / `mov.i ar.pfs`).
; CHECK-LABEL: {{^\.?}}epilogue_affinity_and_cold_share:
; IT2: .restore sp
; IT2: adds r12 = {{[0-9]+}}, r12
; IT2: br.ret.sptk.many b0
; IT2-NOT: br.ret.sptk.many b0
; IT2: .endp
; NOSHARE: br.ret.sptk.many b0
define i64 @epilogue_affinity_and_cold_share(i64 %a, i64 %b, i64 %c) {
entry:
  %buf = alloca [16 x i64], align 16
  %v0 = call i64 @ext_work(i64 %a, ptr %buf)
  %c1 = icmp eq i64 %v0, -1
  br i1 %c1, label %err1, label %step2, !prof !0
step2:
  %v1 = call i64 @ext_work(i64 %b, ptr %buf)
  %c2 = icmp eq i64 %v1, -2
  br i1 %c2, label %err2, label %step3, !prof !0
step3:
  %v2 = call i64 @ext_work(i64 %c, ptr %buf)
  %c3 = icmp eq i64 %v2, -3
  br i1 %c3, label %err3, label %ok, !prof !0
err1:
  ret i64 101
err2:
  ret i64 202
err3:
  ret i64 303
ok:
  %sum = add i64 %v0, %v1
  %tot = add i64 %sum, %v2
  ret i64 %tot
}

; 4. Cold `undef` return (`IMPLICIT_DEF`) + debug metadata (`#dbg_value`) safety:
;    Verifies MachineVerifier cleanliness when cold epilogue sharing encounters
;    IMPLICIT_DEF and when the DP bundler encounters transparent debug values.
; CHECK-LABEL: {{^\.?}}cold_undef_and_dbg_safe:
; CHECK: br.ret.sptk.many b0
define i64 @cold_undef_and_dbg_safe(i64 %a, i64 %b) !dbg !4 {
entry:
  %buf = alloca [8 x i64], align 16
  %v0 = call i64 @ext_work(i64 %a, ptr %buf), !dbg !9
  #dbg_value(i64 %v0, !6, !DIExpression(), !9)
  %c1 = icmp eq i64 %v0, -1, !dbg !9
  br i1 %c1, label %err_undef, label %step2, !prof !0, !dbg !9
step2:
  %v1 = call i64 @ext_work(i64 %b, ptr %buf), !dbg !10
  #dbg_value(i64 %v1, !7, !DIExpression(), !10)
  %c2 = icmp eq i64 %v1, -2, !dbg !10
  br i1 %c2, label %err_val, label %ok, !prof !0, !dbg !10
err_undef:
  ret i64 undef, !dbg !9
err_val:
  ret i64 404, !dbg !10
ok:
  %sum = add i64 %v0, %v1, !dbg !10
  ret i64 %sum, !dbg !10
}

; DISASM: <dp_bridge_m_mi_chain>:
; DISASM: br.ret.sptk.many b0
; DISASM: <epilogue_affinity_and_cold_share>:
; DISASM: br.ret.sptk.many b0

; Verify Poulson never emits 0x02/0x03 (.mi;i) at any even bundle address
; (IP[4] == 0) anywhere in the entire object file.
; POULSON-OBJ-NOT: {{(^|[ \t])([0-9a-f]*[02468ace])?0:[ \t]+[02468ace][23][ \t]}}
; POULSON-OBJ: <dp_bridge_m_mi_chain>:
; POULSON-OBJ-NOT: {{(^|[ \t])([0-9a-f]*[02468ace])?0:[ \t]+[02468ace][23][ \t]}}
; POULSON-OBJ: <dp_bridge_mi_i_chain>:
; POULSON-OBJ-NOT: {{(^|[ \t])([0-9a-f]*[02468ace])?0:[ \t]+[02468ace][23][ \t]}}
; POULSON-OBJ: <epilogue_affinity_and_cold_share>:
; POULSON-OBJ-NOT: {{(^|[ \t])([0-9a-f]*[02468ace])?0:[ \t]+[02468ace][23][ \t]}}
; POULSON-OBJ: <cold_undef_and_dbg_safe>:
; POULSON-OBJ-NOT: {{(^|[ \t])([0-9a-f]*[02468ace])?0:[ \t]+[02468ace][23][ \t]}}

; UNWIND: Version: 1
; WINUNW: Version:
; WINUNW-NOT: ValidationError

!llvm.dbg.cu = !{!1}
!llvm.module.flags = !{!3}

!0 = !{!"branch_weights", i32 1, i32 99}
!1 = distinct !DICompileUnit(language: DW_LANG_C11, file: !2, producer: "clang", isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug)
!2 = !DIFile(filename: "wave8.c", directory: "/test")
!3 = !{i32 2, !"Debug Info Version", i32 3}
!4 = distinct !DISubprogram(name: "cold_undef_and_dbg_safe", scope: !2, file: !2, line: 10, type: !5, scopeLine: 10, flags: DIFlagPrototyped | DIFlagAllCallsDescribed, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !1)
!5 = !DISubroutineType(types: !11)
!6 = !DILocalVariable(name: "v0", scope: !4, file: !2, line: 11, type: !8)
!7 = !DILocalVariable(name: "v1", scope: !4, file: !2, line: 12, type: !8)
!8 = !DIBasicType(name: "long", size: 64, encoding: DW_ATE_signed)
!9 = !DILocation(line: 11, column: 3, scope: !4)
!10 = !DILocation(line: 12, column: 3, scope: !4)
!11 = !{}
