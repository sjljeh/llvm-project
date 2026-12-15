# REQUIRES: x86
# RUN: split-file %s %t.dir && cd %t.dir
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj main.s -o main.obj
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj extra.s -o extra.obj

# Without /wholearchive, an unreferenced -start-lib object stays lazy.
# RUN: lld-link /entry:main /subsystem:console /nodefaultlib /opt:noref /lldmap:lazy.map \
# RUN:   /out:lazy.exe main.obj -start-lib extra.obj -end-lib
# RUN: FileCheck %s --check-prefix=LAZY < lazy.map
# LAZY-NOT: extra_fn

# With /wholearchive, -start-lib objects are pulled in eagerly like archives.
# RUN: lld-link /entry:main /subsystem:console /nodefaultlib /opt:noref /wholearchive /lldmap:wa.map \
# RUN:   /out:wa.exe main.obj -start-lib extra.obj -end-lib
# RUN: FileCheck %s --check-prefix=WA < wa.map
# WA: extra_fn

#--- main.s
.text
.globl main
main:
  ret

#--- extra.s
.text
.globl extra_fn
extra_fn:
  ret
