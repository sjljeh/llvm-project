# REQUIRES: x86
# RUN: split-file %s %t.dir && cd %t.dir
# RUN: llvm-mc -triple=x86_64-windows-msvc test.s -filetype=obj -o test.obj
# RUN: llvm-mc -triple=x86_64-windows-msvc delay.s -filetype=obj -o delay.obj
# RUN: llvm-lib -machine:x64 -def:foo.def -out:foo.lib

# Verify /DRIVER /SUBSYSTEM:NATIVE omits PROTECT_DELAYLOAD_IAT | DELAYLOAD_IAT_IN_ITS_OWN_SECTION
# (0x3000) when no delay imports exist.
# RUN: lld-link /driver /subsystem:native /entry:main /nodefaultlib /guard:cf /guard:ehcont /out:drv.sys test.obj
# RUN: llvm-readobj --coff-load-config drv.sys | FileCheck --check-prefix=DRV %s

# DRV:      LoadConfig [
# DRV:        GuardCFFunctionCount: 2
# DRV-NEXT:   GuardFlags [ (0x410500)
# DRV-NEXT:     CF_FUNCTION_TABLE_PRESENT (0x400)
# DRV-NEXT:     CF_INSTRUMENTED (0x100)
# DRV-NEXT:     CF_LONGJUMP_TABLE_PRESENT (0x10000)
# DRV-NEXT:     EH_CONTINUATION_TABLE_PRESENT (0x400000)
# DRV-NEXT:   ]
# DRV:        GuardEHContinuationCount: 1

# User-mode console executable sets PROTECT_DELAYLOAD_IAT | DELAYLOAD_IAT_IN_ITS_OWN_SECTION (0x3000).
# RUN: lld-link /subsystem:console /entry:main /nodefaultlib /guard:cf /guard:ehcont /out:user.exe test.obj
# RUN: llvm-readobj --coff-load-config user.exe | FileCheck --check-prefix=USER %s

# USER:      LoadConfig [
# USER:        GuardCFFunctionCount: 2
# USER-NEXT:   GuardFlags [ (0x413500)
# USER-NEXT:     CF_FUNCTION_TABLE_PRESENT (0x400)
# USER-NEXT:     CF_INSTRUMENTED (0x100)
# USER-NEXT:     CF_LONGJUMP_TABLE_PRESENT (0x10000)
# USER-NEXT:     DELAYLOAD_IAT_IN_ITS_OWN_SECTION (0x2000)
# USER-NEXT:     EH_CONTINUATION_TABLE_PRESENT (0x400000)
# USER-NEXT:     PROTECT_DELAYLOAD_IAT (0x1000)
# USER-NEXT:   ]

# With /guard:cf and /delayload, the delay-load IAT is placed in its own writable .didat section.
# RUN: lld-link /subsystem:console /entry:main /nodefaultlib /guard:cf \
# RUN:   /delayload:foo.dll /alternatename:__delayLoadHelper2=main /out:didat.exe delay.obj foo.lib
# RUN: llvm-readobj --sections --coff-imports didat.exe | FileCheck --check-prefix=DIDAT %s

# DIDAT:      Name: .didat
# DIDAT-NEXT: VirtualSize:
# DIDAT-NEXT: VirtualAddress: 0x[[#%X,DIDAT_RVA:]]
# DIDAT:      Characteristics [
# DIDAT-NEXT:   IMAGE_SCN_CNT_INITIALIZED_DATA
# DIDAT-NEXT:   IMAGE_SCN_MEM_READ
# DIDAT-NEXT:   IMAGE_SCN_MEM_WRITE
# DIDAT-NEXT: ]
# DIDAT:      DelayImport {
# DIDAT-NEXT:   Name: foo.dll
# DIDAT-NEXT:   Attributes: 0x1
# DIDAT-NEXT:   ModuleHandle:
# DIDAT-NEXT:   ImportAddressTable: 0x[[#%X,DIDAT_RVA]]

#--- test.s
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

#--- foo.def
LIBRARY foo.dll
EXPORTS
  DelayFn

#--- delay.s
        .def     @feat.00; .scl 3; .type 0; .endef
        .globl  @feat.00
@feat.00 = 0x800

        .text
        .globl  main
main:
        call    DelayFn
        retq
