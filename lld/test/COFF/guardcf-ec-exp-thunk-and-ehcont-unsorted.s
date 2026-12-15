# REQUIRES: aarch64, x86
# RUN: rm -rf %t && split-file %s %t

# --- ARM64EC GuardCF addExpThunk must not double-prefix EXP+ ---
# RUN: llvm-mc -filetype=obj -triple=arm64ec-windows %t/ec-exp.s -o %t/ec-exp.obj
# RUN: llvm-mc -filetype=obj -triple=arm64ec-windows %S/Inputs/loadconfig-arm64ec.s -o %t/loadconfig-arm64ec.obj
# RUN: lld-link /dll /noentry /machine:arm64ec /guard:cf /export:foo /out:%t/ec.dll %t/ec-exp.obj %t/loadconfig-arm64ec.obj
# RUN: llvm-readobj --coff-load-config %t/ec.dll | FileCheck %s --check-prefix=EC-GFIDS

# EC-GFIDS:      GuardCFFunctionCount: 1
# EC-GFIDS:      GuardFidTable [
# EC-GFIDS-NEXT:   0x180001004
# EC-GFIDS-NEXT: ]

# --- Unsorted .xdata relocations in conservative EHCont scan ---
# RUN: yaml2obj %t/unsorted-xdata.yaml -o %t/unsorted-xdata.obj
# RUN: lld-link /subsystem:console /entry:main /nodefaultlib /guard:cf,ehcont \
# RUN:   /out:%t/ehcont.exe %t/unsorted-xdata.obj 2>&1 | FileCheck %s --check-prefix=WARN-EHCONT
# WARN-EHCONT: warning: {{.*}}unsorted-xdata.obj: module may contain '__except' {{.*}}[LNK4291]
# RUN: llvm-readobj --coff-load-config %t/ehcont.exe | FileCheck %s --check-prefix=EHCONT

# EHCONT:      GuardEHContinuationCount: 1
# EHCONT:      GuardEHContTable [
# EHCONT-NEXT:   0x140001001
# EHCONT-NEXT: ]

#--- ec-exp.s
.text
.globl "#foo"
.p2align 2
"#foo":
  ret

// Export thunk without IMAGE_SYM_DTYPE_FUNCTION (only addExpThunk adds it).
.globl "EXP+#foo"
.p2align 2
"EXP+#foo":
  b "#foo"

#--- unsorted-xdata.yaml
--- !COFF
header:
  Machine:         IMAGE_FILE_MACHINE_AMD64
  Characteristics: []
sections:
  - Name:            .text
    Characteristics: [ IMAGE_SCN_CNT_CODE, IMAGE_SCN_MEM_EXECUTE, IMAGE_SCN_MEM_READ ]
    Alignment:       16
    SectionData:     90C3C390
  - Name:            .xdata
    Characteristics: [ IMAGE_SCN_CNT_INITIALIZED_DATA, IMAGE_SCN_MEM_READ ]
    Alignment:       4
    # 8-byte UNWIND_INFO (Flags=EHANDLER, 0 unwind codes) + 4-byte handler RVA
    # + C_SCOPE_TABLE(Count=1, Begin=0, End=2, Handler=0, JumpTarget=reloc@28)
    SectionData:     0900000000000000000000000100000000000000020000000000000000000000
    Relocations:
      # Intentionally unsorted: JumpTarget (offset 28) precedes handler (offset 8)
      # and a higher VA relocation (offset 16) comes first!
      - VirtualAddress:  16
        SymbolName:      main
        Type:            IMAGE_REL_AMD64_ADDR32NB
      - VirtualAddress:  8
        SymbolName:      __C_specific_handler
        Type:            IMAGE_REL_AMD64_ADDR32NB
      - VirtualAddress:  28
        SymbolName:      jump_target
        Type:            IMAGE_REL_AMD64_ADDR32NB
  - Name:            .rdata
    Characteristics: [ IMAGE_SCN_CNT_INITIALIZED_DATA, IMAGE_SCN_MEM_READ ]
    Alignment:       8
    SectionData:     3801000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000
    Relocations:
      - VirtualAddress:  128
        SymbolName:      __guard_fids_table
        Type:            IMAGE_REL_AMD64_ADDR64
      - VirtualAddress:  136
        SymbolName:      __guard_fids_count
        Type:            IMAGE_REL_AMD64_ADDR64
      - VirtualAddress:  144
        SymbolName:      __guard_flags
        Type:            IMAGE_REL_AMD64_ADDR64
      - VirtualAddress:  160
        SymbolName:      __guard_iat_table
        Type:            IMAGE_REL_AMD64_ADDR64
      - VirtualAddress:  168
        SymbolName:      __guard_iat_count
        Type:            IMAGE_REL_AMD64_ADDR64
      - VirtualAddress:  176
        SymbolName:      __guard_longjmp_table
        Type:            IMAGE_REL_AMD64_ADDR64
      - VirtualAddress:  184
        SymbolName:      __guard_longjmp_count
        Type:            IMAGE_REL_AMD64_ADDR64
      - VirtualAddress:  264
        SymbolName:      __guard_eh_cont_table
        Type:            IMAGE_REL_AMD64_ADDR64
      - VirtualAddress:  272
        SymbolName:      __guard_eh_cont_count
        Type:            IMAGE_REL_AMD64_ADDR64
symbols:
  - Name:            main
    Value:           0
    SectionNumber:   1
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_FUNCTION
    StorageClass:    IMAGE_SYM_CLASS_EXTERNAL
  - Name:            jump_target
    Value:           1
    SectionNumber:   1
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_NULL
    StorageClass:    IMAGE_SYM_CLASS_STATIC
  - Name:            __C_specific_handler
    Value:           2
    SectionNumber:   1
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_FUNCTION
    StorageClass:    IMAGE_SYM_CLASS_EXTERNAL
  - Name:            _load_config_used
    Value:           0
    SectionNumber:   3
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_NULL
    StorageClass:    IMAGE_SYM_CLASS_EXTERNAL
  - Name:            __guard_fids_table
    Value:           0
    SectionNumber:   0
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_NULL
    StorageClass:    IMAGE_SYM_CLASS_EXTERNAL
  - Name:            __guard_fids_count
    Value:           0
    SectionNumber:   0
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_NULL
    StorageClass:    IMAGE_SYM_CLASS_EXTERNAL
  - Name:            __guard_flags
    Value:           0
    SectionNumber:   0
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_NULL
    StorageClass:    IMAGE_SYM_CLASS_EXTERNAL
  - Name:            __guard_iat_table
    Value:           0
    SectionNumber:   0
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_NULL
    StorageClass:    IMAGE_SYM_CLASS_EXTERNAL
  - Name:            __guard_iat_count
    Value:           0
    SectionNumber:   0
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_NULL
    StorageClass:    IMAGE_SYM_CLASS_EXTERNAL
  - Name:            __guard_longjmp_table
    Value:           0
    SectionNumber:   0
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_NULL
    StorageClass:    IMAGE_SYM_CLASS_EXTERNAL
  - Name:            __guard_longjmp_count
    Value:           0
    SectionNumber:   0
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_NULL
    StorageClass:    IMAGE_SYM_CLASS_EXTERNAL
  - Name:            __guard_eh_cont_table
    Value:           0
    SectionNumber:   0
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_NULL
    StorageClass:    IMAGE_SYM_CLASS_EXTERNAL
  - Name:            __guard_eh_cont_count
    Value:           0
    SectionNumber:   0
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_NULL
    StorageClass:    IMAGE_SYM_CLASS_EXTERNAL
...
