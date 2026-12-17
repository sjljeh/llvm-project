; RUN: llc -mtriple=riscv64-pc-windows-msvc -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=riscv64-pc-windows-msvc -filetype=obj < %s | llvm-readobj --relocs - | FileCheck %s --check-prefix=OBJ
; RUN: llc -mtriple=riscv64-pc-windows-msvc -filetype=obj < %s | llvm-objdump -d -M no-aliases --mattr=+zicfiss,+zcmop - | FileCheck %s --check-prefix=DISASM

declare void @use_ptr(ptr)

; Windows {PrevFp, SavedRa} frame record: [fp + 0] = PrevFp, [fp + 8] = SavedRa.
define void @test_frame_record() "frame-pointer"="all" {
; CHECK-LABEL: test_frame_record:
; CHECK:         addi sp, sp, -16
; CHECK:         sd ra, 8(sp)
; CHECK:         sd s0, 0(sp)
; CHECK:         mv s0, sp
; CHECK:         call use_ptr
; CHECK:         ld ra, 8(sp)
; CHECK:         ld s0, 0(sp)
; CHECK:         addi sp, sp, 16
; CHECK:         ret
  call void @use_ptr(ptr null)
  ret void
}

; Split-SP large frame (> 4096 B) with CSRs: small CSR adjust first, then
; __chkstk with byte count in t1 (x6), alternate link t0 (x5), and sub sp, sp, t1.
define void @test_large_frame_split_sp() "frame-pointer"="all" {
; CHECK-LABEL: test_large_frame_split_sp:
; CHECK:         addi sp, sp, -16
; CHECK:         sd ra, 8(sp)
; CHECK:         sd s0, 0(sp)
; CHECK:         mv s0, sp
; CHECK:         lui t1, 2
; CHECK:         call t0, __chkstk
; CHECK:         sub sp, sp, t1
; CHECK:         call use_ptr
; CHECK:         sh3add sp, {{.*}}, sp
; CHECK:         ld ra, 8(sp)
; CHECK:         ld s0, 0(sp)
; CHECK:         addi sp, sp, 16
; CHECK:         ret
  %buf = alloca [8192 x i8], align 16
  call void @use_ptr(ptr %buf)
  ret void
}

; Leaf large frame (> 4096 B) without CSRs still probes via __chkstk without
; spilling ra because __chkstk links in t0 (x5).
define i8 @test_leaf_large_frame(i64 %idx) {
; CHECK-LABEL: test_leaf_large_frame:
; CHECK-NOT:     sd ra,
; CHECK:         lui t1, 2
; CHECK:         call t0, __chkstk
; CHECK:         sub sp, sp, t1
; CHECK:         ret
  %buf = alloca [8192 x i8], align 16
  %p = getelementptr i8, ptr %buf, i64 %idx
  store volatile i8 7, ptr %p
  %v = load volatile i8, ptr %p
  ret i8 %v
}

; Dynamic alloca lowers to __chkstk (t1 = byte count, call t0, __chkstk, sub sp, sp, t1).
define void @test_dynamic_alloca(i64 %n) {
; CHECK-LABEL: test_dynamic_alloca:
; CHECK:         call t0, __chkstk
; CHECK-NEXT:    sub sp, sp, t1
; CHECK:         call use_ptr
  %buf = alloca i8, i64 %n, align 16
  call void @use_ptr(ptr %buf)
  ret void
}

; llvm.debugtrap emits strictly 2-byte c.ebreak (0x9002, verified in DISASM).
define void @test_debugtrap() {
; CHECK-LABEL: test_debugtrap:
; CHECK:       # %bb.0:
; CHECK-NEXT:    ebreak
; CHECK-NEXT:    ret
  call void @llvm.debugtrap()
  ret void
}

; llvm.sponentry returns sp_entry (CFA = fp + 16 = sp + 16 when chained with no varargs).
define ptr @test_sponentry() "frame-pointer"="all" {
; CHECK-LABEL: test_sponentry:
; CHECK:         addi a0, {{s0|sp}}, 16
; CHECK:         ret
  %sp = call ptr @llvm.sponentry.p0()
  ret ptr %sp
}

; Zicfiss verified epilogue (Spec §6.3, A3):
;   Prologue: c.sspush ra (0x6081)
;   Epilogue: ld/c.ldsp t0, ...; c.sspopchk t0 (0x6281); c.jr t0 (0x8282)
;   NEVER c.sspopchk t0; c.jr ra!
define void @test_zicfiss_epilogue() #0 {
; CHECK-LABEL: test_zicfiss_epilogue:
; CHECK:         sspush ra
; CHECK:         call use_ptr
; CHECK:         ld t0, 8(sp)
; CHECK:         sspopchk t0
; CHECK:         jr t0
  call void @use_ptr(ptr null)
  ret void
}

; Asymmetric c.addi16sp check: 512 B prologue compresses to 2-byte c.addi16sp sp, -512,
; while +512 epilogue MUST stay 4-byte addi sp, sp, 512!
define void @test_addi16sp_512() {
; CHECK-LABEL: test_addi16sp_512:
; CHECK:         addi sp, sp, -512
; CHECK:         addi sp, sp, 512
  %buf = alloca [496 x i8], align 16
  call void @use_ptr(ptr %buf)
  ret void
}

attributes #0 = { "target-features"="+zicfiss,+zcmop" "hw-shadow-stack" }

; OBJ: IMAGE_REL_RISCV64_CALL __chkstk

; DISASM-LABEL: <test_debugtrap>:
; DISASM:         9002          c.ebreak
; DISASM-LABEL: <test_zicfiss_epilogue>:
; DISASM:         6081          c.sspush ra
; DISASM:         6281          c.sspopchk t0
; DISASM-NEXT:    8282          c.jr t0
; DISASM-LABEL: <test_addi16sp_512>:
; DISASM:         c.addi16sp sp, -0x200
; DISASM:         addi sp, sp, 0x200

declare void @llvm.debugtrap()
declare ptr @llvm.sponentry.p0()
