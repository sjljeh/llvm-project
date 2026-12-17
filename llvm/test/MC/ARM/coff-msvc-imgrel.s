@ RUN: llvm-mc -triple=thumbv7-pc-windows-msvc -filetype=asm %s | FileCheck %s --check-prefix=ASM
@ RUN: llvm-mc -triple=thumbv7-pc-windows-msvc -filetype=obj %s | llvm-objdump -r - | FileCheck %s --check-prefix=OBJ

@ Verify that ARMCOFFMCAsmInfoMicrosoft prints and parses (imgrel)
@ parenthesis specifiers rather than @imgrel (which collides with the ARM '@'
@ comment character on assembly round-trips).

  .syntax unified
  .text
  .globl foo
  .thumb_func
foo:
  bx lr

  .globl "?catch$0@?0?test@4HA"
  .thumb_func
"?catch$0@?0?test@4HA":
  bx lr

  .section .xdata,"dr"
  .long foo(imgrel)
  .long "?catch$0@?0?test@4HA"(imgrel)

@ ASM: .long foo(imgrel)
@ ASM: .long "?catch$0@?0?test@4HA"(imgrel)

@ OBJ: RELOCATION RECORDS FOR [.xdata]:
@ OBJ: IMAGE_REL_ARM_ADDR32NB foo
@ OBJ: IMAGE_REL_ARM_ADDR32NB ?catch$0@?0?test@4HA
@ OBJ-NOT: IMAGE_REL_ARM_ADDR32 {{ }}
