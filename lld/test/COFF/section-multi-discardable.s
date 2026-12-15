# REQUIRES: x86
# RUN: llvm-mc -triple=x86_64-windows-msvc %s -filetype=obj -o %t.obj

# Repeated /section: flags accumulate (S + D keeps both S and D, and moves
# .secRW to the end of the loaded sections because it is DISCARDABLE).
# RUN: lld-link /out:%t1.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /section:.secRW,S /section:.secRW,D %t.obj
# RUN: llvm-readobj --sections %t1.exe | FileCheck %s --check-prefix=SD

# SD:      Name: .text
# SD:      Name: .secX
# SD:      Name: .secRW
# SD:      Characteristics [
# SD-NEXT:   IMAGE_SCN_CNT_INITIALIZED_DATA
# SD-NEXT:   IMAGE_SCN_MEM_DISCARDABLE
# SD-NEXT:   IMAGE_SCN_MEM_READ
# SD-NEXT:   IMAGE_SCN_MEM_SHARED
# SD-NEXT:   IMAGE_SCN_MEM_WRITE
# SD-NEXT: ]

# /section:.secRW,R followed by /section:.secRW,S keeps R-only (W cleared) and adds S.
# RUN: lld-link /out:%t2.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /section:.secRW,R /section:.secRW,S %t.obj
# RUN: llvm-readobj --sections %t2.exe | FileCheck %s --check-prefix=RS

# RS:      Name: .secRW
# RS:      Characteristics [
# RS-NEXT:   IMAGE_SCN_CNT_INITIALIZED_DATA
# RS-NEXT:   IMAGE_SCN_MEM_READ
# RS-NEXT:   IMAGE_SCN_MEM_SHARED
# RS-NEXT: ]

# /section:.secRW,S followed by /section:.secRW,!S clears S while keeping R|W.
# RUN: lld-link /out:%t3.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /section:.secRW,S /section:.secRW,!S %t.obj
# RUN: llvm-readobj --sections %t3.exe | FileCheck %s --check-prefix=UNSET-S

# UNSET-S:      Name: .secRW
# UNSET-S:      Characteristics [
# UNSET-S-NEXT:   IMAGE_SCN_CNT_INITIALIZED_DATA
# UNSET-S-NEXT:   IMAGE_SCN_MEM_READ
# UNSET-S-NEXT:   IMAGE_SCN_MEM_WRITE
# UNSET-S-NEXT: ]

.text
.globl main
main:
  ret

.section .secRW,"drw"
.long 1

.section .secX,"xr"
.globl other_fn
other_fn:
  ret
