; RUN: llc -mtriple=ia64-pc-windows-msvc -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=ASM
; RUN: llc -mtriple=ia64-pc-windows-msvc -O2 -filetype=obj -verify-machineinstrs < %s -o %t.obj
; RUN: llvm-readobj --file-headers --relocations %t.obj | FileCheck %s --check-prefix=OBJ
; RUN: llc -mtriple=ia64-pc-windows-msvc -O2 -function-sections -filetype=obj -verify-machineinstrs < %s -o %t.sections.obj
; RUN: llvm-readobj --file-headers --relocations %t.sections.obj | FileCheck %s --check-prefix=OBJ
; RUN: llc -mtriple=ia64-unknown-linux-gnu -O2 -filetype=obj -verify-machineinstrs < %s -o %t.elf

; Windows IA-64 has separate function-descriptor and dot-prefixed code symbols.
; Local C function names must not turn into the existing .data/.text section
; symbols. Address-taking and direct calls must agree on the private names.
@callback = global ptr @data, align 8
@callback2 = global ptr @text, align 8

; ASM: .[[DATA:\$Lia64_func[0-9]+]]:
; ASM: .proc .[[DATA]]
define internal i64 @data(i64 %x) noinline nounwind {
  %r = add i64 %x, 1
  ret i64 %r
}

; ASM: .[[TEXT:\$Lia64_func[0-9]+]]:
; ASM: .proc .[[TEXT]]
define internal i64 @text(i64 %x) noinline nounwind {
  %r = add i64 %x, 2
  ret i64 %r
}

; ASM-LABEL: .call_data:
; ASM: br.call.sptk.many b0 = .[[DATA]]
; ASM: br.call.sptk.many b0 = .[[TEXT]]
define i64 @call_data(i64 %x) nounwind {
  %r = call i64 @data(i64 %x)
  %s = call i64 @text(i64 %r)
  ret i64 %s
}

; OBJ: Format: COFF-IA64
; OBJ: IMAGE_REL_IA64_DIR64 .$Lia64_func
; OBJ: IMAGE_REL_IA64_DIR64 _gp
