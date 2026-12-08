; RUN: llvm-ml -filetype=s %s /Fo - | FileCheck %s
; RUN: llvm-ml64 -filetype=s %s /Fo - | FileCheck %s
; RUN: llvm-ml %s /Fo %t32.obj
; RUN: llvm-readobj --symbols --relocations --expand-relocs %t32.obj | FileCheck %s --check-prefix=OBJ --implicit-check-not="Name: local_label"
; RUN: llvm-ml64 %s /Fo %t64.obj
; RUN: llvm-readobj --symbols --relocations --expand-relocs %t64.obj | FileCheck %s --check-prefix=OBJ --implicit-check-not="Name: local_label"

.code

first PROC
local_label:
  mov eax, 1
  jmp local_label
  call second
  call ext_fn
first ENDP

second PROC
local_label:
  mov eax, 2
  jmp local_label
second ENDP

global_label::
  ret

; CHECK-LABEL: first:
; CHECK: local_label:
; CHECK: mov eax, 1
; CHECK: jmp local_label
; CHECK: call second
; CHECK: call ext_fn
; CHECK-LABEL: second:
; CHECK: local_label:
; CHECK: mov eax, 2
; CHECK: jmp local_label
; CHECK-LABEL: global_label:
; CHECK: ret

; OBJ: Relocations [
; OBJ:   Symbol: ext_fn
; OBJ: ]
; OBJ: Symbols [
; OBJ-NOT: Name: local_label
; OBJ:   Name: first
; OBJ:   StorageClass: External
; OBJ:   Name: second
; OBJ:   StorageClass: External
; OBJ-NOT: Name: second
; OBJ:   Name: ext_fn
; OBJ:   Section: IMAGE_SYM_UNDEFINED
; OBJ:   StorageClass: External
; OBJ-NOT: Name: ext_fn
; OBJ: ]

END
