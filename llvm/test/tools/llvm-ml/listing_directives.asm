; RUN: llvm-ml64 -filetype=s %s /Fo - | FileCheck %s

TITLE Listing control directives test
SUBTTL "Section 1"
PAGE ,132
.XLIST
.LIST
.LALL
.SALL
.XALL
.LFCOND
.SFCOND
.TFCOND
.XCREF
.CREF

.data
; CHECK-LABEL: ok:
; CHECK-NEXT: .long 7
ok DD 7
END
