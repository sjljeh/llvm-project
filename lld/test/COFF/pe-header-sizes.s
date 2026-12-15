# REQUIRES: x86
# RUN: split-file %s %t.dir
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj %t.dir/x64.s -o %t.x64.obj
# RUN: llvm-mc -triple=i686-windows-msvc -filetype=obj %t.dir/x86.s -o %t.x86.obj

# Multi-code-section SizeOfCode/BaseOfCode and SizeOfUninitializedData (via unmerged .bss).
# RUN: lld-link /out:%t.x64.exe /entry:main /subsystem:console /section:.data,S %t.x64.obj
# RUN: llvm-readobj --file-headers %t.x64.exe | FileCheck --check-prefix=X64 %s

# X64: SizeOfCode: 1024
# X64: SizeOfInitializedData: 512
# X64: SizeOfUninitializedData: 512
# X64: BaseOfCode: 0x1000

# PE32 BaseOfData points to the first non-code section.
# RUN: lld-link /safeseh:no /out:%t.x86.exe /entry:main /subsystem:console %t.x86.obj
# RUN: llvm-readobj --file-headers %t.x86.exe | FileCheck --check-prefix=X86 %s

# X86: SizeOfCode: 1024
# X86: BaseOfCode: 0x1000
# X86: BaseOfData: 0x2000

#--- x64.s
.text
.globl main
main:
  call code2_fn
  ret

.section .code2,"xr"
.globl code2_fn
code2_fn:
  ret

.data
.long 1

.bss
.globl bss_var
bss_var:
  .space 16

#--- x86.s
.text
.globl _main
_main:
  call _code2_fn
  ret

.section .code2,"xr"
.globl _code2_fn
_code2_fn:
  ret

.section .rdata,"dr"
.long 1
