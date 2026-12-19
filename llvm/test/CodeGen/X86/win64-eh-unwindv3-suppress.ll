; RUN: not llc -mtriple=x86_64-pc-windows-msvc -o - %s 2>&1 | FileCheck %s
; RUN: not llc -mtriple=x86_64-pc-windows-msvc -filetype=obj -o %t.obj %s 2>&1 | FileCheck %s --check-prefix=OBJ

; When X86WinEHUnwindV3 suppresses WinCFI due to prolog op overflow, it must
; also erase SEH_UnwindVersion so AsmPrinter does not emit a bare
; .seh_unwindversion outside .seh_proc (which crashes MCStreamer in object mode).

; CHECK: error: {{.*}}: number of unwind v3 prolog operations required ({{[0-9]+}}) exceeds limit (31) in function 'test_v3_suppress'
; CHECK-NOT: .seh_proc
; CHECK-NOT: .seh_unwindversion

; OBJ: error: {{.*}}: number of unwind v3 prolog operations required ({{[0-9]+}}) exceeds limit (31) in function 'test_v3_suppress'

declare void @ext()

define preserve_allcc void @test_v3_suppress() "frame-pointer"="all" "target-features"="+egpr" {
  call void asm sideeffect "", "~{rax},~{rbx},~{rcx},~{rdx},~{rsi},~{rdi},~{rbp},~{r8},~{r9},~{r10},~{r11},~{r12},~{r13},~{r14},~{r15},~{r16},~{r17},~{r18},~{r19},~{r20},~{r21},~{r22},~{r23},~{r24},~{r25},~{r26},~{r27},~{r28},~{r29},~{r30},~{r31},~{xmm0},~{xmm1},~{xmm2},~{xmm3},~{xmm4},~{xmm5},~{xmm6},~{xmm7},~{xmm8},~{xmm9},~{xmm10},~{xmm11},~{xmm12},~{xmm13},~{xmm14},~{xmm15}"()
  call void @ext()
  ret void
}
