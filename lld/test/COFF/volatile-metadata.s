# REQUIRES: x86
# RUN: rm -rf %t.dir && split-file %s %t.dir
# RUN: yaml2obj %t.dir/vol1.yaml -o %t.dir/vol1.obj
# RUN: yaml2obj %t.dir/nonvol.yaml -o %t.dir/nonvol.obj
# RUN: yaml2obj %t.dir/vol2.yaml -o %t.dir/vol2.obj
# RUN: yaml2obj %t.dir/nonassoc.yaml -o %t.dir/nonassoc.obj

# RUN: lld-link /entry:main /subsystem:console /nodefaultlib /opt:noref \
# RUN:   /out:%t.dir/out.exe %t.dir/vol1.obj %t.dir/nonvol.obj %t.dir/vol2.obj
# RUN: %python %t.dir/check_voltmd.py %t.dir/out.exe | FileCheck %s --check-prefix=CHECK

# Non-associative .voltbl (default cl /volatileMetadata without /Gy):
# RUN: lld-link /entry:main /subsystem:console /nodefaultlib /opt:noref \
# RUN:   /out:%t.dir/nonassoc.exe %t.dir/vol1.obj %t.dir/nonassoc.obj
# RUN: %python %t.dir/check_voltmd.py %t.dir/nonassoc.exe | FileCheck %s --check-prefix=NONASSOC

# NONASSOC: Size=24 MinVer=0x8003 MaxVer=0x8003
# NONASSOC: AccessCount=5
# NONASSOC: RangeCount=1
# NONASSOC: AllAccessesInRanges=True

# CHECK: Size=24 MinVer=0x8003 MaxVer=0x8003
# CHECK: AccessCount=4
# CHECK: RangeCount=2
# CHECK: AllAccessesInRanges=True

# /emitvolatilemetadata:no suppresses VolatileMetadataPointer.
# RUN: lld-link /entry:main /subsystem:console /nodefaultlib /opt:noref \
# RUN:   /emitvolatilemetadata:no /out:%t.dir/novolt.exe %t.dir/vol1.obj %t.dir/nonvol.obj %t.dir/vol2.obj
# RUN: llvm-readobj --coff-load-config %t.dir/novolt.exe | FileCheck %s --check-prefix=NOVOLT
# NOVOLT: VolatileMetadataPointer: 0x0

#--- check_voltmd.py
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
    secs.append((va, vs, rptr, rsz))
def r2o(rva):
    for va, vs, rptr, rsz in secs:
        if va <= rva < va + max(vs, rsz):
            return rptr + (rva - va)
    raise RuntimeError(f'bad RVA {rva:#x}')

lc_off = r2o(lc_rva)
volt_va = struct.unpack_from('<Q', data, lc_off + 0x100)[0]
assert volt_va != 0, 'VolatileMetadataPointer is 0'
voff = r2o(volt_va - imgbase)
vsz, minv, maxv, acc_rva, acc_sz, rng_rva, rng_sz = struct.unpack_from('<IHHIIII', data, voff)
print(f'Size={vsz} MinVer={minv:#x} MaxVer={maxv:#x}')
assert acc_sz % 4 == 0 and rng_sz % 8 == 0
accs = [struct.unpack_from('<I', data, r2o(acc_rva) + i * 4)[0] for i in range(acc_sz // 4)]
rngs = [struct.unpack_from('<II', data, r2o(rng_rva) + i * 8) for i in range(rng_sz // 8)]
assert accs == sorted(accs) and len(accs) == len(set(accs))
in_ranges = all(any(start <= a < start + sz for start, sz in rngs) for a in accs)
print(f'AccessCount={len(accs)}')
print(f'RangeCount={len(rngs)}')
print(f'AllAccessesInRanges={in_ranges}')

#--- vol1.yaml
--- !COFF
header:
  Machine:         IMAGE_FILE_MACHINE_AMD64
  Characteristics: []
sections:
  - Name:            '.text$mn'
    Characteristics: [ IMAGE_SCN_CNT_CODE, IMAGE_SCN_LNK_COMDAT, IMAGE_SCN_MEM_EXECUTE, IMAGE_SCN_MEM_READ ]
    Alignment:       16
    SectionData:     909090909090909090909090909090C3
  - Name:            .voltbl
    Characteristics: [ IMAGE_SCN_LNK_INFO, IMAGE_SCN_LNK_REMOVE, IMAGE_SCN_LNK_COMDAT ]
    Alignment:       1
    SectionData:     0208
  - Name:            .rdata
    Characteristics: [ IMAGE_SCN_CNT_INITIALIZED_DATA, IMAGE_SCN_MEM_READ ]
    Alignment:       8
    SectionData:     380100000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000
    Relocations:
      - VirtualAddress:  256
        SymbolName:      __volatile_metadata
        Type:            IMAGE_REL_AMD64_ADDR64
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
      Length:          16
      NumberOfRelocations: 0
      NumberOfLinenumbers: 0
      CheckSum:        0
      Number:          1
      Selection:       IMAGE_COMDAT_SELECT_NODUPLICATES
  - Name:            main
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
      Length:          2
      NumberOfRelocations: 0
      NumberOfLinenumbers: 0
      CheckSum:        0
      Number:          1
      Selection:       IMAGE_COMDAT_SELECT_ASSOCIATIVE
  - Name:            .rdata
    Value:           0
    SectionNumber:   3
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_NULL
    StorageClass:    IMAGE_SYM_CLASS_STATIC
    SectionDefinition:
      Length:          312
      NumberOfRelocations: 1
      NumberOfLinenumbers: 0
      CheckSum:        0
      Number:          3
  - Name:            _load_config_used
    Value:           0
    SectionNumber:   3
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_NULL
    StorageClass:    IMAGE_SYM_CLASS_EXTERNAL
  - Name:            __volatile_metadata
    Value:           0
    SectionNumber:   0
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_NULL
    StorageClass:    IMAGE_SYM_CLASS_EXTERNAL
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
    SectionData:     909090C3
symbols:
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
  - Name:            nonvol_fn
    Value:           0
    SectionNumber:   1
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_FUNCTION
    StorageClass:    IMAGE_SYM_CLASS_EXTERNAL
...

#--- vol2.yaml
--- !COFF
header:
  Machine:         IMAGE_FILE_MACHINE_AMD64
  Characteristics: []
sections:
  - Name:            '.text$mn'
    Characteristics: [ IMAGE_SCN_CNT_CODE, IMAGE_SCN_LNK_COMDAT, IMAGE_SCN_MEM_EXECUTE, IMAGE_SCN_MEM_READ ]
    Alignment:       16
    SectionData:     909090909090909090909090909090C3
  - Name:            .voltbl
    Characteristics: [ IMAGE_SCN_LNK_INFO, IMAGE_SCN_LNK_REMOVE, IMAGE_SCN_LNK_COMDAT ]
    Alignment:       2
    SectionData:     04000A00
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
      Length:          16
      NumberOfRelocations: 0
      NumberOfLinenumbers: 0
      CheckSum:        0
      Number:          1
      Selection:       IMAGE_COMDAT_SELECT_NODUPLICATES
  - Name:            vol2_fn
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
      Length:          4
      NumberOfRelocations: 0
      NumberOfLinenumbers: 0
      CheckSum:        0
      Number:          1
      Selection:       IMAGE_COMDAT_SELECT_ASSOCIATIVE
...

#--- nonassoc.yaml
--- !COFF
header:
  Machine:         IMAGE_FILE_MACHINE_AMD64
  Characteristics: []
sections:
  - Name:            '.text$mn'
    Characteristics: [ IMAGE_SCN_CNT_CODE, IMAGE_SCN_MEM_EXECUTE, IMAGE_SCN_MEM_READ ]
    Alignment:       16
    SectionData:     909090909090909090909090909090C3909090909090909090909090909090C3
  - Name:            .voltbl
    Characteristics: [ IMAGE_SCN_LNK_INFO, IMAGE_SCN_LNK_REMOVE ]
    Alignment:       4
    # [0xFFFFFFFF, symIdx=3 (static_fn @ +0), off=2]
    # [0xFFFFFFFF, symIdx=4 (ext_fn @ +16), off=4, off=8]
    SectionData:     FFFFFFFF0300000002000000FFFFFFFF040000000400000008000000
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
      Length:          32
      NumberOfRelocations: 0
      NumberOfLinenumbers: 0
      CheckSum:        0
      Number:          0
  - Name:            static_fn
    Value:           0
    SectionNumber:   1
    SimpleType:      IMAGE_SYM_TYPE_NULL
    ComplexType:     IMAGE_SYM_DTYPE_FUNCTION
    StorageClass:    IMAGE_SYM_CLASS_STATIC
  - Name:            ext_fn
    Value:           16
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
      Length:          28
      NumberOfRelocations: 0
      NumberOfLinenumbers: 0
      CheckSum:        0
      Number:          0
...
