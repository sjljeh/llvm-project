# REQUIRES: x86
# RUN: rm -rf %t.dir && split-file %s %t.dir && cd %t.dir

# 1. Verify lld-link strips UTF-8 BOM and accepts /DLL and /OUT: in .drectve
#    (as emitted by MSVC lib.exe .exp files).
# RUN: llvm-mc -filetype=obj -triple=x86_64-windows-msvc bom_impl.s -o bom_impl.obj
# RUN: llvm-mc -filetype=obj -triple=x86_64-windows-msvc bom_exp.s -o bom_exp.obj

# Without CLI /DLL or /OUT:, .drectve supplies both.
# RUN: lld-link /noentry bom_impl.obj bom_exp.obj
# RUN: llvm-readobj --file-headers --coff-exports bom_from_exp.dll | FileCheck %s --check-prefix=BOM-DLL

# With explicit CLI /OUT:, CLI takes precedence over .drectve /OUT: without error.
# RUN: lld-link /noentry /out:override.dll bom_impl.obj bom_exp.obj
# RUN: llvm-readobj --file-headers --coff-exports override.dll | FileCheck %s --check-prefix=BOM-DLL

# BOM-DLL:      Characteristics [
# BOM-DLL:        IMAGE_FILE_DLL
# BOM-DLL:      ]
# BOM-DLL:      Export {
# BOM-DLL-NEXT:   Ordinal: 1
# BOM-DLL-NEXT:   Name: BomFunc
# BOM-DLL-NEXT:   RVA:
# BOM-DLL-NEXT: }

# 2. End-to-end circular DLL build (dllA.dll <-> dllB.dll) using llvm-lib /DEF:
#    (.lib + .exp) and lld-link.
# RUN: llvm-mc -filetype=obj -triple=x86_64-windows-msvc dllA.s -o dllA.obj
# RUN: llvm-mc -filetype=obj -triple=x86_64-windows-msvc dllB.s -o dllB.obj
# RUN: llvm-lib /machine:x64 /def:dllA.def /out:dllA.lib
# RUN: llvm-lib /machine:x64 /def:dllB.def /out:dllB.lib
# RUN: lld-link /dll /noentry /out:dllA.dll dllA.obj dllA.exp dllB.lib
# RUN: lld-link /dll /noentry /out:dllB.dll dllB.obj dllB.exp dllA.lib

# RUN: llvm-readobj --coff-exports --coff-imports dllA.dll | FileCheck %s --check-prefix=DLLA
# DLLA:      Import {
# DLLA-NEXT:   Name: dllB.dll
# DLLA-DAG:    Symbol: AlphaB (0)
# DLLA-DAG:    Symbol: ZebraB (1)
# DLLA:      Export {
# DLLA-NEXT:   Ordinal: 10
# DLLA-NEXT:   Name: OrdNamedA
# DLLA-NEXT:   RVA:
# DLLA-NEXT: }
# DLLA-NEXT: Export {
# DLLA-NEXT:   Ordinal: 11
# DLLA-NEXT:   Name: AlphaA
# DLLA-NEXT:   RVA:
# DLLA-NEXT: }
# DLLA-NEXT: Export {
# DLLA-NEXT:   Ordinal: 12
# DLLA-NEXT:   Name:
# DLLA-NEXT:   RVA:
# DLLA-NEXT: }
# DLLA-NEXT: Export {
# DLLA-NEXT:   Ordinal: 13
# DLLA-NEXT:   Name: FwdA
# DLLA-NEXT:   ForwardedTo: other.TargetA
# DLLA-NEXT: }
# DLLA-NEXT: Export {
# DLLA-NEXT:   Ordinal: 14
# DLLA-NEXT:   Name: PrivateA
# DLLA-NEXT:   RVA:
# DLLA-NEXT: }
# DLLA-NEXT: Export {
# DLLA-NEXT:   Ordinal: 15
# DLLA-NEXT:   Name: RenamedA
# DLLA-NEXT:   RVA:
# DLLA-NEXT: }
# DLLA-NEXT: Export {
# DLLA-NEXT:   Ordinal: 16
# DLLA-NEXT:   Name: ZebraA
# DLLA-NEXT:   RVA:
# DLLA-NEXT: }

# RUN: llvm-readobj --coff-exports --coff-imports dllB.dll | FileCheck %s --check-prefix=DLLB
# DLLB:      Import {
# DLLB-NEXT:   Name: dllA.dll
# DLLB-DAG:    Symbol: AlphaA (0)
# DLLB-DAG:    Symbol: RenamedA (4)
# DLLB-DAG:    Symbol: ZebraA (5)
# DLLB-DAG:    Symbol:  (12)
# DLLB:      Export {
# DLLB-NEXT:   Ordinal: 1
# DLLB-NEXT:   Name: AlphaB
# DLLB-NEXT:   RVA:
# DLLB-NEXT: }
# DLLB-NEXT: Export {
# DLLB-NEXT:   Ordinal: 2
# DLLB-NEXT:   Name: ZebraB
# DLLB-NEXT:   RVA:
# DLLB-NEXT: }

#--- bom_impl.s
    .text
    .globl BomFunc
BomFunc:
    movl $42, %eax
    retq

#--- bom_exp.s
    .section .drectve, "yn"
    .byte 0xEF, 0xBB, 0xBF
    .ascii " /DLL /OUT:\"bom_from_exp.dll\""

    .section .edata, "dr"
    .long 0
    .long 0
    .long 0
    .rva szName
    .long 1
    .long 1
    .long 1
    .rva rgpv
    .rva rgszName
    .rva rgwOrd
rgpv:
    .rva BomFunc
rgszName:
    .rva N00001
rgwOrd:
    .short 0
szName:
    .asciz "bom_from_exp.dll"
N00001:
    .asciz "BomFunc"

#--- dllA.def
LIBRARY "dllA.dll"
EXPORTS
    ZebraA
    AlphaA
    RenamedA=InternalA
    FwdA=other.TargetA
    PrivateA PRIVATE
    OrdOnlyA @12 NONAME
    OrdNamedA @10

#--- dllB.def
LIBRARY "dllB.dll"
EXPORTS
    ZebraB
    AlphaB

#--- dllA.s
    .text
    .globl AlphaA
AlphaA:
    callq AlphaB
    retq

    .globl ZebraA
ZebraA:
    callq ZebraB
    retq

    .globl InternalA
InternalA:
    movl $1, %eax
    retq

    .globl PrivateA
PrivateA:
    movl $2, %eax
    retq

    .globl OrdOnlyA
OrdOnlyA:
    movl $3, %eax
    retq

    .globl OrdNamedA
OrdNamedA:
    movl $4, %eax
    retq

#--- dllB.s
    .text
    .globl AlphaB
AlphaB:
    callq AlphaA
    callq RenamedA
    retq

    .globl ZebraB
ZebraB:
    callq ZebraA
    callq OrdOnlyA
    retq
