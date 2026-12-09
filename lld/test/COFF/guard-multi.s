# REQUIRES: x86
# RUN: llvm-mc -triple=x86_64-windows-msvc %s -filetype=obj -o %t.obj

# /guard:cf followed by /guard:ehcont keeps CF + LongJmp + EHCont.
# RUN: lld-link %t.obj /guard:cf /guard:ehcont /out:%t1.exe /entry:main /subsystem:console
# RUN: llvm-readobj --coff-load-config %t1.exe | FileCheck %s --check-prefix=BOTH

# /guard:ehcont followed by /guard:cf keeps EHCont + CF + LongJmp.
# RUN: lld-link %t.obj /guard:ehcont /guard:cf /out:%t2.exe /entry:main /subsystem:console
# RUN: llvm-readobj --coff-load-config %t2.exe | FileCheck %s --check-prefix=BOTH

# /guard:cf followed by /guard:nolongjmp keeps CF and disables only LongJmp.
# RUN: lld-link %t.obj /guard:cf /guard:nolongjmp /out:%t3.exe /entry:main /subsystem:console
# RUN: llvm-readobj --coff-load-config %t3.exe | FileCheck %s --check-prefix=NOLJMP

# /guard:cf followed by /guard:no clears all prior guard flags.
# RUN: lld-link %t.obj /guard:cf /guard:ehcont /guard:no /out:%t4.exe /entry:main /subsystem:console
# RUN: llvm-readobj --coff-load-config %t4.exe | FileCheck %s --check-prefix=OFF

# BOTH:      GuardCFFunctionCount: 1
# BOTH:      GuardFlags [ (0x413500)
# BOTH-NEXT:   CF_FUNCTION_TABLE_PRESENT (0x400)
# BOTH-NEXT:   CF_INSTRUMENTED (0x100)
# BOTH-NEXT:   CF_LONGJUMP_TABLE_PRESENT (0x10000)
# BOTH-NEXT:   DELAYLOAD_IAT_IN_ITS_OWN_SECTION (0x2000)
# BOTH-NEXT:   EH_CONTINUATION_TABLE_PRESENT (0x400000)
# BOTH-NEXT:   PROTECT_DELAYLOAD_IAT (0x1000)
# BOTH-NEXT: ]
# BOTH:      GuardLongJumpTargetCount: 1
# BOTH:      GuardEHContinuationCount: 1

# NOLJMP:      GuardCFFunctionCount: 1
# NOLJMP:      GuardFlags [ (0x3500)
# NOLJMP-NEXT:   CF_FUNCTION_TABLE_PRESENT (0x400)
# NOLJMP-NEXT:   CF_INSTRUMENTED (0x100)
# NOLJMP-NEXT:   DELAYLOAD_IAT_IN_ITS_OWN_SECTION (0x2000)
# NOLJMP-NEXT:   PROTECT_DELAYLOAD_IAT (0x1000)
# NOLJMP-NEXT: ]
# NOLJMP:      GuardLongJumpTargetCount: 0
# NOLJMP:      GuardEHContinuationCount: 0

# OFF:      GuardCFFunctionCount: 0
# OFF:      GuardFlags [ (0x100)
# OFF-NEXT:   CF_INSTRUMENTED (0x100)
# OFF-NEXT: ]
# OFF:      GuardLongJumpTargetCount: 0
# OFF:      GuardEHContinuationCount: 0

        .def @feat.00; .scl 3; .type 0; .endef
        .globl @feat.00
@feat.00 = 0x4800

        .text
        .def main; .scl 2; .type 32; .endef
        .globl main
        .p2align 4
main:
        nop
$ljmp_target:
        nop
$ehcont_target:
        xorl %eax, %eax
        retq

        .section .gfids$y,"dr"
        .symidx main
        .section .gljmp$y,"dr"
        .symidx $ljmp_target
        .section .gehcont$y,"dr"
        .symidx $ehcont_target

        .section .rdata,"dr"
        .globl _load_config_used
        .p2align 3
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
