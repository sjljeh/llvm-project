; RUN: llvm-ml -filetype=s %s /Fo - | FileCheck %s
; RUN: llvm-ml -filetype=obj %s /Fo - | llvm-readobj --relocations - | FileCheck %s --check-prefix=RELOC

.386p
.model flat

.code
mov eax, eax
target:
push offset target
end

; CHECK-NOT: 386p
; CHECK-NOT: model
; CHECK-NOT: flat

; RELOC: IMAGE_REL_I386_DIR32
