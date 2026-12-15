# RUN: llvm-mc -triple i386-unknown-unknown --show-encoding %s | FileCheck %s
# RUN: llvm-mc -triple x86_64-unknown-unknown --show-encoding %s | FileCheck %s
# RUN: llvm-mc -triple i386-unknown-unknown --x86-asm-syntax=intel --show-encoding %s | FileCheck %s
# RUN: llvm-mc -triple x86_64-unknown-unknown --x86-asm-syntax=intel --show-encoding %s | FileCheck %s
# RUN: echo '0xf1' | llvm-mc -disassemble -triple i386-unknown-unknown | FileCheck %s --check-prefix=DISASM
# RUN: echo '0xf1' | llvm-mc -disassemble -triple x86_64-unknown-unknown | FileCheck %s --check-prefix=DISASM
# RUN: echo '0xf1' | llvm-mc -disassemble -triple i386-unknown-unknown-code16 | FileCheck %s --check-prefix=DISASM

int1
# CHECK: int1
# CHECK: encoding: [0xf1]
# DISASM: int1
