# REQUIRES: x86
# RUN: rm -rf %t.dir
# RUN: split-file %s %t.dir && cd %t.dir
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj -o main.obj main.s

# Verify /base:@file,key resolves key case-insensitively and ignores ';' comments.
# RUN: lld-link /out:ok.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /base:@bases.txt,myApp /reproduce:repro.tar main.obj
# RUN: llvm-readobj --file-headers ok.exe | FileCheck --check-prefix=OK %s
# OK: ImageBase: 0x240000000

# Verify /reproduce: rewrites the @file path in response.txt.
# RUN: tar xf repro.tar
# RUN: FileCheck --check-prefix=REPRO %s < repro/response.txt
# REPRO: /base:@{{.*}}bases.txt,myApp

# Verify missing key emits LNK4198 warning and falls back to default ImageBase.
# RUN: lld-link /out:missing.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /base:@bases.txt,NoSuchKey main.obj 2>&1 | FileCheck --check-prefix=WARN %s
# RUN: llvm-readobj --file-headers missing.exe | FileCheck --check-prefix=DEFBASE %s
# WARN: warning: /base: key 'NoSuchKey' not found in bases.txt; using default base address [LNK4198]
# DEFBASE: ImageBase: 0x140000000

# Verify /wx:4198 promotes LNK4198 to an error and /ignore:4198 suppresses it.
# RUN: not lld-link /out:err.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /wx:4198 /base:@bases.txt,NoSuchKey main.obj 2>&1 | FileCheck --check-prefix=ERR %s
# ERR: error: /base: key 'NoSuchKey' not found in bases.txt; using default base address [LNK4198]
# RUN: lld-link /out:ign.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /ignore:4198 /base:@bases.txt,NoSuchKey main.obj 2>&1 | FileCheck --allow-empty --check-prefix=NONE %s
# NONE-NOT: LNK4198

# Verify UTF-8 BOM and UTF-16LE BOM are decoded so the first key matches cleanly.
# RUN: %python -c "open('bases_bom.txt', 'wb').write(b'\xef\xbb\xbfBomKey 0x30000000 0x10000\n')"
# RUN: lld-link /out:bom.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /ignore:4281 /base:@bases_bom.txt,BomKey main.obj 2>&1 | count 0
# RUN: llvm-readobj --file-headers bom.exe | FileCheck --check-prefix=BOM %s
# BOM: ImageBase: 0x30000000

# RUN: %python -c "open('bases_u16.txt', 'wb').write(b'\xff\xfe' + 'U16Key 0x180400000 0x10000\n'.encode('utf-16-le'))"
# RUN: lld-link /out:u16.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /base:@bases_u16.txt,U16Key main.obj 2>&1 | count 0
# RUN: llvm-readobj --file-headers u16.exe | FileCheck --check-prefix=U16 %s
# U16: ImageBase: 0x180400000

# Verify malformed size column and missing address column are rejected (LNK1111).
# RUN: env LLD_IN_TEST=1 not lld-link /out:badsize.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /base:@bases.txt,BadSize main.obj 2>&1 | FileCheck --check-prefix=BADSIZE %s
# BADSIZE: /base: invalid size 'notsize' for key 'BadSize'
# RUN: env LLD_IN_TEST=1 not lld-link /out:onetok.exe /entry:main /subsystem:console /nodefaultlib \
# RUN:   /base:@bases.txt,OneTok main.obj 2>&1 | FileCheck --check-prefix=ONETOK %s
# ONETOK: /base: missing address for key 'OneTok'

#--- bases.txt
; comment line
MyApp 0x240000000 0x00010000 ; inline comment
BadSize 0x20000000 notsize
OneTok

#--- main.s
.text
.globl main
main:
  ret
