; RUN: llc -mtriple=mipsel-pc-windows-msvc19.33 -O2 < %s | FileCheck %s --check-prefix=NTUW
; RUN: llc -mtriple=mipsel-pc-windows-msvc19.33 -O2 -filetype=obj < %s -o %t.obj
; RUN: %python %llvm_src_root/utils/ntuw-check.py %t.obj | FileCheck %s --check-prefix=EVERYPC
; RUN: llc -mtriple=mipsel-pc-windows-msvc19.33 -O2 -enable-tail-merge=false -ntuw-max-epilogue-scopes=1 -filetype=obj < %s -o %t.chain.obj
; RUN: llvm-readobj --unwind %t.chain.obj | FileCheck %s --check-prefix=CHAIN-OBJ
; RUN: llc -mtriple=mipsel-pc-windows-msvc12.0 -O0 < %s | FileCheck %s --check-prefix=DBG-O0

declare i32 @ext(i32)
declare void @use(ptr)

define private i32 @priv_callee(i32 %x) noinline {
  %a = call i32 @ext(i32 %x)
  %b = add i32 %a, 3
  ret i32 %b
}

; Tail call to a private ($*) function must still close the epilogue scope.
; NTUW-LABEL: private_tail:
; NTUW:         .seh_startepilogue
; NTUW:         j $priv_callee
; NTUW:         .seh_endepilogue
define i32 @private_tail(i32 %x) {
  %a = call i32 @ext(i32 %x)
  %b = tail call i32 @priv_callee(i32 %a)
  ret i32 %b
}

; Shrink-wrapped function with a switch jump table (jr) on the fast path
; outside the frame must not misclassify the jump table as LeavesFunction.
; NTUW-LABEL: shrinkwrap_switch:
; NTUW:         jr ${{[0-9]+}}
define i32 @shrinkwrap_switch(i32 %k, i32 %v) {
entry:
  switch i32 %k, label %slow [
    i32 0, label %c0
    i32 1, label %c1
    i32 2, label %c2
    i32 3, label %c3
    i32 4, label %c4
    i32 5, label %c5
  ]

c0:
  %r0 = xor i32 %v, 11
  ret i32 %r0
c1:
  %r1 = mul i32 %v, 7
  ret i32 %r1
c2:
  %r2 = shl i32 %v, 3
  ret i32 %r2
c3:
  %r3 = lshr i32 %v, 2
  ret i32 %r3
c4:
  %r4 = or i32 %v, 42
  ret i32 %r4
c5:
  %r5 = sub i32 99, %v
  ret i32 %r5

slow:
  %a = call i32 @ext(i32 %v)
  %b = call i32 @ext(i32 %a)
  %s = add i32 %a, %b
  ret i32 %s
}

; Chained NTUW record with /GS handler data must preserve non-zero HandlerData
; on the parent record (unwrapping ChainedParent before NTUW EmitUnwindInfo).
; CHAIN-OBJ:      Handler {
; CHAIN-OBJ-NEXT:   ExceptionHandler: __GSHandlerCheck
; CHAIN-OBJ-NEXT:   HandlerData: .xdata+0x
; CHAIN-OBJ-NEXT: }
; CHAIN-OBJ:      Chained {
define i32 @chained_gs(i32 %cond, i32 %idx) sspstrong uwtable {
entry:
  %buf = alloca [64 x i8], align 1
  call void @use(ptr %buf)
  %c = icmp eq i32 %cond, 0
  br i1 %c, label %ret0, label %ret1

ret0:
  %p0 = getelementptr i8, ptr %buf, i32 %idx
  %v0 = load i8, ptr %p0
  %r0 = sext i8 %v0 to i32
  ret i32 %r0

ret1:
  %a = call i32 @ext(i32 %idx)
  %p1 = getelementptr i8, ptr %buf, i32 %a
  %v1 = load i8, ptr %p1
  %r1 = sext i8 %v1 to i32
  ret i32 %r1
}

; Epilogue $sp release must still be placed in the delay slot of `jr $ra` at
; -O0 even when DBG_VALUE meta-instructions precede the return.
; DBG-O0-LABEL: debug_epilogue:
; DBG-O0:         jr $ra
; DBG-O0-NEXT:    addiu $sp, $sp,
define i32 @debug_epilogue(i32 %x) !dbg !4 {
  %a = call i32 @ext(i32 %x), !dbg !7
  #dbg_value(i32 %a, !6, !DIExpression(), !7)
  ret i32 %a, !dbg !7
}

; EVERYPC: 0 bad

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!2, !3}

!0 = distinct !DICompileUnit(language: DW_LANG_C11, file: !1, isOptimized: false, runtimeVersion: 0, emissionKind: FullDebug)
!1 = !DIFile(filename: "test.c", directory: ".")
!2 = !{i32 2, !"CodeView", i32 1}
!3 = !{i32 2, !"Debug Info Version", i32 3}
!4 = distinct !DISubprogram(name: "debug_epilogue", scope: !1, file: !1, line: 1, type: !5, scopeLine: 1, spFlags: DISPFlagDefinition, unit: !0)
!5 = !DISubroutineType(types: !{})
!6 = !DILocalVariable(name: "a", scope: !4, file: !1, line: 2, type: !8)
!7 = !DILocation(line: 2, column: 1, scope: !4)
!8 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
