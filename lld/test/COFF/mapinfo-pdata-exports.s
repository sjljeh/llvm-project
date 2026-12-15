# REQUIRES: x86
# RUN: llvm-mc -triple=x86_64-windows-msvc -filetype=obj -o %t.obj %s

# Without /mapinfo:pdata, $pdata$* static symbols are omitted; Exports are sorted
# by ordinal and NONAME exports omit "exported name:".
# RUN: lld-link /dll /noentry /nodefaultlib /out:%t1.dll /map:%t1.map \
# RUN:   /mapinfo:exports \
# RUN:   /export:exp_hi,@9 /export:ord_only=leaf_fn,@5,NONAME \
# RUN:   /export:aliased=exp_lo,@6 %t.obj
# RUN: FileCheck --check-prefix=NOPDATA %s < %t1.map

# NOPDATA: Static symbols
# NOPDATA-NOT: $pdata$exp_hi
# NOPDATA: Exports
# NOPDATA:  ordinal    name
# NOPDATA-EMPTY:
# NOPDATA-NEXT:        5    leaf_fn
# NOPDATA-NEXT:        6    exp_lo
# NOPDATA-NEXT:               exported name: aliased
# NOPDATA-NEXT:        9    exp_hi

# With comma-separated /mapinfo:exports,pdata, $pdata$* static symbols are included.
# RUN: lld-link /dll /noentry /nodefaultlib /out:%t2.dll /map:%t2.map \
# RUN:   /mapinfo:exports,pdata \
# RUN:   /export:exp_hi,@9 /export:ord_only=leaf_fn,@5,NONAME \
# RUN:   /export:aliased=exp_lo,@6 %t.obj
# RUN: FileCheck --check-prefix=WITHPDATA %s < %t2.map

# WITHPDATA: Static symbols
# WITHPDATA: $pdata$exp_hi
# WITHPDATA: Exports
# WITHPDATA-EMPTY:
# WITHPDATA-NEXT:  ordinal    name
# WITHPDATA-EMPTY:
# WITHPDATA-NEXT:        5    leaf_fn
# WITHPDATA-NEXT:        6    exp_lo
# WITHPDATA-NEXT:               exported name: aliased
# WITHPDATA-NEXT:        9    exp_hi

# Standalone /mapinfo:pdata is accepted without error.
# RUN: lld-link /dll /noentry /nodefaultlib /out:%t3.dll /map:%t3.map \
# RUN:   /mapinfo:pdata /export:exp_hi,@9 %t.obj
# RUN: FileCheck --check-prefix=PDATAONLY %s < %t3.map
# PDATAONLY: Static symbols
# PDATAONLY: $pdata$exp_hi
# PDATAONLY-NOT: Exports

# Invalid /mapinfo: suboptions are rejected even without /map.
# RUN: not lld-link /dll /noentry /nodefaultlib /out:%t4.dll \
# RUN:   /mapinfo:bogus %t.obj 2>&1 | FileCheck --check-prefix=BADMAPINFO %s
# BADMAPINFO: error: unknown option: /mapinfo:bogus

.text
.globl exp_hi
exp_hi:
  ret

.globl exp_lo
exp_lo:
  ret

.globl leaf_fn
leaf_fn:
  ret

.section .pdata,"dr"
$pdata$exp_hi:
  .rva exp_hi
  .rva exp_hi+1
  .long 0
