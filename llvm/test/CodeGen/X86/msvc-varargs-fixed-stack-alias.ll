; RUN: llc -mtriple=x86_64-pc-windows-msvc -stop-after=finalize-isel < %s | FileCheck %s --check-prefix=MIR64
; RUN: llc -mtriple=i686-pc-windows-msvc -stop-after=finalize-isel < %s | FileCheck %s --check-prefix=MIR32
; RUN: llc -mtriple=x86_64-pc-windows-msvc < %s | FileCheck %s --check-prefix=ASM64
; RUN: llc -mtriple=i686-pc-windows-msvc < %s | FileCheck %s --check-prefix=ASM32
; RUN: llc -mtriple=x86_64-w64-windows-gnu -stop-after=finalize-isel < %s | FileCheck %s --check-prefix=MINGW64

declare void @llvm.va_start.p0(ptr)

; Verify fixed incoming argument slots and varargs slots in MSVC variadic
; functions are marked mutable and aliased so that loads of incoming stack
; parameters cannot be reordered past stores through va_start-relative pointers,
; while non-MSVC targets (e.g. MinGW) and non-MSVC CCs stay immutable.

define i32 @mutate_5th(i32 %a, i32 %b, i32 %c, i32 %d, i32 %e, ...) {
; MIR64-LABEL: name: mutate_5th
; MIR64: fixedStack:
; MIR64-DAG: isImmutable: false, isAliased: true
; MIR64-NOT: isImmutable: true
;
; MINGW64-LABEL: name: mutate_5th
; MINGW64: fixedStack:
; MINGW64-DAG: isImmutable: true, isAliased: false
;
; MIR32-LABEL: name: mutate_5th
; MIR32: fixedStack:
; MIR32-DAG: isImmutable: false, isAliased: true
; MIR32-NOT: isImmutable: true
;
; ASM64-LABEL: mutate_5th:
; ASM64: {{(movl|addl)}} 48(%rsp), %e{{[a-z0-9]+}}
; ASM64: movl $500, 48(%rsp)
;
; ASM32-LABEL: _mutate_5th:
; ASM32: addl 20(%ebp), %eax
; ASM32: movl $500, 20(%ebp)
entry:
  %ap = alloca ptr, align 8
  call void @llvm.va_start.p0(ptr %ap)
  %va = load ptr, ptr %ap, align 8
  %e_slot = getelementptr i8, ptr %va, i64 -8
  store i32 500, ptr %e_slot, align 4
  %v1 = load i32, ptr %va, align 4
  %s1 = add i32 %a, %b
  %s2 = add i32 %s1, %c
  %s3 = add i32 %s2, %d
  %s4 = add i32 %s3, %e
  %s5 = add i32 %s4, %v1
  ret i32 %s5
}

define i32 @read_second_vararg(i32 %x, ...) {
; MIR64-LABEL: name: read_second_vararg
; MIR64: fixedStack:
; MIR64: isImmutable: false, isAliased: true
;
; ASM64-LABEL: read_second_vararg:
; ASM64: movq %r8, {{[0-9]+}}(%rsp)
; ASM64: addl {{[0-9]+}}(%rsp), %eax
entry:
  %ap = alloca ptr, align 8
  call void @llvm.va_start.p0(ptr %ap)
  %va = load ptr, ptr %ap, align 8
  %v2_ptr = getelementptr i8, ptr %va, i64 8
  %v2 = load i32, ptr %v2_ptr, align 4
  %sum = add i32 %x, %v2
  ret i32 %sum
}
