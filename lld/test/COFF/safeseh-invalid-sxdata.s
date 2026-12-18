# REQUIRES: x86
# RUN: split-file %s %t.dir && cd %t.dir

# Reject .data symbol in .sxdata (both /opt:noref and /opt:ref).
# RUN: llvm-mc -triple=i686-windows-msvc -filetype=obj data.s -o data.obj
# RUN: not lld-link /safeseh /dll /noentry /opt:noref /nodefaultlib data.obj /out:data.dll 2>&1 \
# RUN:   | FileCheck %s --check-prefix=DATA
# RUN: not lld-link /safeseh /dll /noentry /opt:ref /nodefaultlib data.obj /out:data2.dll 2>&1 \
# RUN:   | FileCheck %s --check-prefix=DATA
# DATA: error: LNK1279: invalid or corrupt file: {{.*}}data.obj contains invalid .sxdata contributions ('_my_data' is not in an executable section)

# Reject absolute symbol in .sxdata.
# RUN: llvm-mc -triple=i686-windows-msvc -filetype=obj abs.s -o abs.obj
# RUN: not lld-link /safeseh /dll /noentry /opt:noref /nodefaultlib abs.obj /out:abs.dll 2>&1 \
# RUN:   | FileCheck %s --check-prefix=ABS
# ABS: error: LNK1279: invalid or corrupt file: {{.*}}abs.obj contains invalid .sxdata contributions ('_my_abs')

# Reject __imp_ IAT data symbol in .sxdata.
# RUN: llvm-lib -machine:x86 -out:imp.lib -def:imp.def
# RUN: llvm-mc -triple=i686-windows-msvc -filetype=obj iat.s -o iat.obj
# RUN: not lld-link /safeseh /dll /noentry /opt:noref /nodefaultlib iat.obj imp.lib /out:iat.dll 2>&1 \
# RUN:   | FileCheck %s --check-prefix=IAT
# IAT: error: LNK1279: invalid or corrupt file: {{.*}}iat.obj contains invalid .sxdata contributions ('__imp__foo')

#--- data.s
.def @feat.00; .scl 3; .type 0; .endef
.globl @feat.00
@feat.00 = 1

.data
.globl _my_data
_my_data:
  .long 0x1234

.safeseh _my_data

#--- abs.s
.def @feat.00; .scl 3; .type 0; .endef
.globl @feat.00
@feat.00 = 1

.globl _my_abs
_my_abs = 0x1234

.safeseh _my_abs

#--- imp.def
NAME imp.dll
EXPORTS
  foo

#--- iat.s
.def @feat.00; .scl 3; .type 0; .endef
.globl @feat.00
@feat.00 = 1

.text
.globl _caller
_caller:
  call *__imp__foo
  ret

.safeseh __imp__foo
