# REQUIRES: x86
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj -o %t.obj %s

# /section:.mysec,RW,ALIGN=8192 sets attributes and aligns VirtualAddress to 0x4000.
# RUN: lld-link /out:%t1.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /section:.mysec,RW,ALIGN=8192 %t.obj 2>&1 | FileCheck --check-prefix=WARNS %s
# RUN: llvm-readobj --sections %t1.exe | FileCheck --check-prefix=SEC-RW %s

# WARNS: warning: /section:.mysec,ALIGN=8192 specified without /driver; image may not run [LNK4108]
# WARNS: warning: /section:.mysec,ALIGN=8192 exceeds 4096 [LNK4226]

# SEC-RW:      Name: .mysec
# SEC-RW-NEXT: VirtualSize:
# SEC-RW-NEXT: VirtualAddress: 0x4000
# SEC-RW:      Characteristics [
# SEC-RW-NEXT:   IMAGE_SCN_CNT_INITIALIZED_DATA
# SEC-RW-NEXT:   IMAGE_SCN_MEM_READ
# SEC-RW-NEXT:   IMAGE_SCN_MEM_WRITE
# SEC-RW-NEXT: ]

# /section:.mysec,,ALIGN=8192 omits attributes (preserving existing R-only attrs)
# and aligns VirtualAddress to 0x4000; /ignore:4108,4226 suppresses warnings.
# RUN: lld-link /out:%t2.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /ignore:4108,4226 /section:.mysec,,ALIGN=8192 %t.obj 2>&1 | \
# RUN:   FileCheck --allow-empty --check-prefix=NOWARN %s
# RUN: llvm-readobj --sections %t2.exe | FileCheck --check-prefix=SEC-KEEP %s

# NOWARN-NOT: warning:
# SEC-KEEP:      Name: .mysec
# SEC-KEEP-NEXT: VirtualSize:
# SEC-KEEP-NEXT: VirtualAddress: 0x4000
# SEC-KEEP:      Characteristics [
# SEC-KEEP-NEXT:   IMAGE_SCN_CNT_INITIALIZED_DATA
# SEC-KEEP-NEXT:   IMAGE_SCN_MEM_READ
# SEC-KEEP-NEXT: ]

# /driver /align:32 /section:.mysec,RW,ALIGN=64 aligns .mysec to 64 bytes without warnings.
# RUN: lld-link /out:%t3.sys /entry:main /subsystem:native /nodefaultlib \
# RUN:   /driver /align:32 /section:.mysec,RW,ALIGN=64 %t.obj 2>&1 | \
# RUN:   FileCheck --allow-empty --check-prefix=NOWARN %s
# RUN: llvm-readobj --sections %t3.sys | FileCheck --check-prefix=SEC-DRV %s

# SEC-DRV:      Name: .mysec
# SEC-DRV-NEXT: VirtualSize:
# SEC-DRV-NEXT: VirtualAddress: 0x{{[0-9A-Fa-f]*[048Cc]0$}}

# Alignment < global section alignment errors.
# RUN: not lld-link /out:%t4.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /section:.mysec,RW,ALIGN=64 %t.obj 2>&1 | FileCheck --check-prefix=TOO-SMALL %s
# TOO-SMALL: error: /section:.mysec: alignment (64) must be greater than or equal to section alignment (4096)

# Non-power-of-two alignment errors.
# RUN: env LLD_IN_TEST=1 not lld-link /out:%t5.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /section:.mysec,RW,ALIGN=5000 %t.obj 2>&1 | FileCheck --check-prefix=BAD-ALIGN %s
# BAD-ALIGN: /section: invalid alignment: .mysec,RW,ALIGN=5000

# Alignments exceeding 0x10000 (64 KiB) error to prevent 32-bit RVA overflow.
# RUN: env LLD_IN_TEST=1 not lld-link /out:%t6.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /section:.mysec,RW,ALIGN=0x20000 %t.obj 2>&1 | FileCheck --check-prefix=TOO-BIG %s
# RUN: env LLD_IN_TEST=1 not lld-link /out:%t7.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /section:.mysec,ALIGN=0x100000000 %t.obj 2>&1 | FileCheck --check-prefix=TOO-BIG-4G %s
# TOO-BIG: /section: invalid alignment: .mysec,RW,ALIGN=0x20000
# TOO-BIG-4G: /section: invalid alignment: .mysec,ALIGN=0x100000000

.text
.globl main
main:
  ret

.section .rdata,"dr"
.long 0x11111111

.section .mysec,"dr"
.long 0x12345678
