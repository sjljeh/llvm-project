; REQUIRES: powerpc-registered-target
; RUN: llc -mtriple=powerpcle-pc-windows-msvc -O2 < %s | FileCheck %s --check-prefix=ASM
; RUN: llc -mtriple=powerpcle-pc-windows-msvc -O2 -filetype=obj < %s -o %t.obj
; RUN: llvm-readobj --sections --relocations --symbols %t.obj | FileCheck %s --check-prefix=OBJ

; COMDAT functions on Windows PowerPC must emit their 8-byte function
; descriptor {..func, .toc} into a matching .rdata COMDAT section keyed on
; "func", while .text is keyed on "..func" and contains only executable code
; (no descriptor data or ADDR32 relocations in .text).

$comdat_add = comdat any

define linkonce_odr i32 @comdat_add(i32 %a, i32 %b) comdat {
entry:
  %sum = add nsw i32 %a, %b
  ret i32 %sum
}

; ASM:      .section .text,"xr",discard,..comdat_add
; ASM:      .globl ..comdat_add
; ASM:      .globl comdat_add
; ASM:      .section .rdata,"dr",discard,comdat_add
; ASM:      comdat_add:
; ASM-NEXT: .long ..comdat_add
; ASM-NEXT: .long .toc
; ASM:      .section .text,"xr",discard,..comdat_add
; ASM:      ..comdat_add:
; ASM:      add 3, {{3, 4|4, 3}}
; ASM:      blr

; OBJ:      Section {
; OBJ:        Name: .text
; OBJ:        RawDataSize: 0x8
; OBJ:        RelocationCount: 0
; OBJ:        Characteristics [
; OBJ:          IMAGE_SCN_CNT_CODE
; OBJ:          IMAGE_SCN_LNK_COMDAT
; OBJ:      Section {
; OBJ:        Name: .rdata
; OBJ:        RawDataSize: 0x8
; OBJ:        RelocationCount: 2
; OBJ:        Characteristics [
; OBJ:          IMAGE_SCN_CNT_INITIALIZED_DATA
; OBJ:          IMAGE_SCN_LNK_COMDAT
; OBJ:      Relocations [
; OBJ-NOT:    Section ({{[0-9]+}}) .text
; OBJ:        Section ({{[0-9]+}}) .rdata {
; OBJ-NEXT:     0x0 IMAGE_REL_PPC_ADDR32 ..comdat_add
; OBJ-NEXT:     0x4 IMAGE_REL_PPC_ADDR32 .toc
; OBJ-NEXT:   }
