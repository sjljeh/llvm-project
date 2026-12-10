; Verify MipsCOFFMCAsmInfo enables associative COFF COMDATs so .pdata sections
; associated with COMDAT .text functions link cleanly rather than emitting
; empty-symbol .pdata$ COMDATs.
; RUN: llc -mtriple=mipsel-pc-windows-msvc -O2 < %s | FileCheck %s --check-prefix=ASM
; RUN: llc -mtriple=mipsel-pc-windows-msvc -O2 -filetype=obj < %s \
; RUN:   | llvm-readobj --sections --symbols - | FileCheck %s --check-prefix=OBJ
; RUN: llc -mtriple=mipsel-pc-windows-msvc19.33 -O2 -filetype=obj < %s \
; RUN:   | llvm-readobj --sections --symbols - | FileCheck %s --check-prefix=OBJ

$comdat_fn = comdat any

declare void @callee()

define linkonce_odr void @comdat_fn() uwtable comdat {
entry:
  call void @callee()
  ret void
}

; ASM: .section .text,"xr",discard,comdat_fn
; ASM: .seh_proc comdat_fn
; ASM-NOT: .pdata$
; ASM-NOT: .linkonce

; OBJ-NOT: Name: .pdata$
; OBJ:      Name: .pdata
; OBJ:      IMAGE_SCN_LNK_COMDAT
; OBJ:      Name: .pdata
; OBJ:      AuxSectionDef {
; OBJ:        Selection: Associative (0x5)
; OBJ:      }
