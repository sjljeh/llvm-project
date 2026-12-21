# REQUIRES: x86
# RUN: llvm-mc -triple=x86_64-windows-msvc %s -filetype=obj -o %t.obj

# 1. /DRIVER: auto-checksum, NOT_PAGED on .text/.rdata, PAGE left paged, INIT DISCARDABLE and sorted last.
# RUN: lld-link /driver /subsystem:native /entry:main /nodefaultlib /out:%t-drv.sys %t.obj
# RUN: llvm-readobj --file-headers --sections %t-drv.sys | FileCheck %s --check-prefix=DRV

# 1b. /DRIVER enforces NOT_PAGED on non-PAGE non-discardable sections even with /SECTION:...,P.
# RUN: lld-link /driver /subsystem:native /section:.rdata,RWE /entry:main /nodefaultlib /out:%t-drv-sec.sys %t.obj
# RUN: llvm-readobj --sections %t-drv-sec.sys | FileCheck %s --check-prefix=DRVSEC
# RUN: lld-link /driver /subsystem:native /section:.rdata,RWEP /entry:main /nodefaultlib /out:%t-drv-secp.sys %t.obj
# RUN: llvm-readobj --sections %t-drv-secp.sys | FileCheck %s --check-prefix=DRVSECP

# DRVSEC:      Name: .rdata
# DRVSEC:        IMAGE_SCN_MEM_EXECUTE
# DRVSEC:        IMAGE_SCN_MEM_NOT_PAGED
# DRVSEC:        IMAGE_SCN_MEM_READ
# DRVSEC:        IMAGE_SCN_MEM_WRITE
# DRVSECP:     Name: .rdata
# DRVSECP:       IMAGE_SCN_MEM_EXECUTE
# DRVSECP:       IMAGE_SCN_MEM_NOT_PAGED
# DRVSECP:       IMAGE_SCN_MEM_READ
# DRVSECP:       IMAGE_SCN_MEM_WRITE

# DRV-NOT: CheckSum: 0x0{{$}}
# DRV:     CheckSum: 0x{{[0-9A-Fa-f]+}}
# DRV-NOT: IMAGE_DLL_CHARACTERISTICS_TERMINAL_SERVER_AWARE
# DRV:     Name: .text
# DRV:       IMAGE_SCN_MEM_NOT_PAGED
# DRV:     Name: .rdata
# DRV:       IMAGE_SCN_MEM_NOT_PAGED
# DRV:     Name: PAGE
# DRV-NOT:   IMAGE_SCN_MEM_NOT_PAGED
# DRV:     Name: INIT
# DRV:       IMAGE_SCN_MEM_DISCARDABLE

# 1c. /DRIVER clears TERMINAL_SERVER_AWARE even with /subsystem:console.
# RUN: lld-link /driver /subsystem:console /entry:main /nodefaultlib /out:%t-drv-con.exe %t.obj
# RUN: llvm-readobj --file-headers %t-drv-con.exe | FileCheck %s --check-prefix=DRVCON
# DRVCON-NOT: IMAGE_DLL_CHARACTERISTICS_TERMINAL_SERVER_AWARE

# 2. WDM driver: implies /subsystem:native, OS=1.10, Sub=1.10, no TSAWARE, CheckSum=0 unless /subsystem:native or /release, /align:64 clamps FileAlignment=64 with no LNK4108 warning.
# RUN: lld-link /driver:wdm /align:64 /entry:main /nodefaultlib /out:%t-wdm.sys %t.obj 2>&1 | count 0
# RUN: llvm-readobj --file-headers %t-wdm.sys | FileCheck %s --check-prefix=WDM

# WDM:     SectionAlignment: 64
# WDM:     FileAlignment: 64
# WDM:     MajorOperatingSystemVersion: 1
# WDM:     MinorOperatingSystemVersion: 10
# WDM:     MajorSubsystemVersion: 1
# WDM:     MinorSubsystemVersion: 10
# WDM:     CheckSum: 0x0{{$}}
# WDM:     Subsystem: IMAGE_SUBSYSTEM_NATIVE
# WDM:     Characteristics [
# WDM-NOT:   IMAGE_DLL_CHARACTERISTICS_TERMINAL_SERVER_AWARE
# WDM:       IMAGE_DLL_CHARACTERISTICS_WDM_DRIVER

# 2b. /DRIVER:WDM preserves explicit /SUBSYSTEM version for OSVersion, and defaults to 1.0 on 32-bit.
# RUN: lld-link /driver:wdm /subsystem:native,5.02 /entry:main /nodefaultlib /out:%t-wdm502.sys %t.obj
# RUN: llvm-readobj --file-headers %t-wdm502.sys | FileCheck %s --check-prefix=WDM502
# WDM502:  MajorOperatingSystemVersion: 5
# WDM502:  MinorOperatingSystemVersion: 2
# WDM502:  MajorSubsystemVersion: 5
# WDM502:  MinorSubsystemVersion: 2
# RUN: llvm-mc -triple=i386-windows-msvc %s -filetype=obj -o %t32.obj
# RUN: lld-link /driver:wdm /entry:main /nodefaultlib /safeseh:no /out:%t-wdm32.sys %t32.obj
# RUN: llvm-readobj --file-headers %t-wdm32.sys | FileCheck %s --check-prefix=WDM32
# WDM32:   MajorOperatingSystemVersion: 1
# WDM32:   MinorOperatingSystemVersion: 0
# WDM32:   MajorSubsystemVersion: 1
# WDM32:   MinorSubsystemVersion: 0
# RUN: lld-link /driver:wdm /subsystem:native,5.02 /entry:main /nodefaultlib /safeseh:no /out:%t-wdm32-502.sys %t32.obj
# RUN: llvm-readobj --file-headers %t-wdm32-502.sys | FileCheck %s --check-prefix=WDM502

# 3. /SUBSYSTEM:EFI_APPLICATION: IMAGE_FILE_DLL, DllChars=0, OS=0.0, Sub=1.0, valid checksum.
# RUN: lld-link /subsystem:efi_application /entry:main /nodefaultlib /out:%t.efi %t.obj
# RUN: llvm-readobj --file-headers %t.efi | FileCheck %s --check-prefix=EFI

# EFI:     Characteristics [
# EFI:       IMAGE_FILE_DLL
# EFI:     ]
# EFI:     ImageBase: 0x180000000
# EFI:     MajorOperatingSystemVersion: 0
# EFI:     MinorOperatingSystemVersion: 0
# EFI:     MajorSubsystemVersion: 1
# EFI:     MinorSubsystemVersion: 0
# EFI-NOT: CheckSum: 0x0{{$}}
# EFI:     CheckSum: 0x{{[0-9A-Fa-f]+}}
# EFI:     Subsystem: IMAGE_SUBSYSTEM_EFI_APPLICATION
# EFI:     Characteristics [ (0x0)
# EFI-NEXT: ]

# 3b. 32-bit /SUBSYSTEM:EFI_APPLICATION defaults ImageBase to 0x10000000 (matching link.exe).
# RUN: lld-link /subsystem:efi_application /entry:main /nodefaultlib /safeseh:no /out:%t32.efi %t32.obj
# RUN: llvm-readobj --file-headers %t32.efi | FileCheck %s --check-prefix=EFI32
# EFI32:   Characteristics [
# EFI32:     IMAGE_FILE_DLL
# EFI32:   ]
# EFI32:   ImageBase: 0x10000000
# EFI32:   Subsystem: IMAGE_SUBSYSTEM_EFI_APPLICATION

# 4. /SUBSYSTEM:EFI_ROM: FileAlignment=16 + EFI defaults.
# RUN: lld-link /subsystem:efi_rom /entry:main /nodefaultlib /out:%t-rom.efi %t.obj
# RUN: llvm-readobj --file-headers %t-rom.efi | FileCheck %s --check-prefix=EFIROM

# EFIROM:  Characteristics [
# EFIROM:    IMAGE_FILE_DLL
# EFIROM:  ]
# EFIROM:  FileAlignment: 16
# EFIROM:  MajorOperatingSystemVersion: 0
# EFIROM:  MinorOperatingSystemVersion: 0
# EFIROM:  MajorSubsystemVersion: 1
# EFIROM:  MinorSubsystemVersion: 0
# EFIROM-NOT: CheckSum: 0x0{{$}}
# EFIROM:  CheckSum: 0x{{[0-9A-Fa-f]+}}
# EFIROM:  Characteristics [ (0x0)
# EFIROM-NEXT: ]

# 5. /SUBSYSTEM:BOOT_APPLICATION: DllChars=0, OS=0.0, Sub=1.0, valid checksum, not DLL.
# RUN: lld-link /subsystem:boot_application /entry:main /nodefaultlib /out:%t-boot.efi %t.obj
# RUN: llvm-readobj --file-headers %t-boot.efi | FileCheck %s --check-prefix=BOOT

# BOOT:     Characteristics [
# BOOT-NOT:   IMAGE_FILE_DLL
# BOOT:     ]
# BOOT:     MajorOperatingSystemVersion: 0
# BOOT:     MinorOperatingSystemVersion: 0
# BOOT:     MajorSubsystemVersion: 1
# BOOT:     MinorSubsystemVersion: 0
# BOOT-NOT: CheckSum: 0x0{{$}}
# BOOT:     CheckSum: 0x{{[0-9A-Fa-f]+}}
# BOOT:     Subsystem: {{IMAGE_SUBSYSTEM_WINDOWS_BOOT_APPLICATION|0x10}}
# BOOT:     Characteristics [ (0x0)
# BOOT-NEXT: ]

# 6. POSIX subsystem - OS=0.0, Sub=19.90, no TSAWARE.
# RUN: lld-link /subsystem:posix /entry:main /nodefaultlib /out:%t-posix.exe %t.obj
# RUN: llvm-readobj --file-headers %t-posix.exe | FileCheck %s --check-prefix=POSIX

# POSIX:     MajorOperatingSystemVersion: 0
# POSIX:     MinorOperatingSystemVersion: 0
# POSIX:     MajorSubsystemVersion: 19
# POSIX:     MinorSubsystemVersion: 90
# POSIX:     Subsystem: IMAGE_SUBSYSTEM_POSIX_CUI
# POSIX:     Characteristics [
# POSIX-NOT:   IMAGE_DLL_CHARACTERISTICS_TERMINAL_SERVER_AWARE
# POSIX:     ]

.text
.globl main, _main
main:
_main:
  call paged_fn
  call init_fn
  ret

.section .rdata,"dr"
.long 0x12345678

.section INIT,"xr"
.globl init_fn
init_fn:
  ret

.section PAGE,"xr"
.globl paged_fn
paged_fn:
  ret
