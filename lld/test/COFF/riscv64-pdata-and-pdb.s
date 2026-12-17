# REQUIRES: riscv
# RUN: rm -rf %t && split-file %s %t
# RUN: llvm-mc -filetype=obj -triple=riscv64-pc-windows-msvc %t/dll.s -o %t/dll.obj
# RUN: lld-link /machine:riscv64 /dll /noentry /export:ext_api /out:%t/ext.dll /implib:%t/ext.lib %t/dll.obj
# RUN: llvm-mc -filetype=obj -triple=riscv64-pc-windows-msvc %t/main.s -o %t/main.obj
# RUN: llc -mtriple=riscv64-pc-windows-msvc -filetype=obj %t/dbg.ll -o %t/dbg.obj
# RUN: lld-link /machine:riscv64 /entry:main /subsystem:console /guard:cf,nolongjmp /cetcompat /debug /debugtype:cv,fixup /pdb:%t/out.pdb /out:%t/out.exe %t/main.obj %t/dbg.obj %t/ext.lib
# RUN: llvm-readobj --file-headers --coff-debug-directory --coff-load-config %t/out.exe | FileCheck %s --check-prefix=PE
# RUN: llvm-objdump -s -j .pdata %t/out.exe | FileCheck %s --check-prefix=PDATA
# RUN: llvm-pdbutil pdb2yaml -dbi-stream %t/out.pdb | FileCheck %s --check-prefix=PDB-DBI
# RUN: llvm-pdbutil dump -symbols %t/out.pdb | FileCheck %s --check-prefix=PDB-SYM

# PE:      Machine: IMAGE_FILE_MACHINE_RISCV64 (0x5064)
# PE:      Characteristics [
# PE:        IMAGE_DLL_CHARACTERISTICS_GUARD_CF (0x4000)
# PE:      ]
# PE:      Type: ExtendedDLLCharacteristics (0x14)
# PE:      ExtendedCharacteristics [ (0x1)
# PE-NEXT:   IMAGE_DLL_CHARACTERISTICS_EX_CET_COMPAT (0x1)
# PE-NEXT: ]
# PE:      LoadConfig [
# PE:        GuardCFFunctionTable: 0x14000{{.*}}
# PE-NEXT:   GuardCFFunctionCount: {{[2-9]}}
# PE-NEXT:   GuardFlags [
# PE-DAG:      CF_FUNCTION_TABLE_PRESENT (0x400)
# PE-DAG:      CF_INSTRUMENTED (0x100)
# PE:        ]
# PE:        GuardAddressTakenIatEntryTable: 0x14000{{.*}}
# PE-NEXT:   GuardAddressTakenIatEntryCount: 1
# PE:      ]
# PE:      GuardFidTable [
# PE-NEXT:   0x14000{{.*}}
# PE-NEXT:   0x14000{{.*}}
# PE:      ]
# PE:      GuardIatTable [
# PE-NEXT:   0x14000{{.*}}
# PE-NEXT: ]

# Verify out-of-order .pdata entries (fn_late written before fn_early) are
# sorted strictly ascending by BeginRVA alongside dbg_add's packed .pdata
# (0x1000 < 0x1010 < 0x1020).
# PDATA:      Contents of section .pdata:
# PDATA-NEXT: 14000{{.*}} 00100000 {{[0-9a-f]+}} 10100000 01000000
# PDATA-NEXT: 14000{{.*}} 20100000 02000000

# Verify PDB DBI header reports RiscV64 machine and CodeView symbols use RISCV64 registers.
# PDB-DBI:      DbiStream:
# PDB-DBI:        MachineType:     RiscV64
# PDB-SYM:      S_COMPILE3
# PDB-SYM-NEXT:   machine = riscv64
# PDB-SYM:      S_GPROC32 {{.*}} `dbg_add`
# PDB-SYM:      S_FRAMEPROC
# PDB-SYM:        local fp reg = RISCV64_X2, param fp reg = RISCV64_X2
# PDB-SYM:      S_LOCAL {{.*}} `x`

#--- dll.s
  .option norvc
  .text
  .globl ext_api
ext_api:
  ret

#--- main.s
  .option norvc

  .def @feat.00; .scl 3; .type 0; .endef
  .globl @feat.00
@feat.00 = 0x800

  .section .text$a,"xr"
  .p2align 4
  .def fn_early; .scl 2; .type 32; .endef
  .globl fn_early
fn_early:
  ret

  .section .text$b,"xr"
  .p2align 4
  .def fn_late; .scl 2; .type 32; .endef
  .globl fn_late
fn_late:
  ret

  .section .text$c,"xr"
  .p2align 4
  .def main; .scl 2; .type 32; .endef
  .globl main
main:
  call fn_early
  call fn_late
  call dbg_add
  ld t0, __imp_ext_api
  ret

  # Intentionally emit .pdata entries in reverse order (fn_late before fn_early).
  .section .pdata,"dr"
  .word %imgrel(fn_late)
  .word 0x00000002
  .word %imgrel(fn_early)
  .word 0x00000001

  .section .gfids$y,"dr"
  .symidx fn_early
  .symidx fn_late

  .section .giats$y,"dr"
  .symidx __imp_ext_api

  .section .rdata,"dr"
  .p2align 3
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
  .fill 80, 1, 0

#--- dbg.ll
target datalayout = "e-m:w-p270:32:32-p271:32:32-p272:64:64-p:64:64-i64:64-i128:128-n32:64-S128"
target triple = "riscv64-pc-windows-msvc"

define dso_local i32 @dbg_add(i32 %x, i32 %y) !dbg !7 {
entry:
  %x.addr = alloca i32, align 4
  %y.addr = alloca i32, align 4
  store i32 %x, ptr %x.addr, align 4
  #dbg_declare(ptr %x.addr, !12, !DIExpression(), !14)
  store i32 %y, ptr %y.addr, align 4
  #dbg_declare(ptr %y.addr, !13, !DIExpression(), !14)
  %0 = load i32, ptr %x.addr, align 4, !dbg !15
  %1 = load i32, ptr %y.addr, align 4, !dbg !15
  %add = add nsw i32 %0, %1, !dbg !15
  ret i32 %add, !dbg !15
}

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!2, !3, !4}

!0 = distinct !DICompileUnit(language: DW_LANG_C11, file: !1, producer: "clang", isOptimized: false, runtimeVersion: 0, emissionKind: FullDebug)
!1 = !DIFile(filename: "dbg.c", directory: "C:\\src")
!2 = !{i32 2, !"CodeView", i32 1}
!3 = !{i32 2, !"Debug Info Version", i32 3}
!4 = !{i32 1, !"wchar_size", i32 2}
!7 = distinct !DISubprogram(name: "dbg_add", scope: !1, file: !1, line: 1, type: !8, scopeLine: 1, flags: DIFlagPrototyped, spFlags: DISPFlagDefinition, unit: !0, retainedNodes: !11)
!8 = !DISubroutineType(types: !9)
!9 = !{!10, !10, !10}
!10 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!11 = !{}
!12 = !DILocalVariable(name: "x", arg: 1, scope: !7, file: !1, line: 1, type: !10)
!13 = !DILocalVariable(name: "y", arg: 2, scope: !7, file: !1, line: 1, type: !10)
!14 = !DILocation(line: 1, scope: !7)
!15 = !DILocation(line: 2, scope: !7)
