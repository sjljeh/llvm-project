# REQUIRES: x86
# RUN: split-file %s %t.dir
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj %t.dir/a.s -o %t.a.obj
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj %t.dir/b.s -o %t.b.obj

# Two .foo sections with different attributes warn LNK4078.
# RUN: lld-link /out:%t1.exe /entry:main /subsystem:console %t.a.obj %t.b.obj 2>&1 | FileCheck --check-prefix=WARN %s
# WARN: warning: multiple '.foo' sections found with different attributes (0xC0000040)

# /ignore:4078 suppresses the warning, including under /WX.
# RUN: lld-link /out:%t2.exe /entry:main /subsystem:console /WX /ignore:4078 %t.a.obj %t.b.obj 2>&1 | count 0

# Under /WX without /ignore:4078, LNK4078 fails the link.
# RUN: not lld-link /out:%t3.exe /entry:main /subsystem:console /WX %t.a.obj %t.b.obj 2>&1 | FileCheck --check-prefix=ERR %s
# ERR: error: multiple '.foo' sections found with different attributes (0xC0000040)

#--- a.s
.text
.globl main
main:
  ret
.section .foo,"dr"
.long 1

#--- b.s
.section .foo,"drw"
.long 2
