# REQUIRES: x86
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj -o %t.obj %s

# Unused /delayload succeeds without __delayLoadHelper2 and warns LNK4199.
# RUN: lld-link /out:%t1.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /delayload:dummy.dll %t.obj 2>&1 | FileCheck --check-prefix=WARN %s
# WARN: warning: LNK4199: /DELAYLOAD:dummy.dll ignored; no imports found from dummy.dll

# /verbose:unuseddelayload prints the unused delay load list.
# RUN: lld-link /out:%t2.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /delayload:dummy.dll /verbose:unuseddelayload %t.obj 2>&1 | \
# RUN:   FileCheck --check-prefix=VERBOSE %s
# VERBOSE: warning: LNK4199: /DELAYLOAD:dummy.dll ignored; no imports found from dummy.dll
# VERBOSE: Unused delay load specifications:
# VERBOSE-NEXT:   dummy.dll

# /ignore:4199 suppresses LNK4199.
# RUN: lld-link /out:%t3.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /delayload:dummy.dll /ignore:4199 %t.obj 2>&1 | \
# RUN:   FileCheck --allow-empty --check-prefix=SUPPRESSED %s
# SUPPRESSED-NOT: LNK4199

# /wx:4199 upgrades LNK4199 to an error.
# RUN: rm -f %t4.exe
# RUN: not lld-link /out:%t4.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /delayload:dummy.dll /wx:4199 %t.obj 2>&1 | FileCheck --check-prefix=ERR %s
# RUN: not test -f %t4.exe
# ERR: error: LNK4199: /DELAYLOAD:dummy.dll ignored; no imports found from dummy.dll

.text
.globl main
main:
  ret
