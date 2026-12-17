; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 -filetype=obj %s -o %t.obj
; RUN: llvm-readobj --unwind -S %t.obj | FileCheck %s --check-prefix=OBJ
; RUN: llc -mtriple=ia64-pc-windows-msvc -mcpu=itanium2 -O2 %s -o %t.s
; RUN: llvm-ias -N so -F COFF32_PLUS %t.s -o %t.ias.obj
; RUN: llvm-readobj --unwind %t.ias.obj | FileCheck %s --check-prefix=UNW

; Verify Windows IA-64 COFF unwind descriptors emit P7:spill_base + P1/P5/P6
; masks (never unsupported X1-X4 descriptors) across GR/FR/BR spills and
; variadic frames, and verify .tls$ carries IMAGE_SCN_GPREL.

@tls_var = thread_local global i32 7, align 4

declare void @ext_call(ptr)
declare void @llvm.va_start(ptr)
declare void @llvm.va_end(ptr)

; 1. Simultaneous FR + BR + GR spills -> P7:spill_base(pspoff=4) + P1 + P5.
define void @all_csr_spills() nounwind {
entry:
  call void asm sideeffect "", "~{r4},~{r5},~{r6},~{r7},~{f2},~{f5},~{f16},~{f31},~{b1},~{b3},~{b5},~{memory}"()
  ret void
}

; 2. Variadic function with dynamic alloca (r7 FP) -> 16B-aligned spill_base
;    (pspoff=16, never truncated by RtlVirtualUnwind) + P6:gr_mem([r7]).
define i32 @varargs_with_fp(i32 %n, ...) nounwind {
entry:
  %ap = alloca ptr, align 8
  call void @llvm.va_start(ptr %ap)
  %buf = alloca i32, i32 %n, align 4
  store i32 %n, ptr %buf, align 4
  call void @ext_call(ptr %buf)
  call void @llvm.va_end(ptr %ap)
  %v = load i32, ptr @tls_var, align 4
  ret i32 %v
}

; OBJ:      Name: .tls$
; OBJ:      Characteristics [
; OBJ:        IMAGE_SCN_GPREL (0x8000)
; OBJ:      ]
; OBJ:      UnwindInformation [
; OBJ:        P7: spill_base(pspoff=4)
; OBJ-NEXT:   P1: br_mem(brmask=[b1,b3,b5])
; OBJ-NEXT:   P5: frgr_mem(grmask=[r4,r5,r6,r7], frmask=[f2,f5,f16,f31])
; OBJ:        P7: spill_base(pspoff=16)
; OBJ-NEXT:   P6: gr_mem(grmask=[r7])
; OBJ-NOT:    X1:
; OBJ-NOT:    X2:
; OBJ-NOT:    X3:
; OBJ-NOT:    X4:

; UNW:      UnwindInformation [
; UNW:        P7: spill_base(pspoff=4)
; UNW-NEXT:   P1: br_mem(brmask=[b1,b3,b5])
; UNW-NEXT:   P5: frgr_mem(grmask=[r4,r5,r6,r7], frmask=[f2,f5,f16,f31])
; UNW:        P7: spill_base(pspoff=16)
; UNW-NEXT:   P6: gr_mem(grmask=[r7])
; UNW-NOT:    X1:
; UNW-NOT:    X2:
; UNW-NOT:    X3:
; UNW-NOT:    X4:
