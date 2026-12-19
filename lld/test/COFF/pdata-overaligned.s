# REQUIRES: x86, aarch64
# RUN: split-file %s %t.dir
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj %t.dir/x64_2.s -o %t.x64_2.obj
# RUN: lld-link /machine:x64 /subsystem:console /entry:main /out:%t.x64_2.exe %t.x64_2.obj
# RUN: llvm-readobj --unwind %t.x64_2.exe | FileCheck %s --check-prefix=X64_2
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj %t.dir/x64_4.s -o %t.x64_4.obj
# RUN: lld-link /machine:x64 /subsystem:console /entry:main /out:%t.x64_4.exe %t.x64_4.obj
# RUN: llvm-readobj --unwind %t.x64_4.exe | FileCheck %s --check-prefix=X64_4
# RUN: llvm-mc -triple=aarch64-windows-msvc -filetype=obj %t.dir/a64_2.s -o %t.a64_2.obj
# RUN: lld-link /machine:arm64 /subsystem:console /entry:main /out:%t.a64_2.exe %t.a64_2.obj
# RUN: llvm-readobj --unwind %t.a64_2.exe | FileCheck %s --check-prefix=A64_2

# Over-aligned .pdata chunks (.p2align 4) must be clamped to 4-byte
# alignment so zero padding is never inserted between packed RUNTIME_FUNCTION
# records (which otherwise fails link or silently shreds .pdata / injects {0,0}).

# X64_2:      RuntimeFunction {
# X64_2:        StartAddress: (0x140001000)
# X64_2:        EndAddress: (0x140001001)
# X64_2:      RuntimeFunction {
# X64_2:        StartAddress: (0x140001001)
# X64_2:        EndAddress: (0x140001002)
# X64_2-NOT:  RuntimeFunction {

# X64_4:      RuntimeFunction {
# X64_4:        StartAddress: (0x140001000)
# X64_4:      RuntimeFunction {
# X64_4:        StartAddress: (0x140001001)
# X64_4:      RuntimeFunction {
# X64_4:        StartAddress: (0x140001002)
# X64_4:      RuntimeFunction {
# X64_4:        StartAddress: (0x140001003)
# X64_4-NOT:  RuntimeFunction {

# A64_2-NOT:  Function: 0x140000000
# A64_2:      RuntimeFunction {
# A64_2:        Function: 0x140001000
# A64_2:      RuntimeFunction {
# A64_2:        Function: 0x140001004
# A64_2-NOT:  RuntimeFunction {

#--- x64_2.s
.text
.globl f1, f2, main
f1: ret
f2: ret
main: ret
.section .xdata,"dr"
x1: .long 0x00000001
.section .pdata$a,"dr"
.p2align 4
  .rva f1, f1+1, x1
.section .pdata$b,"dr"
.p2align 4
  .rva f2, f2+1, x1

#--- x64_4.s
.text
.globl f1, f2, f3, f4, main
f1: ret
f2: ret
f3: ret
f4: ret
main: ret
.section .xdata,"dr"
x1: .long 0x00000001
.section .pdata$a,"dr"
.p2align 4
  .rva f1, f1+1, x1
.section .pdata$b,"dr"
.p2align 4
  .rva f2, f2+1, x1
.section .pdata$c,"dr"
.p2align 4
  .rva f3, f3+1, x1
.section .pdata$d,"dr"
.p2align 4
  .rva f4, f4+1, x1

#--- a64_2.s
.text
.globl f1, f2, main
f1: ret
f2: ret
main: ret
.section .pdata$a,"dr"
.p2align 4
  .rva f1
  .long 0x00000009
.section .pdata$b,"dr"
.p2align 4
  .rva f2
  .long 0x00000009
