; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -verify-machineinstrs < %s | FileCheck --check-prefixes=CHECK,WIN %s
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck --check-prefixes=CHECK,WIN %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -verify-machineinstrs < %s | FileCheck --check-prefixes=CHECK,ELF %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s | FileCheck --check-prefixes=CHECK,ELF %s
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O0 -verify-machineinstrs < %s -o /dev/null
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O0 -verify-machineinstrs < %s -o /dev/null
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s -o %t.win.s
; RUN: llvm-ias -N so -F COFF32_PLUS -X explicit -o %t.win.o %t.win.s
; RUN: llvm-readobj --relocations --unwind %t.win.o | FileCheck --check-prefix=WINOBJ %s
; RUN: llc -mtriple=ia64-unknown-linux-gnu -mcpu=itanium2 -O2 -enable-new-pm -verify-machineinstrs < %s -o %t.elf.s
; RUN: llvm-ias -N so -F ELF64 -X explicit -o %t.elf.o %t.elf.s
; RUN: llvm-readobj --relocations --unwind %t.elf.o | FileCheck --check-prefix=ELFOBJ %s

declare i64 @ext_helper(i64)

; 1. Mutually-exclusive predicated def + killed use bundled together without
;    corrupting BUNDLE header dead-def liveness under -verify-machineinstrs.
define i64 @test_predicated_mutex_kill(i1 %cond, ptr %p, i64 %a, i64 %b) {
; CHECK-LABEL: test_predicated_mutex_kill:
; CHECK:       br.ret.sptk.many b0
entry:
  br i1 %cond, label %then, label %else

then:
  %ld = load i8, ptr %p, align 1
  %ext = zext i8 %ld to i64
  %shl = shl i64 %ext, 8
  %res1 = or i64 %shl, %a
  br label %merge

else:
  %res2 = or i64 %a, %b
  br label %merge

merge:
  %out = phi i64 [ %res1, %then ], [ %res2, %else ]
  ret i64 %out
}

; 2. -O0 transparent dead IMPLICIT_DEF followed by real def + store.
define void @test_o0_implicit_def_store(i1 %cond, ptr %dst, i64 %v) {
; CHECK-LABEL: test_o0_implicit_def_store:
; CHECK:       st8
entry:
  br i1 %cond, label %take, label %skip

take:
  %x = add i64 %v, 17
  br label %join

skip:
  br label %join

join:
  %phi = phi i64 [ %x, %take ], [ undef, %skip ]
  %final = xor i64 %phi, 255
  store i64 %final, ptr %dst, align 8
  ret void
}

; 3. NPM MachinePipelinerPass must abandon lazily computed SSA LiveIntervals so
;    RAGreedy preserves live values across indirect br.call using stacked regs.
define i64 @test_npm_indirect_call_live_regs(ptr %fp, i64 %x, i64 %y, i64 %z) {
; CHECK-LABEL: test_npm_indirect_call_live_regs:
; CHECK:       alloc
; CHECK:       br.call.sptk.many b0 = b6
; CHECK:       br.ret.sptk.many b0
entry:
  %c1 = icmp sgt i64 %x, %y
  %s1 = add i64 %x, %z
  %s2 = xor i64 %y, %z
  %r = call i64 %fp(i64 %x)
  %sel = select i1 %c1, i64 %s1, i64 %s2
  %sum = add i64 %r, %sel
  ret i64 %sum
}

; 4. Jump tables emit 4-byte @gprel(.LBB...) entries in .rdata / .rodata
;    (never inline inside .text), and add gp (r1) to the sign-extended offset.
define i64 @test_switch_jumptable(i32 %k, i64 %a) {
; WIN-LABEL: .test_switch_jumptable:
; WIN:       ld4
; WIN:       sxt4
; WIN:       add {{r[0-9]+}} = {{(r[0-9]+, r1|r1, r[0-9]+)}}
; WIN:       br.cond.sptk.few b6
; WIN-NOT:   .LJTI{{[0-9]+}}_{{[0-9]+}}:
; WIN:       .section .rdata,"dr"
; WIN:       .LJTI{{[0-9]+}}_{{[0-9]+}}:
; WIN:       .long @gprel($LBB
; WIN:       .text
; WIN:       .endp .test_switch_jumptable
;
; ELF-LABEL: test_switch_jumptable:
; ELF:       ld4
; ELF:       sxt4
; ELF:       add {{r[0-9]+}} = {{(r[0-9]+, r1|r1, r[0-9]+)}}
; ELF:       br.cond.sptk.few b6
; ELF-NOT:   .LJTI{{[0-9]+}}_{{[0-9]+}}:
; ELF:       .endp test_switch_jumptable
; ELF:       .section .rodata,"a",@progbits
; ELF:       .LJTI{{[0-9]+}}_{{[0-9]+}}:
; ELF:       .long @gprel(.LBB
entry:
  switch i32 %k, label %sw.default [
    i32 0, label %sw.bb0
    i32 1, label %sw.bb1
    i32 2, label %sw.bb2
    i32 3, label %sw.bb3
    i32 4, label %sw.bb4
    i32 5, label %sw.bb5
    i32 6, label %sw.bb6
    i32 7, label %sw.bb7
  ]

sw.bb0:
  %v0 = add i64 %a, 11
  br label %sw.epilog
sw.bb1:
  %v1 = mul i64 %a, 3
  br label %sw.epilog
sw.bb2:
  %v2 = xor i64 %a, 29
  br label %sw.epilog
sw.bb3:
  %v3 = sub i64 %a, 7
  br label %sw.epilog
sw.bb4:
  %v4 = shl i64 %a, 2
  br label %sw.epilog
sw.bb5:
  %v5 = ashr i64 %a, 1
  br label %sw.epilog
sw.bb6:
  %v6 = or i64 %a, 65
  br label %sw.epilog
sw.bb7:
  %v7 = and i64 %a, 1023
  br label %sw.epilog
sw.default:
  br label %sw.epilog

sw.epilog:
  %res = phi i64 [ %v0, %sw.bb0 ], [ %v1, %sw.bb1 ], [ %v2, %sw.bb2 ],
                 [ %v3, %sw.bb3 ], [ %v4, %sw.bb4 ], [ %v5, %sw.bb5 ],
                 [ %v6, %sw.bb6 ], [ %v7, %sw.bb7 ], [ 0, %sw.default ]
  ret i64 %res
}

; Jump table dispatch after an external call must preserve/restore gp (r1).
define i64 @test_switch_jumptable_after_call(i32 %k, i64 %a) {
; CHECK-LABEL: test_switch_jumptable_after_call:
; CHECK:       br.call
; CHECK:       mov r1 = r{{[0-9]+}}
; CHECK:       add {{r[0-9]+}} = {{(r[0-9]+, r1|r1, r[0-9]+)}}
; CHECK:       br.cond.sptk.few b6
entry:
  %v = call i64 @ext_helper(i64 %a)
  switch i32 %k, label %sw.def [
    i32 0, label %b0
    i32 1, label %b1
    i32 2, label %b2
    i32 3, label %b3
    i32 4, label %b4
    i32 5, label %b5
  ]

b0:
  %r0 = add i64 %v, 11
  ret i64 %r0
b1:
  %r1 = mul i64 %v, 3
  ret i64 %r1
b2:
  %r2 = xor i64 %v, 29
  ret i64 %r2
b3:
  %r3 = sub i64 %v, 7
  ret i64 %r3
b4:
  %r4 = shl i64 %v, 2
  ret i64 %r4
b5:
  %r5 = ashr i64 %v, 1
  ret i64 %r5
sw.def:
  ret i64 %v
}

; 5. Shrink-wrapped function with a pre-prologue diamond merged by IfConverter
;    must keep b0 live-in across pre-prologue paths and emit valid SCRA unwind.
define i64 @test_shrinkwrap_pre_diamond(i64 %a, i64 %b, i64 %c) {
; CHECK-LABEL: test_shrinkwrap_pre_diamond:
; CHECK:       .prologue
; CHECK:       alloc
; CHECK:       br.call
; CHECK:       br.ret.sptk.many b0
entry:
  %cmp0 = icmp eq i64 %a, 0
  br i1 %cmp0, label %early, label %diamond

diamond:
  %cmp1 = icmp sgt i64 %b, 0
  br i1 %cmp1, label %d.true, label %d.false

d.true:
  %t = add i64 %b, %c
  br label %call.blk

d.false:
  %f = sub i64 %c, %b
  br label %call.blk

call.blk:
  %arg = phi i64 [ %t, %d.true ], [ %f, %d.false ]
  %res = call i64 @ext_helper(i64 %arg)
  ret i64 %res

early:
  ret i64 %c
}

; WINOBJ:     Section ({{[0-9]+}}) .rdata
; WINOBJ:     IMAGE_REL_IA64_GPREL32
; WINOBJ-NOT: ValidationError
;
; ELFOBJ:     Section ({{[0-9]+}}) .rela.rodata
; ELFOBJ:     R_IA_64_GPREL32LSB
; ELFOBJ-NOT: ValidationError
