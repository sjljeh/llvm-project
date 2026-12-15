# REQUIRES: x86
# RUN: rm -rf %t.dir && split-file %s %t.dir
# RUN: mkdir -p %t.dir/sub
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj %t.dir/main.s -o %t.dir/main.obj
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj %t.dir/main_dlib.s -o %t.dir/main_dlib.obj
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj %t.dir/member.s -o %t.dir/member.obj
# RUN: llvm-ar rcs %t.dir/sub/mylib.lib %t.dir/member.obj

# 1. sub/mylib.lib + /wholearchive:mylib.lib (basename match).
# RUN: lld-link /out:%t.dir/t1.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   %t.dir/main.obj %t.dir/sub/mylib.lib /wholearchive:mylib.lib
# RUN: llvm-readobj --coff-exports %t.dir/t1.exe | FileCheck %s

# 2. sub/mylib.lib + /wholearchive:mylib (extensionless match).
# RUN: lld-link /out:%t.dir/t2.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   %t.dir/main.obj %t.dir/sub/mylib.lib /wholearchive:mylib
# RUN: llvm-readobj --coff-exports %t.dir/t2.exe | FileCheck %s

# 3. /libpath:sub mylib.lib + /wholearchive:mylib.
# RUN: lld-link /out:%t.dir/t3.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /libpath:%t.dir/sub %t.dir/main.obj mylib.lib /wholearchive:mylib
# RUN: llvm-readobj --coff-exports %t.dir/t3.exe | FileCheck %s

# 4. /libpath:sub + /wholearchive:mylib (not passed as positional input).
# RUN: lld-link /out:%t.dir/t4.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /libpath:%t.dir/sub %t.dir/main.obj /wholearchive:mylib
# RUN: llvm-readobj --coff-exports %t.dir/t4.exe | FileCheck %s

# 5. /defaultlib:mylib in .drectve + /libpath:sub /wholearchive:mylib.
# RUN: lld-link /out:%t.dir/t5.exe /entry:main /subsystem:console \
# RUN:   /libpath:%t.dir/sub %t.dir/main_dlib.obj /wholearchive:mylib
# RUN: llvm-readobj --coff-exports %t.dir/t5.exe | FileCheck %s

# 6. Case-insensitive basename match.
# RUN: lld-link /out:%t.dir/t6.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   %t.dir/main.obj %t.dir/sub/mylib.lib /wholearchive:MYLIB
# RUN: llvm-readobj --coff-exports %t.dir/t6.exe | FileCheck %s

# CHECK: Name: wa_exported_sym

#--- main.s
.text
.globl main
main:
  ret

#--- main_dlib.s
.text
.globl main
main:
  ret
.section .drectve,"yn"
.ascii " /defaultlib:mylib "

#--- member.s
.text
.globl wa_exported_sym
wa_exported_sym:
  movl $42, %eax
  ret
.section .drectve,"yn"
.ascii " /export:wa_exported_sym "
