# REQUIRES: x86
# RUN: rm -rf %t.dir && split-file %s %t.dir && cd %t.dir
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj main.s -o main.obj
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj override.s -o override.obj
# RUN: llvm-ar rcs override.lib override.obj

# Referencing foo_$fo$ resolves to foo_$fo_default$ without pulling the archive
# member defining foo_$fo$, regardless of input order.
# RUN: lld-link /entry:main /subsystem:console /nodefaultlib /opt:noref \
# RUN:   /lldmap:map1.txt /out:out1.exe main.obj override.lib
# RUN: FileCheck %s < map1.txt
# RUN: lld-link /entry:main /subsystem:console /nodefaultlib /opt:noref \
# RUN:   /lldmap:map2.txt /out:out2.exe override.lib main.obj
# RUN: FileCheck %s < map2.txt

# Same behavior when override.obj is passed lazily via -start-lib/-end-lib.
# RUN: lld-link /entry:main /subsystem:console /nodefaultlib /opt:noref \
# RUN:   /lldmap:map3.txt /out:out3.exe main.obj -start-lib override.obj -end-lib
# RUN: FileCheck %s < map3.txt

# CHECK:     foo_$fo_default$
# CHECK-NOT: override_marker

#--- main.s
.text
.globl main, foo_$fo_default$
main:
  jmp foo_$fo$
foo_$fo_default$:
  movl $1, %eax
  ret

#--- override.s
.text
.globl foo_$fo$, override_marker
foo_$fo$:
  movl $2, %eax
  ret
override_marker:
  ret
