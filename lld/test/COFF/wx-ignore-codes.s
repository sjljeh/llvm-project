# REQUIRES: x86
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj %s -o %t.obj

# Unknown flag triggers LNK4044 warning by default.
# RUN: lld-link /out:%t1.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   -bogusflag %t.obj 2>&1 | FileCheck --check-prefix=WARN4044 %s
# WARN4044: warning: ignoring unknown argument '-bogusflag'

# /IGNORE:4044 suppresses LNK4044.
# RUN: lld-link /out:%t2.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /ignore:4044 -bogusflag %t.obj 2>&1 | FileCheck --allow-empty --check-prefix=NONE %s
# NONE-NOT: warning:
# NONE-NOT: error:

# /WX and /WX:4044 upgrade LNK4044 to an error and produce no output file.
# RUN: rm -f %t3.exe %t4.exe
# RUN: not lld-link /out:%t3.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /wx -bogusflag %t.obj 2>&1 | FileCheck --check-prefix=ERR4044 %s
# RUN: not test -f %t3.exe
# RUN: not lld-link /out:%t4.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /wx:4044 -bogusflag %t.obj 2>&1 | FileCheck --check-prefix=ERR4044 %s
# RUN: not test -f %t4.exe
# ERR4044: error: ignoring unknown argument '-bogusflag'

# /WX:4099 does NOT fail on LNK4044; multiple /WX:nnnn flags and comma lists accumulate.
# RUN: lld-link /out:%t5.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /wx:4099 -bogusflag %t.obj 2>&1 | FileCheck --check-prefix=WARN4044 %s
# RUN: not lld-link /out:%t6.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /wx:4044 /wx:4099 -bogusflag %t.obj 2>&1 | FileCheck --check-prefix=ERR4044 %s
# RUN: not lld-link /out:%t7.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /wx:4099,4044 -bogusflag %t.obj 2>&1 | FileCheck --check-prefix=ERR4044 %s

# /WX followed by /WX:4099 switches from all-warnings to {4099} only.
# RUN: lld-link /out:%t8.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /wx /wx:4099 -bogusflag %t.obj 2>&1 | FileCheck --check-prefix=WARN4044 %s

# /WX:NO clears selective codes; /WX:NO /WX:4044 enables 4044.
# RUN: lld-link /out:%t9.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /wx:4044 /wx:no -bogusflag %t.obj 2>&1 | FileCheck --check-prefix=WARN4044 %s
# RUN: not lld-link /out:%t10.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /wx:no /wx:4044 -bogusflag %t.obj 2>&1 | FileCheck --check-prefix=ERR4044 %s

# /WX:4108 and /IGNORE:4108 control /align without /driver warning.
# RUN: not lld-link /out:%t11.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /align:4096 /wx:4108 %t.obj 2>&1 | FileCheck --check-prefix=ERR4108 %s
# ERR4108: error: /align specified without /driver
# RUN: lld-link /out:%t12.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /align:4096 /ignore:4108 %t.obj 2>&1 | FileCheck --allow-empty --check-prefix=NONE %s

# /WX:LNK4044 rejects non-numeric prefix.
# RUN: not lld-link /out:%t13.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /wx:LNK4044 %t.obj 2>&1 | FileCheck --check-prefix=BADWX %s
# BADWX: error: invalid number specified with option '/wx:LNK4044'

# Empty /IGNORE: is rejected (LNK1146).
# RUN: not lld-link /out:%t14.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /ignore: %t.obj 2>&1 | FileCheck --check-prefix=EMPTYIGN %s
# EMPTYIGN: error: no argument specified with option '/ignore:'

.text
.globl main
main:
  ret
