; RUN: llc -mtriple=thumbv7-pc-windows-msvc -O2 < %s | FileCheck %s
; RUN: llc -mtriple=thumbv7-pc-windows-msvc -O2 < %s | llvm-mc -triple=thumbv7-pc-windows-msvc -filetype=obj | llvm-objdump -r - | FileCheck %s --check-prefix=OBJ

declare i32 @__CxxFrameHandler3(...)
declare void @may_throw(i32)
declare void @sink(i32)

@"\01??_R0H@8" = external global ptr

; Verify full Windows ARM32 __CxxFrameHandler3 codegen:
; 1. Parent initializes 8-byte UnwindHelp slot to -2 (-2, -2) via mvn r12, #1.
; 2. Catch funclet loads continuation label into r0 (movw/movt) before epilogue.
; 3. FuncInfo emits UnwindHelp (40 bytes total) and HandlerType omits
;    ParentFrameOffset (16 bytes total).
; CHECK-LABEL: test_catchint:
; CHECK:       mvn r12, #1
; CHECK:       str.w r12, [r6{{.*}}]
; CHECK:       str.w r12, [r6, #{{[0-9]+}}]
; CHECK:       bl may_throw
; CHECK-LABEL: "?catch$2@?0?test_catchint@4HA":
; CHECK:       bl sink
; CHECK:       movw r0, :lower16:$MBB0_
; CHECK:       movt r0, :upper16:$MBB0_
; CHECK:       .seh_startepilogue
; CHECK:       bx lr
; CHECK-LABEL: $cppxdata$test_catchint:
; CHECK:       .long 429065506
; CHECK:       .long {{-[0-9]+}} @ UnwindHelp
; CHECK-LABEL: $handlerMap$0$test_catchint:
; CHECK:       .long 0 @ Adjectives
; CHECK:       .long "??_R0H@8"(imgrel) @ Type
; CHECK:       .long {{-[0-9]+}} @ CatchObjOffset
; CHECK:       .long "?catch$2@?0?test_catchint@4HA"(imgrel) @ Handler
; CHECK-NOT:   @ ParentFrameOffset
;
; Verify .s -> .obj round-trip preserves IMAGE_REL_ARM_ADDR32NB on .xdata.
; OBJ: RELOCATION RECORDS FOR [.xdata]:
; OBJ: IMAGE_REL_ARM_ADDR32NB __CxxFrameHandler3
; OBJ: IMAGE_REL_ARM_ADDR32NB ??_R0H@8
; OBJ: IMAGE_REL_ARM_ADDR32NB ?catch$2@?0?test_catchint@4HA
; OBJ-NOT: IMAGE_REL_ARM_ADDR32 {{ }}

define i32 @test_catchint(i32 %x) personality ptr @__CxxFrameHandler3 {
entry:
  %e = alloca i32, align 4
  invoke void @may_throw(i32 %x)
          to label %try.cont unwind label %catch.dispatch

catch.dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr @"\01??_R0H@8", i32 0, ptr %e]
  %ev = load i32, ptr %e, align 4
  %sum = add i32 %ev, %x
  call void @sink(i32 %sum) [ "funclet"(token %cp) ]
  catchret from %cp to label %try.cont

try.cont:
  ret i32 %x
}
