; RUN: not llvm-ml64 /unwindv3 -filetype=s %s /Fo - 2>&1 | FileCheck %s
; RUN: not llvm-ml64 /unwindv3 %s /Fo %t.obj 2>&1 | FileCheck %s

.code

bad_regs PROC FRAME
  sub rsp, 32
  .allocstack 32
  .setframe r16, 0
; CHECK: :[[#@LINE-1]]:13: error: frame register must fit in 4 bits (r16-r31 unsupported)
  .savexmm128 xmm16, 0
; CHECK: :[[#@LINE-1]]:15: error: saved XMM register must fit in 4 bits (xmm16-xmm31 unsupported)
  .endprolog
  .beginepilog
  .restorexmm128 xmm31, 0
; CHECK: :[[#@LINE-1]]:18: error: saved XMM register must fit in 4 bits (xmm16-xmm31 unsupported)
  .unsetframe r31, 0
; CHECK: :[[#@LINE-1]]:15: error: frame register must fit in 4 bits (r16-r31 unsupported)
  .freestack 32
  add rsp, 32
  .endepilog
  ret
bad_regs ENDP

END
