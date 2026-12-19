// RUN: llvm-mc -triple=ia64-pc-windows-msvc %s | FileCheck %s
// RUN: llvm-mc -triple=ia64-pc-windows-msvc -filetype=obj %s | llvm-objdump -d - | FileCheck %s --check-prefix=DISASM

// Verify that mov.ret.sptk / mov.ret.dptk / mov.ret / mov.sptk / mov.dptk
// print their mandatory `, tag13` operand while still accepting the tagless
// alias on input, and plain `mov b1 = r2` remains concise.

// CHECK:      mov.ret.sptk b0 = r34, 0
// CHECK:      mov.ret.dptk b0 = r34, 0
// CHECK:      mov.ret b0 = r34, 0
// CHECK:      mov.sptk b6 = r17, 0
// CHECK:      mov.dptk b6 = r17, 0
// CHECK:      mov b6 = r17

// DISASM:     mov.ret.sptk b0 = r34, 0x0
// DISASM:     mov.ret.dptk b0 = r34, 0x0
// DISASM:     mov.ret b0 = r34, 0x0
// DISASM:     mov.sptk b6 = r17, 0x0
// DISASM:     mov.dptk b6 = r17, 0x0
// DISASM:     mov{{[[:space:]]+}}b6 = r17

    .text
    .proc test_mov_br_tag13
test_mov_br_tag13:
    mov.ret.sptk b0 = r34 ;;
    mov.ret.dptk b0 = r34 ;;
    mov.ret b0 = r34 ;;
    mov.sptk b6 = r17 ;;
    mov.dptk b6 = r17 ;;
    mov b6 = r17 ;;
    br.ret.sptk.many b0 ;;
    .endp test_mov_br_tag13
