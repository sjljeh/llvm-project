# REQUIRES: x86
# RUN: split-file %s %t.dir
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj -o %t.mixed.obj %t.dir/mixed.s
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj -o %t.bssonly.obj %t.dir/bssonly.s

# Standard paged PE (/align:4096 /filealign:512): trailing merged .bss is not
# written to disk, and FileAlignment stays 512.
# RUN: lld-link /driver /nodefaultlib /entry:main /align:4096 /filealign:512 /out:%t.4096.exe %t.mixed.obj
# RUN: llvm-readobj --file-headers --sections %t.4096.exe | FileCheck %s --check-prefix=PAGED
# PAGED: SectionAlignment: 4096
# PAGED: FileAlignment: 512
# PAGED: Name: .data
# PAGED-NEXT: VirtualSize: 0x2004
# PAGED-NEXT: VirtualAddress: 0x2000
# PAGED-NEXT: RawDataSize: 0x200
# PAGED: Name: .after
# PAGED: VirtualAddress: 0x5000
# PAGED: Name: .mybss
# PAGED-NEXT: VirtualSize: 0x1000
# PAGED-NEXT: VirtualAddress: 0x6000
# PAGED-NEXT: RawDataSize: 0x0
# PAGED-NEXT: PointerToRawData: 0x0

# Flat PE (/align:2048 /filealign:512): FileAlignment is forced to match
# SectionAlignment (2048), .data writes its full virtual size including merged
# .bss, and pure uninitialized .mybss stays zero raw size.
# RUN: lld-link /driver /nodefaultlib /entry:main /align:2048 /filealign:512 /out:%t.2048.exe %t.mixed.obj
# RUN: llvm-readobj --file-headers --sections %t.2048.exe | FileCheck %s --check-prefix=FLAT2048
# FLAT2048: SectionAlignment: 2048
# FLAT2048: FileAlignment: 2048
# FLAT2048: Name: .text
# FLAT2048: VirtualAddress: 0x800
# FLAT2048: RawDataSize: 0x800
# FLAT2048: PointerToRawData: 0x800
# FLAT2048: Name: .data
# FLAT2048-NEXT: VirtualSize: 0x2004
# FLAT2048-NEXT: VirtualAddress: 0x1000
# FLAT2048-NEXT: RawDataSize: 0x2800
# FLAT2048-NEXT: PointerToRawData: 0x1000
# FLAT2048: Name: .after
# FLAT2048: VirtualAddress: 0x3800
# FLAT2048: RawDataSize: 0x800
# FLAT2048: PointerToRawData: 0x3800
# FLAT2048: Name: .mybss
# FLAT2048-NEXT: VirtualSize: 0x1000
# FLAT2048-NEXT: VirtualAddress: 0x4000
# FLAT2048-NEXT: RawDataSize: 0x0
# FLAT2048-NEXT: PointerToRawData: 0x0

# Flat PE (/align:512 /filealign:256): FileAlignment is raised to 512 and
# .data writes full zero-padded raw data.
# RUN: lld-link /driver /nodefaultlib /entry:main /align:512 /filealign:256 /out:%t.512.exe %t.mixed.obj
# RUN: llvm-readobj --file-headers --sections %t.512.exe | FileCheck %s --check-prefix=FLAT512
# FLAT512: SectionAlignment: 512
# FLAT512: FileAlignment: 512
# FLAT512: Name: .data
# FLAT512-NEXT: VirtualSize: 0x2004
# FLAT512-NEXT: VirtualAddress: 0x600
# FLAT512-NEXT: RawDataSize: 0x2200
# FLAT512-NEXT: PointerToRawData: 0x600
# FLAT512: Name: .after
# FLAT512: VirtualAddress: 0x2800
# FLAT512: PointerToRawData: 0x2800

# .data containing only merged .bss: 0 raw data at /align:4096, full raw data
# at /align:512 (matching link.exe because .data has CNT_INITIALIZED_DATA).
# RUN: lld-link /driver /nodefaultlib /entry:main /align:4096 /out:%t.bss4096.exe %t.bssonly.obj
# RUN: llvm-readobj --sections %t.bss4096.exe | FileCheck %s --check-prefix=BSSONLY4096
# BSSONLY4096: Name: .data
# BSSONLY4096-NEXT: VirtualSize: 0x1000
# BSSONLY4096-NEXT: VirtualAddress: 0x2000
# BSSONLY4096-NEXT: RawDataSize: 0x0
# BSSONLY4096-NEXT: PointerToRawData: 0x0

# RUN: lld-link /driver /nodefaultlib /entry:main /align:512 /out:%t.bss512.exe %t.bssonly.obj
# RUN: llvm-readobj --sections %t.bss512.exe | FileCheck %s --check-prefix=BSSONLY512
# BSSONLY512: Name: .data
# BSSONLY512-NEXT: VirtualSize: 0x1000
# BSSONLY512-NEXT: VirtualAddress: 0x400
# BSSONLY512-NEXT: RawDataSize: 0x1000
# BSSONLY512-NEXT: PointerToRawData: 0x400

#--- mixed.s
.text
.globl main
main:
  ret

.data
  .long 0x12345678

.bss
  .zero 0x2000

.section .after,"drw"
  .long 1

.section .mybss,"bw"
  .zero 0x1000

#--- bssonly.s
.text
.globl main
main:
  ret

.bss
  .zero 0x1000
