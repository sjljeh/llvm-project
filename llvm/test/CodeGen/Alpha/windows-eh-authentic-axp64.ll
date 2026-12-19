; RUN: llc -mtriple=alpha64-pc-windows-msvc -O2 < %s | FileCheck %s --check-prefix=ASM
; RUN: llc -mtriple=alpha64-pc-windows-msvc -O2 -filetype=obj < %s -o %t.obj
; RUN: llvm-readobj --file-headers --sections --relocations %t.obj | FileCheck %s --check-prefix=OBJ

; Verify authentic Windows AXP64 exception handling tables:
; 1. 40-byte .pdata entries (5x 8-byte IMAGE_REL_ALPHA_REFQUAD).
; 2. SEH SCOPE_TABLE: 4-byte Count, 4-byte alignment pad, 32-byte entries
;    (4x 8-byte REFQUAD VAs), and synthesized leaf catch-all filter returning 1.
; 3. C++ _CxxFrameHandler tables (#pragma pack(4), 8-byte REFQUAD VAs):
;    44-byte FuncInfo, 12-byte UnwindMapEntry, 20-byte TryBlockMapEntry
;    (no CatchHigh), and 24-byte HandlerType (no dispFrame).

%rtti.TypeDescriptor2 = type { ptr, ptr, [3 x i8] }
%struct.Guard = type { i8 }

@"??_7type_info@@6B@" = external constant ptr
@"??_R0H@8" = linkonce_odr global %rtti.TypeDescriptor2 {
  ptr @"??_7type_info@@6B@", ptr null, [3 x i8] c".H\00"
}

declare void @may_throw()
declare void @dtor_guard(ptr)
declare i32 @__C_specific_handler(...)
declare i32 @_CxxFrameHandler(...)

define i32 @seh_catchall() personality ptr @__C_specific_handler {
entry:
  invoke void @may_throw()
          to label %done unwind label %dispatch

dispatch:
  %cs = catchswitch within none [label %handler] unwind to caller

handler:
  %cp = catchpad within %cs [ptr null]
  catchret from %cp to label %caught

caught:
  ret i32 42

done:
  ret i32 0
}

define i32 @cxx_try_catch() personality ptr @_CxxFrameHandler {
entry:
  %g = alloca %struct.Guard, align 1
  %e = alloca i32, align 4
  invoke void @may_throw()
          to label %done unwind label %cleanup

cleanup:
  %cp = cleanuppad within none []
  call void @dtor_guard(ptr %g) nounwind [ "funclet"(token %cp) ]
  cleanupret from %cp unwind label %dispatch

dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %pad = catchpad within %cs [ptr @"??_R0H@8", i32 0, ptr %e]
  %v = load i32, ptr %e, align 4
  catchret from %pad to label %caught

caught:
  ret i32 1

done:
  call void @dtor_guard(ptr %g) nounwind
  ret i32 0
}

; ASM-LABEL: seh_catchall:
; ASM:       .seh_handler __C_specific_handler, @unwind, @except
; ASM:       .seh_handlerdata
; ASM:       .long (.Llsda_end0-.Llsda_begin0)/32 # Number of call sites
; ASM-NEXT:  .long 0 # Alignment padding
; ASM-NEXT:  .Llsda_begin0:
; ASM-NEXT:  .quad .Ltmp{{[0-9]+}} # LabelStart
; ASM-NEXT:  .quad .Ltmp{{[0-9]+}} # LabelEnd
; ASM-NEXT:  .quad .Lseh_catch_all_filter0 # FilterFunction
; ASM-NEXT:  .quad .LBB0_{{[0-9]+}} # ExceptionHandler
; ASM-NEXT:  .Llsda_end0:
; ASM-NEXT:  .Lseh_catchall$parent_frame_align_mask = -1
; ASM-NEXT:  .text
; ASM-NEXT:  .seh_endproc

; ASM-LABEL: cxx_try_catch:
; ASM:       .seh_handler _CxxFrameHandler, @unwind, @except
; ASM:       .seh_handlerdata
; ASM:       $cppxdata$cxx_try_catch:
; ASM-NEXT:  .long 429065504 # MagicNumber
; ASM-NEXT:  .long 3 # MaxState
; ASM-NEXT:  .quad $stateUnwindMap$cxx_try_catch # UnwindMap
; ASM-NEXT:  .long 1 # NumTryBlocks
; ASM-NEXT:  .quad $tryMap$cxx_try_catch # TryBlockMap
; ASM-NEXT:  .long -{{[0-9]+}} # EHContextDelta
; ASM-NEXT:  .long 0 # IPMapEntries
; ASM-NEXT:  .quad 0 # IPToStateXData
; ASM-NEXT:  $stateUnwindMap$cxx_try_catch:
; ASM-NEXT:  .long -1 # ToState
; ASM-NEXT:  .quad 0 # Action
; ASM-NEXT:  .long 0 # ToState
; ASM-NEXT:  .quad "?dtor${{[0-9]+}}@?0?cxx_try_catch@4HA" # Action
; ASM-NEXT:  .long -1 # ToState
; ASM-NEXT:  .quad 0 # Action
; ASM-NEXT:  $tryMap$cxx_try_catch:
; ASM-NEXT:  .long 0 # TryLow
; ASM-NEXT:  .long 1 # TryHigh
; ASM-NEXT:  .long 1 # NumCatches
; ASM-NEXT:  .quad $handlerMap$0$cxx_try_catch # HandlerArray
; ASM-NEXT:  $handlerMap$0$cxx_try_catch:
; ASM-NEXT:  .long 0 # Adjectives
; ASM-NEXT:  .quad "??_R0H@8" # Type
; ASM-NEXT:  .long -{{[0-9]+}} # CatchObjOffset
; ASM-NEXT:  .quad "?catch${{[0-9]+}}@?0?cxx_try_catch@4HA" # Handler
; ASM-NEXT:  .text
; ASM-NEXT:  .seh_endproc

; Synthesized leaf catch-all filter for __C_specific_handler:
;   lda $0, 1($31)     (0x201f0001 = 538902529)
;   ret $31, ($26), 1  (0x6bfa8001 = 1811578881)
; ASM:       .Lseh_catch_all_filter0:
; ASM-NEXT:  .long 538902529 # lda $0, 1($31)
; ASM-NEXT:  .long 1811578881 # ret $31, ($26), 1

; OBJ:      Format: COFF-Alpha64
; OBJ:      Machine: IMAGE_FILE_MACHINE_ALPHA64 (0x284)
; .xdata layout:
;   seh_catchall SCOPE_TABLE: 4 (Count) + 4 (Pad) + 32 (1 entry) = 40 (0x28)
;   cxx_try_catch C++ EH: 44 (FuncInfo) + 3*12 (UnwindMap) + 20 (TryBlockMap) + 24 (HandlerType) = 124 (0x7C)
;   Total = 164 (0xA4)
; OBJ:      Name: .xdata
; OBJ-NEXT: VirtualSize: 0x0
; OBJ-NEXT: VirtualAddress: 0x0
; OBJ-NEXT: RawDataSize: 0xA4
; 4 functions (seh_catchall, cxx_try_catch, dtor funclet, catch funclet) * 40 bytes = 160 (0xA0).
; OBJ:      Name: .pdata
; OBJ-NEXT: VirtualSize: 0x0
; OBJ-NEXT: VirtualAddress: 0x0
; OBJ-NEXT: RawDataSize: 0xA0
; OBJ:      Section ({{[0-9]+}}) .xdata {
; OBJ-NEXT:   0x8 IMAGE_REL_ALPHA_REFQUAD .text
; OBJ-NEXT:   0x10 IMAGE_REL_ALPHA_REFQUAD .text
; OBJ-NEXT:   0x18 IMAGE_REL_ALPHA_REFQUAD .text
; OBJ-NEXT:   0x20 IMAGE_REL_ALPHA_REFQUAD .text
; OBJ-NEXT:   0x30 IMAGE_REL_ALPHA_REFQUAD $stateUnwindMap$cxx_try_catch
; OBJ-NEXT:   0x3C IMAGE_REL_ALPHA_REFQUAD $tryMap$cxx_try_catch
; OBJ-NEXT:   0x64 IMAGE_REL_ALPHA_REFQUAD ?dtor${{[0-9]+}}@?0?cxx_try_catch@4HA
; OBJ-NEXT:   0x84 IMAGE_REL_ALPHA_REFQUAD $handlerMap$0$cxx_try_catch
; OBJ-NEXT:   0x90 IMAGE_REL_ALPHA_REFQUAD ??_R0H@8
; OBJ-NEXT:   0x9C IMAGE_REL_ALPHA_REFQUAD ?catch${{[0-9]+}}@?0?cxx_try_catch@4HA
; OBJ-NEXT: }
; OBJ:      Section ({{[0-9]+}}) .pdata {
; OBJ-NEXT:   0x0 IMAGE_REL_ALPHA_REFQUAD .text
; OBJ-NEXT:   0x8 IMAGE_REL_ALPHA_REFQUAD .text
; OBJ-NEXT:   0x10 IMAGE_REL_ALPHA_REFQUAD __C_specific_handler
; OBJ-NEXT:   0x18 IMAGE_REL_ALPHA_REFQUAD .xdata
; OBJ-NEXT:   0x20 IMAGE_REL_ALPHA_REFQUAD .text
; OBJ-NEXT:   0x28 IMAGE_REL_ALPHA_REFQUAD .text
; OBJ-NEXT:   0x30 IMAGE_REL_ALPHA_REFQUAD .text
; OBJ-NEXT:   0x38 IMAGE_REL_ALPHA_REFQUAD _CxxFrameHandler
; OBJ-NEXT:   0x40 IMAGE_REL_ALPHA_REFQUAD $cppxdata$cxx_try_catch
; OBJ-NEXT:   0x48 IMAGE_REL_ALPHA_REFQUAD .text
; OBJ-NEXT:   0x50 IMAGE_REL_ALPHA_REFQUAD .text
; OBJ-NEXT:   0x58 IMAGE_REL_ALPHA_REFQUAD .text
; OBJ-NEXT:   0x70 IMAGE_REL_ALPHA_REFQUAD .text
; OBJ-NEXT:   0x78 IMAGE_REL_ALPHA_REFQUAD .text
; OBJ-NEXT:   0x80 IMAGE_REL_ALPHA_REFQUAD .text
; OBJ-NEXT:   0x98 IMAGE_REL_ALPHA_REFQUAD .text
; OBJ-NEXT: }
