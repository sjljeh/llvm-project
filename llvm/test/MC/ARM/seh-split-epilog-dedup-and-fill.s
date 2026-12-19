# RUN: split-file %s %t.dir
# RUN: llvm-mc -triple=thumbv7-pc-windows-msvc -filetype=obj %t.dir/many_epilogs.s -o %t.many.obj
# RUN: llvm-readobj -u %t.many.obj | FileCheck %s --check-prefix=MANY
# RUN: llvm-mc -triple=thumbv7-pc-windows-msvc -filetype=obj %t.dir/nonabs_fill.s -o %t.fill.obj
# RUN: llvm-readobj -u %t.fill.obj | FileCheck %s --check-prefix=FILL
# RUN: llvm-mc -triple=thumbv7-pc-windows-msvc -filetype=obj %t.dir/huge_data_ep.s -o %t.huge_ep.obj
# RUN: llvm-readobj -u %t.huge_ep.obj | FileCheck %s --check-prefix=HUGE-EP
# RUN: llvm-mc -triple=thumbv7-pc-windows-msvc -filetype=obj %t.dir/huge_insts_ep.s -o %t.huge_insts.obj
# RUN: llvm-readobj -u %t.huge_insts.obj | FileCheck %s --check-prefix=HUGE-INSTS

# MANY: Function: many_epilogs_huge (0x0)
# MANY: EpilogueScopes: 90
# MANY: ByteCodeLength: 4
# MANY: Function: many_epilogs_huge +0x7FFFC (0x7FFFC)
# MANY: Fragment: Yes
# MANY: EpilogueScopes: 0

# FILL: Function: armnt_fill_nonabs2 (0x0)
# FILL: FunctionLength: 16
# FILL: Function: L2 (0x10)
# FILL: FunctionLength: 24
# FILL: Fragment: Yes
# FILL: Function: L2 +0x18 (0x28)
# FILL: FunctionLength: 104
# FILL: EpilogueScopes: 1
# FILL: EpilogueStartIndex: 0

# HUGE-EP: Function: armnt_huge_data_ep (0x0)
# HUGE-EP: FunctionLength: 16
# HUGE-EP: Function: L2_h (0x10)
# HUGE-EP: FunctionLength: 520192
# HUGE-EP: Fragment: Yes
# HUGE-EP: EpilogueScopes: 0
# HUGE-EP: Function: L2_h +0x7F000 (0x7F010)
# HUGE-EP: FunctionLength: 79812
# HUGE-EP: Fragment: Yes
# HUGE-EP: EpilogueScopes: 1
# HUGE-EP: EpilogueStartIndex: 0

# HUGE-INSTS: Function: armnt_huge_insts_ep (0x0)
# HUGE-INSTS: FunctionLength: 504792
# HUGE-INSTS: Fragment: No
# HUGE-INSTS: EpilogueScopes: 0
# HUGE-INSTS: Function: L2_i +0x7B3C8 (0x7B3D8)
# HUGE-INSTS: FunctionLength: 95228
# HUGE-INSTS: Fragment: Yes
# HUGE-INSTS: EpilogueScopes: 1
# HUGE-INSTS: EpilogueStartIndex: 0

#--- many_epilogs.s
.text
.syntax unified
.thumb
.globl many_epilogs_huge
.thumb_func
.seh_proc many_epilogs_huge
many_epilogs_huge:
  push.w {r4, lr}
  .seh_save_regs_w {r4, lr}
  .seh_endprologue
  .rept 90
  .seh_startepilogue
  pop.w {r4, pc}
  .seh_save_regs_w {r4, lr}
  .seh_endepilogue
  .endr
  .space 530000, 0
.seh_endproc

#--- nonabs_fill.s
.text
.syntax unified
.thumb
.globl armnt_fill_nonabs2
.thumb_func
.seh_proc armnt_fill_nonabs2
armnt_fill_nonabs2:
  push.w {r4, lr}
  .seh_save_regs_w {r4, lr}
  .seh_endprologue
L1:
  nop
  .p2align 4
L2:
  .fill (L2 - L1), 2, 0
  .space 100, 0
  .seh_startepilogue
  pop.w {r4, pc}
  .seh_save_regs_w {r4, lr}
  .seh_endepilogue
.seh_endproc

#--- huge_data_ep.s
.text
.syntax unified
.thumb
.globl armnt_huge_data_ep
.thumb_func
.seh_proc armnt_huge_data_ep
armnt_huge_data_ep:
  push.w {r4, lr}
  .seh_save_regs_w {r4, lr}
  .seh_endprologue
L1_h:
  nop
  .p2align 4
L2_h:
  .space 600000, 0
  .seh_startepilogue
  pop.w {r4, pc}
  .seh_save_regs_w {r4, lr}
  .seh_endepilogue
.seh_endproc

#--- huge_insts_ep.s
.text
.syntax unified
.thumb
.globl armnt_huge_insts_ep
.thumb_func
.seh_proc armnt_huge_insts_ep
armnt_huge_insts_ep:
  push.w {r4, lr}
  .seh_save_regs_w {r4, lr}
  .seh_endprologue
  nop
  .p2align 4
L2_i:
  .rept 150000
  nop.w
  .endr
  .seh_startepilogue
  pop.w {r4, pc}
  .seh_save_regs_w {r4, lr}
  .seh_endepilogue
.seh_endproc
