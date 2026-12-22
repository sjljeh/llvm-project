# REQUIRES: x86
# RUN: llvm-mc -triple x86_64-windows-msvc %s -filetype=obj -o %t.obj
# RUN: lld-link %t.obj -guard:cf -out:%t.exe -entry:main
# RUN: llvm-readobj --file-headers --coff-load-config %t.exe | FileCheck %s

# CHECK: ImageBase: 0x140000000
# CHECK: LoadConfig [
# CHECK:   GuardCFFunctionTable: 0x14000{{.*}}
# CHECK:   GuardCFFunctionCount: 4
# CHECK:   GuardFlags [ (0x10017500)
# CHECK:     CF_EXPORT_SUPPRESSION_INFO_PRESENT (0x4000)
# CHECK:     CF_FUNCTION_TABLE_PRESENT (0x400)
# CHECK:     CF_FUNCTION_TABLE_SIZE_5BYTES (0x10000000)
# CHECK:     CF_INSTRUMENTED (0x100)
# CHECK:     CF_LONGJUMP_TABLE_PRESENT (0x10000)
# CHECK:     DELAYLOAD_IAT_IN_ITS_OWN_SECTION (0x2000)
# CHECK:     PROTECT_DELAYLOAD_IAT (0x1000)
# CHECK:   ]
# CHECK: ]
# CHECK:      GuardFidTable [
# CHECK-NEXT:   0x140001000 flags 1
# CHECK-NEXT:   0x140001010 flags 1
# CHECK-NEXT:   0x140001020
# CHECK-NEXT:   0x140001030
# CHECK-NEXT: ]

        .def     @feat.00;
        .scl    3;
        .type   0;
        .endef
        .globl  @feat.00
@feat.00 = 0x801

        .text
        .p2align 4, 0x90
        .def     suppressed_ext; .scl 2; .type 32; .endef
        .globl  suppressed_ext
suppressed_ext:
        retq

        .p2align 4, 0x90
        .def     suppressed_static; .scl 3; .type 32; .endef
suppressed_static:
        retq

        .p2align 4, 0x90
        .def     normal_fn; .scl 2; .type 32; .endef
        .globl  normal_fn
normal_fn:
        retq

        .p2align 4, 0x90
        .def     main; .scl 2; .type 32; .endef
        .globl  main
main:
        xorl    %eax, %eax
        retq

        .p2align 4, 0x90
        .def     unaddr_suppressed; .scl 2; .type 32; .endef
        .globl  unaddr_suppressed
unaddr_suppressed:
        retq

        # Address-taken functions (unaddr_suppressed is NOT address-taken).
        .section .gfids$y,"dr"
        .symidx suppressed_ext
        .symidx suppressed_static
        .symidx normal_fn

        .section .drectve,"yn"
        .ascii " /GUARDSYM:suppressed_ext,S /GUARDSYM:suppressed_static,S /GUARDSYM:unaddr_suppressed,S"

        .section .rdata,"dr"
.globl _load_config_used
_load_config_used:
        .long 256
        .fill 124, 1, 0
        .quad __guard_fids_table
        .quad __guard_fids_count
        .long __guard_flags
        .fill 12, 1, 0
        .quad __guard_iat_table
        .quad __guard_iat_count
        .quad __guard_longjmp_table
        .quad __guard_longjmp_count
        .fill 84, 1, 0
