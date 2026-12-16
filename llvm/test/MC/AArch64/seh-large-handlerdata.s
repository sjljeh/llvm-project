// RUN: llvm-mc -filetype=obj -triple aarch64-windows-msvc %s -o %t.obj
// RUN: llvm-readobj -u %t.obj | FileCheck %s

// Verify that a >2MB AArch64 function with .seh_handler and .seh_handlerdata
// replicates the exception handler and handler data across all split .pdata/.xdata
// fragments, and that middle fragments do not set EpiloguePacked (E=0).

        .text
        .globl large_with_handler
        .p2align 2
large_with_handler:
        .seh_proc large_with_handler
        stp x29, x30, [sp, #-16]!
        .seh_save_fplr_x 16
        .seh_endprologue
        .rept 600000
        nop
        .endr
        .seh_startepilogue
        ldp x29, x30, [sp], #16
        .seh_save_fplr_x 16
        .seh_endepilogue
        ret
        .seh_handler __C_specific_handler, @except
        .seh_handlerdata
        .long 0x12345678
        .text
        .seh_endproc

// CHECK:      RuntimeFunction {
// CHECK:        Function: large_with_handler (0x0)
// CHECK:        ExceptionData: Yes
// CHECK:        EpiloguePacked: No
// CHECK:        ExceptionHandler [
// CHECK-NEXT:     Routine: __C_specific_handler
// CHECK-NEXT:     Parameter: 0x12345678
// CHECK-NEXT:   ]
// CHECK:      RuntimeFunction {
// CHECK:        Function: large_with_handler +0xFFFFC (0xFFFFC)
// CHECK:        ExceptionData: Yes
// CHECK:        EpiloguePacked: No
// CHECK:        EpilogueScopes: 0
// CHECK:        ExceptionHandler [
// CHECK-NEXT:     Routine: __C_specific_handler
// CHECK-NEXT:     Parameter: 0x12345678
// CHECK-NEXT:   ]
// CHECK:      RuntimeFunction {
// CHECK:        Function: {{.*}} (0x1FFFF8)
// CHECK:        ExceptionData: Yes
// CHECK:        ExceptionHandler [
// CHECK-NEXT:     Routine: __C_specific_handler
// CHECK-NEXT:     Parameter: 0x12345678
// CHECK-NEXT:   ]
