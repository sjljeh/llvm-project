; RUN: llc -mtriple=x86_64-pc-windows-msvc -filetype=obj %s -o %t.obj
; RUN: llvm-readobj --sections %t.obj | FileCheck %s

@g_shared = dso_local global i32 1, section ".s_shr", align 4 #0
@g_nopage = dso_local global i32 2, section ".s_nopg", align 4 #1
@g_nocache = dso_local global i32 3, section ".s_nocac", align 4 #2
@g_disc = dso_local constant i32 4, section ".s_disc", align 4 #3
@g_remove = dso_local constant i32 5, section ".s_rem", align 4 #4
@g_bss = dso_local global i32 0, section "MYBSS", align 4 #6
@g_code_data = dso_local constant i32 6, section "PAGE", align 4 #7
@g_code_zero = dso_local global i32 0, section "PAGEZERO", align 4 #7

define dso_local void @f_init() #5 section "INIT" {
  ret void
}

define dso_local void @f_init_explicit() #8 section "INITEXP" {
  ret void
}

; IMAGE_SCN_MEM_SHARED = 0x10000000 = 268435456
attributes #0 = { "coff-section-flags"="268435456" }
; IMAGE_SCN_MEM_NOT_PAGED = 0x08000000 = 134217728
attributes #1 = { "coff-section-flags"="134217728" }
; IMAGE_SCN_MEM_NOT_CACHED = 0x04000000 = 67108864
attributes #2 = { "coff-section-flags"="67108864" }
; IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_MEM_DISCARDABLE = 0x22000000 = 570425344
attributes #3 = { "coff-section-flags"="570425344" }
; IMAGE_SCN_LNK_REMOVE = 0x00000800 = 2048
attributes #4 = { "coff-section-flags"="2048" }
; IMAGE_SCN_MEM_DISCARDABLE = 0x02000000 = 33554432
attributes #5 = { "coff-section-flags"="33554432" }
; IMAGE_SCN_CNT_UNINITIALIZED_DATA = 0x80 = 128
attributes #6 = { "coff-section-flags"="128" }
; IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_CNT_CODE = 0x20000020 = 536870944
attributes #7 = { "coff-section-flags"="536870944" }
; IMAGE_SCN_MEM_DISCARDABLE | IMAGE_SCN_CNT_INITIALIZED_DATA = 0x02000040 = 33554496
attributes #8 = { "coff-section-flags"="33554496" }

; CHECK:      Name: INIT
; CHECK:      Characteristics [
; CHECK-NEXT:   IMAGE_SCN_ALIGN_16BYTES
; CHECK-NEXT:   IMAGE_SCN_CNT_CODE
; CHECK-NEXT:   IMAGE_SCN_MEM_DISCARDABLE
; CHECK-NEXT:   IMAGE_SCN_MEM_EXECUTE
; CHECK-NEXT:   IMAGE_SCN_MEM_READ
; CHECK-NEXT: ]

; CHECK:      Name: INITEXP
; CHECK:      Characteristics [
; CHECK-NEXT:   IMAGE_SCN_ALIGN_16BYTES
; CHECK-NEXT:   IMAGE_SCN_CNT_INITIALIZED_DATA
; CHECK-NEXT:   IMAGE_SCN_MEM_DISCARDABLE
; CHECK-NEXT:   IMAGE_SCN_MEM_EXECUTE
; CHECK-NEXT:   IMAGE_SCN_MEM_READ
; CHECK-NEXT: ]

; CHECK:      Name: .s_shr
; CHECK:      Characteristics [
; CHECK-NEXT:   IMAGE_SCN_ALIGN_4BYTES
; CHECK-NEXT:   IMAGE_SCN_CNT_INITIALIZED_DATA
; CHECK-NEXT:   IMAGE_SCN_MEM_READ
; CHECK-NEXT:   IMAGE_SCN_MEM_SHARED
; CHECK-NEXT:   IMAGE_SCN_MEM_WRITE
; CHECK-NEXT: ]

; CHECK:      Name: .s_nopg
; CHECK:      Characteristics [
; CHECK-NEXT:   IMAGE_SCN_ALIGN_4BYTES
; CHECK-NEXT:   IMAGE_SCN_CNT_INITIALIZED_DATA
; CHECK-NEXT:   IMAGE_SCN_MEM_NOT_PAGED
; CHECK-NEXT:   IMAGE_SCN_MEM_READ
; CHECK-NEXT:   IMAGE_SCN_MEM_WRITE
; CHECK-NEXT: ]

; CHECK:      Name: .s_nocac
; CHECK:      Characteristics [
; CHECK-NEXT:   IMAGE_SCN_ALIGN_4BYTES
; CHECK-NEXT:   IMAGE_SCN_CNT_INITIALIZED_DATA
; CHECK-NEXT:   IMAGE_SCN_MEM_NOT_CACHED
; CHECK-NEXT:   IMAGE_SCN_MEM_READ
; CHECK-NEXT:   IMAGE_SCN_MEM_WRITE
; CHECK-NEXT: ]

; CHECK:      Name: .s_disc
; CHECK:      Characteristics [
; CHECK-NEXT:   IMAGE_SCN_ALIGN_4BYTES
; CHECK-NEXT:   IMAGE_SCN_CNT_INITIALIZED_DATA
; CHECK-NEXT:   IMAGE_SCN_MEM_DISCARDABLE
; CHECK-NEXT:   IMAGE_SCN_MEM_EXECUTE
; CHECK-NEXT:   IMAGE_SCN_MEM_READ
; CHECK-NEXT: ]

; CHECK:      Name: .s_rem
; CHECK:      Characteristics [
; CHECK-NEXT:   IMAGE_SCN_ALIGN_4BYTES
; CHECK-NEXT:   IMAGE_SCN_CNT_INITIALIZED_DATA
; CHECK-NEXT:   IMAGE_SCN_LNK_REMOVE
; CHECK-NEXT:   IMAGE_SCN_MEM_READ
; CHECK-NEXT: ]

; CHECK:      Name: MYBSS
; CHECK:      Characteristics [
; CHECK-NEXT:   IMAGE_SCN_ALIGN_4BYTES
; CHECK-NEXT:   IMAGE_SCN_CNT_UNINITIALIZED_DATA
; CHECK-NEXT:   IMAGE_SCN_MEM_READ
; CHECK-NEXT:   IMAGE_SCN_MEM_WRITE
; CHECK-NEXT: ]

; CHECK:      Name: PAGE
; CHECK:      Characteristics [
; CHECK-NEXT:   IMAGE_SCN_ALIGN_4BYTES
; CHECK-NEXT:   IMAGE_SCN_CNT_CODE
; CHECK-NEXT:   IMAGE_SCN_MEM_EXECUTE
; CHECK-NEXT:   IMAGE_SCN_MEM_READ
; CHECK-NEXT: ]

; CHECK:      Name: PAGEZERO
; CHECK:      Characteristics [
; CHECK-NEXT:   IMAGE_SCN_ALIGN_4BYTES
; CHECK-NEXT:   IMAGE_SCN_CNT_CODE
; CHECK-NEXT:   IMAGE_SCN_MEM_EXECUTE
; CHECK-NEXT:   IMAGE_SCN_MEM_READ
; CHECK-NEXT:   IMAGE_SCN_MEM_WRITE
; CHECK-NEXT: ]
