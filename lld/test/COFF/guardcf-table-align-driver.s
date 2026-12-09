# REQUIRES: x86
# RUN: llvm-mc -triple=x86_64-windows-msvc %s -filetype=obj -o %t.obj

# Verify GuardCFFunctionTable and GuardEHContinuationTable are 4-byte aligned
# even when preceded by odd-sized .rdata data, and verify /DRIVER /SUBSYSTEM:NATIVE
# omits spurious delay-load GuardFlags (0x3000) when no delay imports exist.
# RUN: lld-link /driver /subsystem:native /entry:main /nodefaultlib /guard:cf /guard:ehcont /out:%t-drv.sys %t.obj
# RUN: llvm-readobj --coff-load-config %t-drv.sys | FileCheck --check-prefix=DRV %s

# DRV:      LoadConfig [
# DRV:        GuardCFFunctionTable: 0x14000{{[0-9A-F]*[048C]$}}
# DRV-NEXT:   GuardCFFunctionCount: 2
# DRV-NEXT:   GuardFlags [ (0x410500)
# DRV-NEXT:     CF_FUNCTION_TABLE_PRESENT (0x400)
# DRV-NEXT:     CF_INSTRUMENTED (0x100)
# DRV-NEXT:     CF_LONGJUMP_TABLE_PRESENT (0x10000)
# DRV-NEXT:     EH_CONTINUATION_TABLE_PRESENT (0x400000)
# DRV-NEXT:   ]
# DRV:        GuardEHContinuationTable: 0x14000{{[0-9A-F]*[048C]$}}
# DRV-NEXT:   GuardEHContinuationCount: 1

# User-mode console executable retains PROTECT_DELAYLOAD_IAT | DELAYLOAD_IAT_IN_ITS_OWN_SECTION (0x3000)
# while still 4-byte aligning the tables.
# RUN: lld-link /subsystem:console /entry:main /nodefaultlib /guard:cf /guard:ehcont /out:%t-user.exe %t.obj
# RUN: llvm-readobj --coff-load-config %t-user.exe | FileCheck --check-prefix=USER %s

# USER:      LoadConfig [
# USER:        GuardCFFunctionTable: 0x14000{{[0-9A-F]*[048C]$}}
# USER-NEXT:   GuardCFFunctionCount: 2
# USER-NEXT:   GuardFlags [ (0x413500)
# USER-NEXT:     CF_FUNCTION_TABLE_PRESENT (0x400)
# USER-NEXT:     CF_INSTRUMENTED (0x100)
# USER-NEXT:     CF_LONGJUMP_TABLE_PRESENT (0x10000)
# USER-NEXT:     DELAYLOAD_IAT_IN_ITS_OWN_SECTION (0x2000)
# USER-NEXT:     EH_CONTINUATION_TABLE_PRESENT (0x400000)
# USER-NEXT:     PROTECT_DELAYLOAD_IAT (0x1000)
# USER-NEXT:   ]
# USER:        GuardEHContinuationTable: 0x14000{{[0-9A-F]*[048C]$}}
# USER-NEXT:   GuardEHContinuationCount: 1

        .def     @feat.00;
        .scl    3;
        .type   0;
        .endef
        .globl  @feat.00
@feat.00 = 0x4800

        .text
        .def     main; .scl 2; .type 32; .endef
        .globl  main
        .p2align 4, 0x90
main:
        leaq    odd_str(%rip), %rax
        retq

        .def     target_fn; .scl 2; .type 32; .endef
        .globl  target_fn
        .p2align 4, 0x90
target_fn:
        retq

        .section .gfids$y,"dr"
        .symidx target_fn

        .section .gehcont$y,"dr"
        .symidx target_fn

        .section .rdata,"dr"
        .p2align 3
        .globl _load_config_used
_load_config_used:
        .long 312
        .fill 124, 1, 0
        .quad __guard_fids_table
        .quad __guard_fids_count
        .long __guard_flags
        .fill 12, 1, 0
        .quad __guard_iat_table
        .quad __guard_iat_count
        .quad __guard_longjmp_table
        .quad __guard_longjmp_count
        .fill 72, 1, 0
        .quad __guard_eh_cont_table
        .quad __guard_eh_cont_count
        .fill 32, 1, 0

# Odd-length trailing data in .rdata to force an odd end offset right before
# the linker-synthesized RVATableChunk and RVAFlagTableChunk.
odd_str:
        .byte 0x41, 0x42, 0x00
