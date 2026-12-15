# REQUIRES: x86
# RUN: split-file %s %t.dir && cd %t.dir
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj -o main.obj main.s
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj -o used.obj used.s
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj -o unused.obj unused.s
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj -o dead_caller.obj dead_caller.s
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj -o standalone.obj standalone.s
# RUN: rm -f used.lib unused.lib dead_dep.lib unused_imp.lib
# RUN: llvm-ar rcs used.lib used.obj
# RUN: llvm-ar rcs unused.lib unused.obj
# RUN: llvm-ar rcs dead_dep.lib unused.obj
# RUN: llvm-lib -machine:x64 -def:imp.def -out:unused_imp.lib

# /warnunusedlibs emits LNK4324 for both unused static and unused import libs,
# but NOT for used libs.
# RUN: lld-link /out:out1.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /warnunusedlibs main.obj used.lib unused.lib unused_imp.lib 2>&1 | \
# RUN:   FileCheck --check-prefix=WARN %s

# WARN-NOT: used.lib
# WARN-DAG: warning: LNK4324: unused library '{{.*}}unused.lib'
# WARN-DAG: warning: LNK4324: unused library '{{.*}}unused_imp.lib'

# /ignore:4324 suppresses LNK4324.
# RUN: lld-link /out:out2.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /warnunusedlibs /ignore:4324 main.obj used.lib unused.lib 2>&1 | \
# RUN:   FileCheck --allow-empty --check-prefix=NONE %s
# NONE-NOT: LNK4324

# /wholearchive:unused.lib does NOT trigger LNK4324.
# RUN: lld-link /out:out3.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /warnunusedlibs main.obj used.lib /wholearchive:unused.lib 2>&1 | \
# RUN:   FileCheck --allow-empty --check-prefix=NONE %s

# Library referenced only by a dead COMDAT discarded by /opt:ref is still used.
# RUN: lld-link /out:out4.exe /entry:main /subsystem:console /nodefaultlib /opt:ref \
# RUN:   /warnunusedlibs dead_caller.obj used.lib dead_dep.lib 2>&1 | \
# RUN:   FileCheck --allow-empty --check-prefix=NONE %s

# /defaultlib:unused.lib warns when unresolved symbols exist, and does NOT warn
# when all symbols are already resolved without searching libraries.
# RUN: lld-link /out:out5.exe /entry:main /subsystem:console \
# RUN:   /warnunusedlibs /defaultlib:unused.lib main.obj used.lib 2>&1 | \
# RUN:   FileCheck --check-prefix=DLIB-WARN %s
# DLIB-WARN: warning: LNK4324: unused library '{{.*}}unused.lib'

# RUN: lld-link /out:out6.exe /entry:main /subsystem:console \
# RUN:   /warnunusedlibs /defaultlib:unused.lib standalone.obj 2>&1 | \
# RUN:   FileCheck --allow-empty --check-prefix=NONE %s

# /WX and /WX:4324 upgrade LNK4324 to an error and produce no output file.
# RUN: rm -f out_wx1.exe out_wx2.exe
# RUN: not lld-link /out:out_wx1.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /warnunusedlibs /wx main.obj used.lib unused.lib 2>&1 | \
# RUN:   FileCheck --check-prefix=ERR %s
# RUN: not test -f out_wx1.exe

# RUN: not lld-link /out:out_wx2.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /warnunusedlibs /wx:4324 main.obj used.lib unused.lib 2>&1 | \
# RUN:   FileCheck --check-prefix=ERR %s
# RUN: not test -f out_wx2.exe
# ERR: error: LNK4324: unused library '{{.*}}unused.lib'

# /WX:4099 does NOT fail on LNK4324; multiple /WX:nnnn flags accumulate.
# RUN: lld-link /out:out_wx3.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /warnunusedlibs /wx:4099 main.obj used.lib unused.lib 2>&1 | \
# RUN:   FileCheck --check-prefix=DLIB-WARN %s

# RUN: not lld-link /out:out_wx4.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /warnunusedlibs /wx:4324 /wx:4099 main.obj used.lib unused.lib 2>&1 | \
# RUN:   FileCheck --check-prefix=ERR %s

# RUN: not lld-link /out:out_wx5.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /warnunusedlibs /wx:4099,4324 main.obj used.lib unused.lib 2>&1 | \
# RUN:   FileCheck --check-prefix=ERR %s

# /WX followed by /WX:4099 switches from all-warnings to {4099} only.
# RUN: lld-link /out:out_wx6.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /warnunusedlibs /wx /wx:4099 main.obj used.lib unused.lib 2>&1 | \
# RUN:   FileCheck --check-prefix=DLIB-WARN %s

# /WX:NO clears selective codes; /WX:NO /WX:4324 enables 4324.
# RUN: lld-link /out:out_wx7.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /warnunusedlibs /wx:4324 /wx:no main.obj used.lib unused.lib 2>&1 | \
# RUN:   FileCheck --check-prefix=DLIB-WARN %s

# RUN: not lld-link /out:out_wx8.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /warnunusedlibs /wx:no /wx:4324 main.obj used.lib unused.lib 2>&1 | \
# RUN:   FileCheck --check-prefix=ERR %s

# /WX:LNK4324 rejects non-numeric prefix.
# RUN: not lld-link /out:out_wx9.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /wx:LNK4324 main.obj used.lib 2>&1 | \
# RUN:   FileCheck --check-prefix=BADWX %s
# BADWX: error: invalid number specified with option '/wx:LNK4324'

# /verbose:unusedlibs prints Unused libraries block; works alongside /warnunusedlibs.
# RUN: lld-link /out:out_v1.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /verbose:unusedlibs /warnunusedlibs main.obj used.lib unused.lib 2>&1 | \
# RUN:   FileCheck --check-prefix=BOTH %s
# BOTH: warning: LNK4324: unused library '{{.*}}unused.lib'
# BOTH: Unused libraries:
# BOTH-NEXT: {{.*}}unused.lib

#--- main.s
.text
.globl main
main:
  call used_fn
  ret

#--- used.s
.text
.globl used_fn
used_fn:
  ret

#--- unused.s
.text
.globl unused_fn
unused_fn:
  ret

#--- dead_caller.s
.section .text$main,"xr",one_only,main
.globl main
main:
  call used_fn
  ret

.section .text$dead_fn,"xr",one_only,dead_fn
.globl dead_fn
dead_fn:
  call unused_fn
  ret

#--- standalone.s
.text
.globl main
main:
  ret

#--- imp.def
LIBRARY unused_imp.dll
EXPORTS
  imp_fn
