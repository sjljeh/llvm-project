# REQUIRES: x86, arm, aarch64
# RUN: split-file %s %t.dir
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj %t.dir/x64.s -o %t.x64.obj
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj %t.dir/x64_addr32.s -o %t.addr32.obj
# RUN: llvm-mc -triple=i686-windows-msvc -filetype=obj %t.dir/x86.s -o %t.x86.obj
# RUN: llvm-mc -triple=thumbv7-windows-msvc -filetype=obj /dev/null -o %t.arm.obj
# RUN: llvm-mc -triple=aarch64-windows-msvc -filetype=obj /dev/null -o %t.arm64.obj
# RUN: llvm-mc -triple=arm64ec-windows-msvc -filetype=obj /dev/null -o %t.arm64ec.obj

# 1. ARMNT defaults to IMAGE_FILE_LARGE_ADDRESS_AWARE; 32-bit targets reject /highentropyva (LNK1246).
# RUN: lld-link /dll /noentry /out:%t.arm.dll %t.arm.obj
# RUN: llvm-readobj --file-headers %t.arm.dll | FileCheck --check-prefix=ARM-LAA %s
# RUN: not lld-link /dll /noentry /highentropyva /out:%t.arm2.dll %t.arm.obj 2>&1 | FileCheck --check-prefix=ARM-HEVA %s
# RUN: not lld-link /safeseh:no /entry:main /subsystem:console /highentropyva /out:%t.x86heva.exe %t.x86.obj 2>&1 | FileCheck --check-prefix=X86-HEVA %s
# ARM-LAA: IMAGE_FILE_LARGE_ADDRESS_AWARE
# ARM-HEVA: error: /highentropyva is not compatible with arm [LNK1246]
# X86-HEVA: error: /highentropyva is not compatible with x86 [LNK1246]

# 2. /largeaddressaware:no is ignored with a warning on DLLs, ARM64, and ARM64EC.
# RUN: lld-link /dll /noentry /largeaddressaware:no /out:%t.x64.dll %t.x64.obj 2>&1 | FileCheck --check-prefix=WARN-DLL %s
# RUN: llvm-readobj --file-headers %t.x64.dll | FileCheck --check-prefix=ARM-LAA %s
# RUN: lld-link /dll /noentry /largeaddressaware:no /out:%t.arm64.dll %t.arm64.obj 2>&1 | FileCheck --check-prefix=WARN-DLL %s
# RUN: lld-link /entry:main /subsystem:console /largeaddressaware:no /out:%t.arm64.exe %t.arm64.obj /force:unresolved 2>&1 | FileCheck --check-prefix=WARN-ARM64 %s
# RUN: lld-link /machine:arm64ec /entry:main /subsystem:console /largeaddressaware:no /out:%t.arm64ec.exe %t.arm64ec.obj /force:unresolved 2>&1 | FileCheck --check-prefix=WARN-ARM64EC %s
# RUN: llvm-readobj --file-headers %t.arm64ec.exe | FileCheck --check-prefix=ARM64EC-LAA %s
# WARN-DLL: warning: ignoring /largeaddressaware:no due to /dll
# WARN-ARM64: warning: ignoring /largeaddressaware:no due to /machine:arm64
# WARN-ARM64EC: warning: ignoring /largeaddressaware:no due to /machine:arm64ec
# ARM64EC-LAA: IMAGE_FILE_LARGE_ADDRESS_AWARE
# ARM64EC-LAA: ImageBase: 0x140000000
# ARM64EC-LAA: IMAGE_DLL_CHARACTERISTICS_HIGH_ENTROPY_VA

# 3. 64-bit EXE with /largeaddressaware:no defaults ImageBase to 0x400000 and clears HIGH_ENTROPY_VA.
# RUN: lld-link /entry:main /subsystem:console /largeaddressaware:no /out:%t.nolaa.exe %t.x64.obj
# RUN: llvm-readobj --file-headers %t.nolaa.exe | FileCheck --check-prefix=X64-NOLAA %s
# X64-NOLAA-NOT: IMAGE_FILE_LARGE_ADDRESS_AWARE
# X64-NOLAA: ImageBase: 0x400000
# X64-NOLAA-NOT: IMAGE_DLL_CHARACTERISTICS_HIGH_ENTROPY_VA

# 4. ImageBase validation: non-64KB aligned, > 32-bit on x86, >= 2GB on non-LAA x64, < 4GB on ARM64, warning on < 4GB LAA+dynamicbase x64.
# RUN: not lld-link /safeseh:no /entry:main /subsystem:console /base:0x401000 /out:%t.bad1.exe %t.x86.obj 2>&1 | FileCheck --check-prefix=BAD-BASE %s
# RUN: not lld-link /safeseh:no /entry:main /subsystem:console /base:0x100000000 /out:%t.bad2.exe %t.x86.obj 2>&1 | FileCheck --check-prefix=BAD-BASE %s
# RUN: not lld-link /entry:main /subsystem:console /largeaddressaware:no /base:0x80000000 /out:%t.bad3.exe %t.x64.obj 2>&1 | FileCheck --check-prefix=BAD-BASE %s
# BAD-BASE: error: invalid image base 0x

# RUN: not lld-link /dll /noentry /base:0x10000000 /out:%t.bad4.dll %t.arm64.obj 2>&1 | FileCheck --check-prefix=BAD-ARM64 %s
# RUN: not lld-link /machine:arm64ec /dll /noentry /base:0x10000000 /out:%t.bad5.dll %t.arm64ec.obj 2>&1 | FileCheck --check-prefix=BAD-ARM64 %s
# BAD-ARM64: error: invalid base address 0x10000000; ARM64 image cannot have base address below 4GB

# RUN: lld-link /entry:main /subsystem:console /base:0x400000 /out:%t.warn.exe %t.x64.obj 2>&1 | FileCheck --check-prefix=WARN-BASE %s
# RUN: lld-link /entry:main /subsystem:console /ignore:4281 /base:0x400000 /out:%t.warn-ign.exe %t.x64.obj 2>&1 | count 0
# RUN: not lld-link /entry:main /subsystem:console /wx:4281 /base:0x400000 /out:%t.warn-wx.exe %t.x64.obj 2>&1 | FileCheck --check-prefix=ERR-BASE %s
# WARN-BASE: warning: undesirable base address 0x400000 for x64 image; set base address above 4GB for best ASLR optimization
# ERR-BASE: error: undesirable base address 0x400000 for x64 image; set base address above 4GB for best ASLR optimization

# 5. IMAGE_REL_AMD64_ADDR32 rejected when relocatable LAA or out of 2GB range, accepted with /largeaddressaware:no.
# RUN: not lld-link /entry:main /subsystem:console /out:%t.addr32-bad.exe %t.addr32.obj 2>&1 | FileCheck --check-prefix=ERR-ADDR32-LAA %s
# ERR-ADDR32-LAA: error: IMAGE_REL_AMD64_ADDR32 relocation to 'target' in {{.*}} is invalid without /largeaddressaware:no

# RUN: not lld-link /entry:main /subsystem:console /fixed /base:0x140000000 /out:%t.addr32-oor.exe %t.addr32.obj 2>&1 | FileCheck --check-prefix=ERR-ADDR32-OOR %s
# ERR-ADDR32-OOR: error: IMAGE_REL_AMD64_ADDR32 relocation to 'target' in {{.*}} is out of range

# Non-relocatable images below 2GB accept ADDR32 even without /largeaddressaware:no
# (matching link.exe: /fixed on EXE/DLL, or /dynamicbase:no on EXE which implies /fixed).
# RUN: lld-link /entry:main /subsystem:console /fixed /base:0x10000000 /out:%t.addr32-fixed-ok.exe %t.addr32.obj
# RUN: lld-link /entry:main /subsystem:console /dynamicbase:no /base:0x10000000 /out:%t.addr32-nodb-ok.exe %t.addr32.obj
# RUN: lld-link /dll /noentry /dynamicbase:no /fixed /base:0x10000000 /out:%t.addr32-dll-fixed-ok.dll %t.addr32.obj
# Relocatable LAA images below 2GB still reject ADDR32.
# RUN: not lld-link /entry:main /subsystem:console /dynamicbase:no /fixed:no /base:0x10000000 /out:%t.addr32-reloc-bad.exe %t.addr32.obj 2>&1 | FileCheck --check-prefix=ERR-ADDR32-LAA %s
# RUN: not lld-link /dll /noentry /dynamicbase:no /base:0x10000000 /out:%t.addr32-dll-reloc-bad.dll %t.addr32.obj 2>&1 | FileCheck --check-prefix=ERR-ADDR32-LAA %s

# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj %t.dir/x64_addr32_addend.s -o %t.addr32-addend.obj
# RUN: not lld-link /entry:main /subsystem:console /largeaddressaware:no /base:0x7ff00000 /out:%t.addr32-addend.exe %t.addr32-addend.obj 2>&1 | FileCheck --check-prefix=ERR-ADDR32-OOR %s

# RUN: lld-link /entry:main /subsystem:console /largeaddressaware:no /out:%t.addr32-ok.exe %t.addr32.obj

# 6. 32-bit image exceeding 2GB (or 3GB with /largeaddressaware) extent errors.
# RUN: not lld-link /safeseh:no /entry:main /subsystem:console /base:0x7fff0000 /out:%t.ext1.exe %t.x86.obj 2>&1 | FileCheck --check-prefix=ERR-EXT %s
# RUN: lld-link /safeseh:no /entry:main /subsystem:console /largeaddressaware /base:0x7fff0000 /out:%t.ext2.exe %t.x86.obj
# RUN: lld-link /safeseh:no /entry:main /subsystem:console /largeaddressaware /base:0xbffe0000 /out:%t.ext2b.exe %t.x86.obj
# RUN: not lld-link /safeseh:no /entry:main /subsystem:console /largeaddressaware /base:0xc0000000 /out:%t.ext3.exe %t.x86.obj 2>&1 | FileCheck --check-prefix=ERR-EXT %s
# ERR-EXT: error: image exceeds maximum extent with base address 0x

#--- x64.s
.text
.globl main
main:
  ret

#--- x64_addr32.s
.text
.globl main
main:
  movl $target, %eax
  ret
.data
.globl target
target:
  .long 42

#--- x64_addr32_addend.s
.text
.globl main
main:
  movl $target+0x200000, %eax
  ret
.data
.globl target
target:
  .long 42

#--- x86.s
.text
.globl _main
_main:
  ret
.data
.space 0x10000
