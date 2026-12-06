## Check that .llvm_addrsig section size and section definition aux symbol
## length are updated when ULEB128-encoded symbol indices shrink after
## stripping debug sections (from >= 128 to < 128).

# REQUIRES: x86-registered-target

# RUN: llvm-mc -triple x86_64-pc-win32 -filetype=obj %s -o %t.in.o
# RUN: llvm-readobj --sections --symbols --addrsig %t.in.o | FileCheck %s --check-prefix=BEFORE

# RUN: llvm-objcopy --strip-debug %t.in.o %t.out.o
# RUN: llvm-readobj --sections --symbols --addrsig %t.out.o | FileCheck %s --check-prefix=AFTER

# BEFORE:      Name: .llvm_addrsig
# BEFORE:      RawDataSize: 0x2
# BEFORE:      Name: .llvm_addrsig
# BEFORE:      AuxSectionDef {
# BEFORE-NEXT:   Length: 2
# BEFORE:      Addrsig [
# BEFORE-NEXT:   Sym: target_sym (140)
# BEFORE-NEXT: ]

# AFTER:      Name: .llvm_addrsig
# AFTER:      RawDataSize: 0x1
# AFTER:      Name: .llvm_addrsig
# AFTER:      AuxSectionDef {
# AFTER-NEXT:   Length: 1
# AFTER:      Addrsig [
# AFTER-NEXT:   Sym: target_sym (8)
# AFTER-NEXT: ]

    .macro emit_dbg
    .globl dbg_sym_\@
dbg_sym_\@:
    .byte 0
    .endm

    .section .debug_info,"dr"
    .rept 130
    emit_dbg
    .endr

    .text
    .globl target_sym
target_sym:
    ret

    .addrsig
    .addrsig_sym target_sym
