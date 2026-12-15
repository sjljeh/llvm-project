# REQUIRES: x86
# RUN: llvm-mc -triple=x86_64-windows-msvc %s -filetype=obj -o %t.obj

# Under /SUBSYSTEM:NATIVE (with or without /DRIVER), .rsrc defaults to
# IMAGE_SCN_MEM_DISCARDABLE (0x42000040), matching link.exe.
# RUN: lld-link /driver /subsystem:native /entry:main /nodefaultlib /out:%t-drv.sys %t.obj
# RUN: llvm-readobj --sections %t-drv.sys | FileCheck --check-prefix=DRV %s
# RUN: lld-link /subsystem:native /entry:main /nodefaultlib /out:%t-nat.sys %t.obj
# RUN: llvm-readobj --sections %t-nat.sys | FileCheck --check-prefix=DRV %s

# DRV:      Name: .rsrc
# DRV:      Characteristics [ (0x42000040)
# DRV-NEXT:   IMAGE_SCN_CNT_INITIALIZED_DATA (0x40)
# DRV-NEXT:   IMAGE_SCN_MEM_DISCARDABLE (0x2000000)
# DRV-NEXT:   IMAGE_SCN_MEM_READ (0x40000000)
# DRV-NEXT: ]

# /SECTION:.rsrc,!D overrides the /SUBSYSTEM:NATIVE DISCARDABLE default so
# /DRIVER marks .rsrc NOT_PAGED (0x48000040). Same for /SUBSYSTEM:CONSOLE /DRIVER.
# RUN: lld-link /driver /subsystem:native /section:.rsrc,!D /entry:main /nodefaultlib /out:%t-nodisc.sys %t.obj
# RUN: llvm-readobj --sections %t-nodisc.sys | FileCheck --check-prefix=NOTPAGED %s
# RUN: lld-link /driver /subsystem:console /entry:main /nodefaultlib /out:%t-condrv.sys %t.obj
# RUN: llvm-readobj --sections %t-condrv.sys | FileCheck --check-prefix=NOTPAGED %s

# NOTPAGED:      Name: .rsrc
# NOTPAGED:      Characteristics [ (0x48000040)
# NOTPAGED-NEXT:   IMAGE_SCN_CNT_INITIALIZED_DATA (0x40)
# NOTPAGED-NEXT:   IMAGE_SCN_MEM_NOT_PAGED (0x8000000)
# NOTPAGED-NEXT:   IMAGE_SCN_MEM_READ (0x40000000)
# NOTPAGED-NEXT: ]

# Without /SUBSYSTEM:NATIVE or /DRIVER, .rsrc is plain READ (0x40000040).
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
