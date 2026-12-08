# RUN: split-file %s %t
# RUN: not llvm-mc -triple riscv64-w64-windows-gnu -mattr=+c -filetype=obj %t/cfa.s -o /dev/null 2>&1 | FileCheck %s --check-prefix=CFA
# RUN: not llvm-mc -triple riscv64-w64-windows-gnu -mattr=+c -filetype=obj %t/save.s -o /dev/null 2>&1 | FileCheck %s --check-prefix=SAVE
# RUN: not llvm-mc -triple riscv64-w64-windows-gnu -mattr=+c -filetype=obj %t/duplicate.s -o /dev/null 2>&1 | FileCheck %s --check-prefix=DUPLICATE
# RUN: not llvm-mc -triple riscv64-w64-windows-gnu -mattr=+c -filetype=obj %t/body_rule.s -o /dev/null 2>&1 | FileCheck %s --check-prefix=BODY
# RUN: not llvm-mc -triple riscv64-w64-windows-gnu -mattr=+c -filetype=obj %t/dup_after_call.s -o /dev/null 2>&1 | FileCheck %s --check-prefix=DUPCALL
# RUN: not llvm-mc -triple riscv64-w64-windows-gnu -mattr=+c -filetype=obj %t/x64_ops.s -o /dev/null 2>&1 | FileCheck %s --check-prefix=X64
# RUN: not llvm-mc -triple riscv64-w64-windows-gnu -mattr=+c -filetype=obj %t/no_handler.s -o /dev/null 2>&1 | FileCheck %s --check-prefix=NOHANDLER
# RUN: not llvm-mc -triple riscv64-w64-windows-gnu -mattr=+c -filetype=obj %t/dup_estab.s -o /dev/null 2>&1 | FileCheck %s --check-prefix=DUPESTAB
# CFA: SET_CFA names an invalid base register
# SAVE: SAVE_GPR offset is not eight-byte aligned
# DUPLICATE: two state transitions conflict at the same code offset
# BODY: RVUW state rule outside the prologue and epilogues of bad
# DUPCALL: two state transitions conflict at the same code offset
# X64: '.seh_stackalloc' does not apply to RISC-V64 RVUW
# X64: '.seh_unwindv2start' does not apply to RISC-V64 RVUW
# NOHANDLER: '.seh_handlerdata' requires '.seh_handler' in bad
# DUPESTAB: duplicate '.seh_establisher' in bad

#--- cfa.s
.text
.seh_proc bad
bad:
addi sp, sp, -16
.seh_set_cfa x3, 16
.seh_endprologue
ret
.seh_endproc

#--- save.s
.text
.seh_proc bad
bad:
addi sp, sp, -16
.seh_set_cfa x2, 16
sd ra, 8(sp)
.seh_save_gpr x1, -7
.seh_endprologue
ret
.seh_endproc

#--- duplicate.s
.text
.seh_proc bad
bad:
addi sp, sp, -16
.seh_set_cfa x2, 16
.seh_set_cfa x2, 16
.seh_endprologue
ret
.seh_endproc

#--- body_rule.s
.text
.seh_proc bad
bad:
addi sp, sp, -16
.seh_set_cfa x2, 16
.seh_endprologue
nop
.seh_set_cfa x2, 32
ret
.seh_endproc

#--- dup_after_call.s
.text
.seh_proc bad
bad:
call t0, __chkstk
.seh_set_cfa x2, 4096
.seh_set_cfa x2, 4096
.seh_endprologue
ret
.seh_endproc

#--- x64_ops.s
.text
.seh_proc bad
bad:
.seh_stackalloc 16
.seh_unwindv2start
.seh_endprologue
ret
.seh_endproc

#--- no_handler.s
.text
.seh_proc bad
bad:
.seh_endprologue
ret
.seh_handlerdata
.long 0
.text
.seh_endproc

#--- dup_estab.s
.text
.seh_proc bad
bad:
.seh_establisher s0, 0
.seh_establisher s1, 0
.seh_endprologue
ret
.seh_endproc
