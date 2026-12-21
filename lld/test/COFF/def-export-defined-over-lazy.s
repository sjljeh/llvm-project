# REQUIRES: x86
# RUN: split-file %s %t.dir
# RUN: llvm-mc -triple=i386-windows-msvc -filetype=obj %t.dir/main.s -o %t.dir/main.obj
# RUN: llvm-mc -triple=i386-windows-msvc -filetype=obj %t.dir/arc.s -o %t.dir/arc.obj
# RUN: llvm-lib /machine:x86 /out:%t.dir/arc.lib %t.dir/arc.obj
# RUN: llvm-dlltool -m i386 -d %t.dir/imp.def -l %t.dir/imp.lib
# RUN: lld-link /machine:x86 /safeseh:no /entry:entry /subsystem:console /def:%t.dir/main.def \
# RUN:   %t.dir/main.obj %t.dir/imp.lib %t.dir/arc.lib /out:%t.dir/main.exe
# RUN: llvm-readobj --coff-exports --coff-imports %t.dir/main.exe | FileCheck %s

# Verify that undecorated x86 .def exports resolve to an already-defined
# fastcall symbol in an object file rather than pulling a lazy stdcall symbol
# from an import library or static archive.

# CHECK:      Import {
# CHECK-NEXT:   Name: imp.dll
# CHECK:        Symbol: Anchor
# CHECK-NOT:    Symbol: FromImp
# CHECK:      Export {
# CHECK:        Name: FromArc
# CHECK:        RVA: 0x1010
# CHECK:      Export {
# CHECK:        Name: FromImp
# CHECK:        RVA: 0x1000

#--- main.s
.text
.globl @FromImp@16
@FromImp@16:
  movl $1, %eax
  ret $8

.p2align 4
.globl @FromArc@4
@FromArc@4:
  movl $2, %eax
  ret

.p2align 4
.globl _entry
_entry:
  call *__imp__Anchor@4
  ret

#--- arc.s
.text
.globl _FromArc@4
_FromArc@4:
  movl $99, %eax
  ret $4

#--- imp.def
LIBRARY imp.dll
EXPORTS
  Anchor@4
  FromImp@16

#--- main.def
NAME main.exe
EXPORTS
  FromImp
  FromArc
