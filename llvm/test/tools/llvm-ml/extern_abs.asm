; RUN: llvm-ml64 %s /Fo %t.obj
; RUN: llvm-readobj --symbols %t.obj | FileCheck %s
; RUN: llvm-objdump -dr --x86-asm-syntax=intel %t.obj | FileCheck %s --check-prefix=DISASM

EXTERN Target:ABS
ALIAS <Alias> = <Target>

.code
test_abs PROC
  mov eax, Target
  mov rax, Target
  add eax, Target
  mov eax, dword ptr [Target]
  ret
test_abs ENDP

; CHECK:      Name: Target
; CHECK:      StorageClass: External
; CHECK:      Name: Alias
; CHECK:      StorageClass: WeakExternal
; CHECK:      AuxWeakExternal {
; CHECK-NEXT:   Linked: Target
; CHECK-NEXT:   Search: Alias

; DISASM-LABEL: <test_abs>:
; DISASM-NEXT:  b8 00 00 00 00            mov eax, 0x0
; DISASM-NEXT:    IMAGE_REL_AMD64_ADDR32 Target
; DISASM-NEXT:  48 c7 c0 00 00 00 00      mov rax, 0x0
; DISASM-NEXT:    IMAGE_REL_AMD64_ADDR32 Target
; DISASM-NEXT:  81 c0 00 00 00 00         add eax, 0x0
; DISASM-NEXT:    IMAGE_REL_AMD64_ADDR32 Target
; DISASM-NEXT:  8b 04 25 00 00 00 00      mov eax, dword ptr [0x0]
; DISASM-NEXT:    IMAGE_REL_AMD64_ADDR32 Target
; DISASM-NEXT:  c3                        ret

END
