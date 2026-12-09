# REQUIRES: x86
# RUN: llvm-mc -triple=x86_64-windows-msvc %s -filetype=obj -o %t.obj

# Under /DRIVER, .rsrc must be marked IMAGE_SCN_MEM_DISCARDABLE (0x42000040)
# and NOT IMAGE_SCN_MEM_NOT_PAGED, matching link.exe.
# RUN: lld-link /driver /subsystem:native /entry:main /nodefaultlib /out:%t-drv.sys %t.obj
# RUN: llvm-readobj --sections %t-drv.sys | FileCheck --check-prefix=DRV %s

# DRV:      Name: .rsrc
# DRV:      Characteristics [ (0x42000040)
# DRV-NEXT:   IMAGE_SCN_CNT_INITIALIZED_DATA (0x40)
# DRV-NEXT:   IMAGE_SCN_MEM_DISCARDABLE (0x2000000)
# DRV-NEXT:   IMAGE_SCN_MEM_READ (0x40000000)
# DRV-NEXT: ]

# Without /DRIVER, .rsrc must NOT be marked IMAGE_SCN_MEM_DISCARDABLE (0x40000040).
# RUN: lld-link /subsystem:console /entry:main /nodefaultlib /out:%t-user.exe %t.obj
# RUN: llvm-readobj --sections %t-user.exe | FileCheck --check-prefix=USER %s

# USER:      Name: .rsrc
# USER:      Characteristics [ (0x40000040)
# USER-NEXT:   IMAGE_SCN_CNT_INITIALIZED_DATA (0x40)
# USER-NEXT:   IMAGE_SCN_MEM_READ (0x40000000)
# USER-NEXT: ]

        .text
        .globl main
main:
        retq

        .section .rsrc$01,"dr"
        .long 0, 0, 0, 0
