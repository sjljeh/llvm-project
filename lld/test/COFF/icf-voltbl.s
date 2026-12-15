# REQUIRES: x86
# RUN: rm -rf %t && split-file %s %t
# RUN: yaml2obj %t/vol_a.yaml -o %t/vol_a.obj
# RUN: yaml2obj %t/vol_b.yaml -o %t/vol_b.obj
# RUN: yaml2obj %t/nonvol.yaml -o %t/nonvol.obj

# Under /opt:ref,icf:
# - f1 (voltbl={0}) and f2 (voltbl={2}) must NOT fold (differing .voltbl).
# - f1 (voltbl={0}) and f3 (voltbl={0}) SHOULD fold (identical .voltbl & @vol.md).
# - f4 (voltbl={}, @vol.md) and f5 (no @vol.md) must NOT fold (mixed @vol.md).
# RUN: lld-link /entry:main /subsystem:console /nodefaultlib /opt:ref,icf \
# RUN:   /emitvolatilemetadata /out:%t/out.exe %t/vol_a.obj %t/vol_b.obj %t/nonvol.obj
# RUN: %python %t/check.py %t/out.exe | FileCheck %s

# CHECK: AccessCount=2
# CHECK: AllAccessesInRanges=True
# CHECK: F1EqF2=False
# CHECK: F1EqF3=True
# CHECK: F4EqF5=False

#--- check.py
import struct, sys

data = open(sys.argv[1], 'rb').read()
e_lfanew = struct.unpack_from('<I', data, 0x3C)[0]
coff_off = e_lfanew + 4
machine, nsec, ts, ptrsym, nsym, opthdr, chars = struct.unpack_from('<HHIIIHH', data, coff_off)
opt_off = coff_off + 20
imgbase = struct.unpack_from('<Q', data, opt_off + 24)[0]
dd_off = opt_off + 112
lc_rva, lc_sz = struct.unpack_from('<II', data, dd_off + 10 * 8)
sec_off = opt_off + opthdr
secs = []
for i in range(nsec):
    name, vs, va, rsz, rptr, _, _, _, _, schars = struct.unpack_from('<8sIIIIIIHHI', data, sec_off + i * 40)
    secs.append((name.rstrip(b'\0').decode(), va, vs, rptr, rsz))

def r2o(rva):
    for _, va, vs, rptr, rsz in secs:
        if va <= rva < va + max(vs, rsz):
            return rptr + (rva - va)
    raise RuntimeError(f'bad RVA {rva:#x}')

lc_off = r2o(lc_rva)
volt_va = struct.unpack_from('<Q', data, lc_off + 0x100)[0]
assert volt_va != 0
voff = r2o(volt_va - imgbase)
vsz, minv, maxv, acc_rva, acc_sz, rng_rva, rng_sz = struct.unpack_from('<IHHIIII', data, voff)
accs = [struct.unpack_from('<I', data, r2o(acc_rva) + i * 4)[0] for i in range(acc_sz // 4)]
rngs = [struct.unpack_from('<II', data, r2o(rng_rva) + i * 8) for i in range(rng_sz // 8)]
in_ranges = all(any(start <= a < start + sz for start, sz in rngs) for a in accs)

# Table of 5 function pointers stored in .data
data_sec = [s for s in secs if s[0] == '.data'][0]
ptrs = struct.unpack_from('<5Q', data, data_sec[3])
print(f'AccessCount={len(accs)}')
print(f'AllAccessesInRanges={in_ranges}')
print(f'F1EqF2={ptrs[0] == ptrs[1]}')
print(f'F1EqF3={ptrs[0] == ptrs[2]}')
print(f'F4EqF5={ptrs[3] == ptrs[4]}')

#--- vol_a.yaml
--- !COFF
header:
  Machine:         IMAGE_FILE_MACHINE_AMD64
  Characteristics: []
sections:
  - Name:            .text
    Characteristics: [ IMAGE_SCN_CNT_CODE, IMAGE_SCN_MEM_EXECUTE, IMAGE_SCN_MEM_READ ]
    Alignment:       16
    SectionData:     C3
  - Name:            '.text$mn'
    Characteristics: [ IMAGE_SCN_CNT_CODE, IMAGE_SCN_LNK_COMDAT, IMAGE_SCN_MEM_EXECUTE, IMAGE_SCN_MEM_READ ]
    Alignment:       16
    SectionData:     909090C3
  - Name:            .voltbl
    Characteristics: [ IMAGE_SCN_LNK_INFO, IMAGE_SCN_LNK_REMOVE, IMAGE_SCN_LNK_COMDAT ]
    Alignment:       1
    SectionData:     '00'
  - Name:            '.text$mn'
    Characteristics: [ IMAGE_SCN_CNT_CODE, IMAGE_SCN_LNK_COMDAT, IMAGE_SCN_MEM_EXECUTE, IMAGE_SCN_MEM_READ ]
    Alignment:       16
    SectionData:     909090C3
  - Name:            .voltbl
    Characteristics: [ IMAGE_SCN_LNK_INFO, IMAGE_SCN_LNK_REMOVE, IMAGE_SCN_LNK_COMDAT ]
    Alignment:       1
    SectionData:     '02'
  - Name:            '.text$mn'
    Characteristics: [ IMAGE_SCN_CNT_CODE, IMAGE_SCN_LNK_COMDAT, IMAGE_SCN_MEM_EXECUTE, IMAGE_SCN_MEM_READ ]
    Alignment:       16
    SectionData:     90C3
  - Name:            .data
    Characteristics: [ IMAGE_SCN_CNT_INITIALIZED_DATA, IMAGE_SCN_MEM_READ, IMAGE_SCN_MEM_WRITE ]
    Alignment:       8
    SectionData:     00000000000000000000000000000000000000000000000000000000000000000000000000000000
    Relocations:
      - VirtualAddress:  0
        SymbolName:      f1
        Type:            IMAGE_REL_AMD64_ADDR64
      - VirtualAddress:  8
        SymbolName:      f2
        Type:            IMAGE_REL_AMD64_ADDR64
      - VirtualAddress:  16
        SymbolName:      f3
        Type:            IMAGE_REL_AMD64_ADDR64
      - VirtualAddress:  24
        SymbolName:      f4
        Type:            IMAGE_REL_AMD64_ADDR64
      - VirtualAddress:  32
        SymbolName:      f5
        Type:            IMAGE_REL_AMD64_ADDR64
  - Name:            .rdata
    Characteristics: [ IMAGE_SCN_CNT_INITIALIZED_DATA, IMAGE_SCN_MEM_READ ]
    Alignment:       8
    SectionData:     3801000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000
    Relocations:
      - VirtualAddress:  256
        SymbolName:      __volatile_metadata
        Type:            IMAGE_REL_AMD64_ADDR64
      - VirtualAddress:  0
        SymbolName:      ptrs_keep
        Type:            IMAGE_REL_AMD64_ADDR32NB
symbols:
  - Name:            '@vol.md'
    Value:           3
    SectionNumber:   -1
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_NULL
    StorageClass:    IMAGE_SYM_CLASS_STATIC
  - Name:            main
    Value:           0
    SectionNumber:   1
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_FUNCTION
    StorageClass:    IMAGE_SYM_CLASS_EXTERNAL
  - Name:            '.text$mn'
    Value:           0
    SectionNumber:   2
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_NULL
    StorageClass:    IMAGE_SYM_CLASS_STATIC
    SectionDefinition:
      Length:          4
      NumberOfRelocations: 0
      NumberOfLinenumbers: 0
      CheckSum:        0
      Number:          2
      Selection:       IMAGE_COMDAT_SELECT_NODUPLICATES
  - Name:            f1
    Value:           0
    SectionNumber:   2
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_FUNCTION
    StorageClass:    IMAGE_SYM_CLASS_EXTERNAL
  - Name:            .voltbl
    Value:           0
    SectionNumber:   3
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_NULL
    StorageClass:    IMAGE_SYM_CLASS_STATIC
    SectionDefinition:
      Length:          1
      NumberOfRelocations: 0
      NumberOfLinenumbers: 0
      CheckSum:        0
      Number:          2
      Selection:       IMAGE_COMDAT_SELECT_ASSOCIATIVE
  - Name:            '.text$mn'
    Value:           0
    SectionNumber:   4
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_NULL
    StorageClass:    IMAGE_SYM_CLASS_STATIC
    SectionDefinition:
      Length:          4
      NumberOfRelocations: 0
      NumberOfLinenumbers: 0
      CheckSum:        0
      Number:          4
      Selection:       IMAGE_COMDAT_SELECT_NODUPLICATES
  - Name:            f2
    Value:           0
    SectionNumber:   4
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_FUNCTION
    StorageClass:    IMAGE_SYM_CLASS_EXTERNAL
  - Name:            .voltbl
    Value:           0
    SectionNumber:   5
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_NULL
    StorageClass:    IMAGE_SYM_CLASS_STATIC
    SectionDefinition:
      Length:          1
      NumberOfRelocations: 0
      NumberOfLinenumbers: 0
      CheckSum:        0
      Number:          4
      Selection:       IMAGE_COMDAT_SELECT_ASSOCIATIVE
  - Name:            '.text$mn'
    Value:           0
    SectionNumber:   6
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_NULL
    StorageClass:    IMAGE_SYM_CLASS_STATIC
    SectionDefinition:
      Length:          2
      NumberOfRelocations: 0
      NumberOfLinenumbers: 0
      CheckSum:        0
      Number:          6
      Selection:       IMAGE_COMDAT_SELECT_NODUPLICATES
  - Name:            f4
    Value:           0
    SectionNumber:   6
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_FUNCTION
    StorageClass:    IMAGE_SYM_CLASS_EXTERNAL
  - Name:            ptrs_keep
    Value:           0
    SectionNumber:   7
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_NULL
    StorageClass:    IMAGE_SYM_CLASS_EXTERNAL
  - Name:            _load_config_used
    Value:           0
    SectionNumber:   8
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_NULL
    StorageClass:    IMAGE_SYM_CLASS_EXTERNAL
  - Name:            __volatile_metadata
    Value:           0
    SectionNumber:   0
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_NULL
    StorageClass:    IMAGE_SYM_CLASS_EXTERNAL
  - Name:            f3
    Value:           0
    SectionNumber:   0
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_NULL
    StorageClass:    IMAGE_SYM_CLASS_EXTERNAL
  - Name:            f5
    Value:           0
    SectionNumber:   0
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_NULL
    StorageClass:    IMAGE_SYM_CLASS_EXTERNAL
...

#--- vol_b.yaml
--- !COFF
header:
  Machine:         IMAGE_FILE_MACHINE_AMD64
  Characteristics: []
sections:
  - Name:            '.text$mn'
    Characteristics: [ IMAGE_SCN_CNT_CODE, IMAGE_SCN_LNK_COMDAT, IMAGE_SCN_MEM_EXECUTE, IMAGE_SCN_MEM_READ ]
    Alignment:       16
    SectionData:     909090C3
  - Name:            .voltbl
    Characteristics: [ IMAGE_SCN_LNK_INFO, IMAGE_SCN_LNK_REMOVE, IMAGE_SCN_LNK_COMDAT ]
    Alignment:       1
    SectionData:     '00'
symbols:
  - Name:            '@vol.md'
    Value:           3
    SectionNumber:   -1
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_NULL
    StorageClass:    IMAGE_SYM_CLASS_STATIC
  - Name:            '.text$mn'
    Value:           0
    SectionNumber:   1
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_NULL
    StorageClass:    IMAGE_SYM_CLASS_STATIC
    SectionDefinition:
      Length:          4
      NumberOfRelocations: 0
      NumberOfLinenumbers: 0
      CheckSum:        0
      Number:          1
      Selection:       IMAGE_COMDAT_SELECT_NODUPLICATES
  - Name:            f3
    Value:           0
    SectionNumber:   1
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_FUNCTION
    StorageClass:    IMAGE_SYM_CLASS_EXTERNAL
  - Name:            .voltbl
    Value:           0
    SectionNumber:   2
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_NULL
    StorageClass:    IMAGE_SYM_CLASS_STATIC
    SectionDefinition:
      Length:          1
      NumberOfRelocations: 0
      NumberOfLinenumbers: 0
      CheckSum:        0
      Number:          1
      Selection:       IMAGE_COMDAT_SELECT_ASSOCIATIVE
...

#--- nonvol.yaml
--- !COFF
header:
  Machine:         IMAGE_FILE_MACHINE_AMD64
  Characteristics: []
sections:
  - Name:            '.text$mn'
    Characteristics: [ IMAGE_SCN_CNT_CODE, IMAGE_SCN_LNK_COMDAT, IMAGE_SCN_MEM_EXECUTE, IMAGE_SCN_MEM_READ ]
    Alignment:       16
    SectionData:     90C3
symbols:
  - Name:            '.text$mn'
    Value:           0
    SectionNumber:   1
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_NULL
    StorageClass:    IMAGE_SYM_CLASS_STATIC
    SectionDefinition:
      Length:          2
      NumberOfRelocations: 0
      NumberOfLinenumbers: 0
      CheckSum:        0
      Number:          1
      Selection:       IMAGE_COMDAT_SELECT_NODUPLICATES
  - Name:            f5
    Value:           0
    SectionNumber:   1
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_FUNCTION
    StorageClass:    IMAGE_SYM_CLASS_EXTERNAL
...
