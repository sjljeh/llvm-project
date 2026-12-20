; RUN: llc -mtriple=i686-pc-windows-msvc -O0 < %s | FileCheck %s

%struct.Context = type { i32, i32, i32, i32, i32, i32, i32, i16, i16, i16, i16, i16, i16, i32 }

declare void @use_ctx(ptr)

; Verify that 13 indirect memory operands derived from constant-offset GEPs of
; a static alloca fold into frame offsets at -O0 instead of exhausting x86 GPRs.
; CHECK-LABEL: _test_capture:
; CHECK: movl %eax,
; CHECK: movw %gs,
; CHECK: pushfl
; CHECK: popl
define void @test_capture() {
entry:
  %ctx = alloca %struct.Context, align 4
  %eax = getelementptr inbounds nuw i8, ptr %ctx, i32 4
  %ecx = getelementptr inbounds nuw i8, ptr %ctx, i32 8
  %edx = getelementptr inbounds nuw i8, ptr %ctx, i32 12
  %ebx = getelementptr inbounds nuw i8, ptr %ctx, i32 16
  %esi = getelementptr inbounds nuw i8, ptr %ctx, i32 20
  %edi = getelementptr inbounds nuw i8, ptr %ctx, i32 24
  %ss = getelementptr inbounds nuw i8, ptr %ctx, i32 28
  %cs = getelementptr inbounds nuw i8, ptr %ctx, i32 30
  %ds = getelementptr inbounds nuw i8, ptr %ctx, i32 32
  %es = getelementptr inbounds nuw i8, ptr %ctx, i32 34
  %fs = getelementptr inbounds nuw i8, ptr %ctx, i32 36
  %gs = getelementptr inbounds nuw i8, ptr %ctx, i32 38
  %eflags = getelementptr inbounds nuw i8, ptr %ctx, i32 40
  call void asm sideeffect inteldialect "mov dword ptr $0, eax\0A\09mov dword ptr $1, ecx\0A\09mov dword ptr $2, edx\0A\09mov dword ptr $3, ebx\0A\09mov dword ptr $4, esi\0A\09mov dword ptr $5, edi\0A\09mov word ptr $6, ss\0A\09mov word ptr $7, cs\0A\09mov word ptr $8, ds\0A\09mov word ptr $9, es\0A\09mov word ptr $10, fs\0A\09mov word ptr $11, gs\0A\09pushfd\0A\09pop $12", "=*m,=*m,=*m,=*m,=*m,=*m,=*m,=*m,=*m,=*m,=*m,=*m,=*m,~{esp},~{dirflag},~{fpsr},~{flags}"(ptr elementtype(i32) %eax, ptr elementtype(i32) %ecx, ptr elementtype(i32) %edx, ptr elementtype(i32) %ebx, ptr elementtype(i32) %esi, ptr elementtype(i32) %edi, ptr elementtype(i16) %ss, ptr elementtype(i16) %cs, ptr elementtype(i16) %ds, ptr elementtype(i16) %es, ptr elementtype(i16) %fs, ptr elementtype(i16) %gs, ptr elementtype(i32) %eflags)
  call void @use_ctx(ptr %ctx)
  ret void
}
