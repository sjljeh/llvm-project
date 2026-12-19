; RUN: opt -passes=lower-trapping-eh -mtriple=x86_64-pc-windows-msvc < %s | llc -mtriple=x86_64-pc-windows-msvc -O2 | FileCheck %s
; RUN: opt -passes=lower-trapping-eh -mtriple=x86_64-pc-windows-msvc < %s | llc -mtriple=x86_64-pc-windows-msvc -O2 -filetype=obj -o %t.obj

declare i32 @__C_specific_handler(...)
declare i32 @__CxxFrameHandler4(...)
declare void @llvm.seh.try.begin()
declare void @llvm.seh.try.end()
declare void @llvm.seh.scope.begin()
declare void @llvm.seh.scope.end()
declare void @callee_byval(ptr byval([64 x i8]) align 32)
declare void @dtor(ptr)
declare void @may_throw()

; 1. FinalizeISel custom-inserter MBB splitting (CMOV_FR32 inside a rotated
;    async-EH loop) under FH4 must produce monotonic labels and assemble cleanly
;    to an object file without inverted LabelStart > LabelEnd.
define float @fh4_cmov_split_loop(ptr %p, i32 %n) "async-exceptions" personality ptr @__CxxFrameHandler4 {
; CHECK-LABEL: fh4_cmov_split_loop:
; CHECK:       $ip2state$fh4_cmov_split_loop:
entry:
  invoke void @llvm.seh.try.begin()
          to label %loop unwind label %catch.disp

loop:
  %i = phi i32 [ 0, %entry ], [ %inc, %loop ]
  %acc = phi float [ 0.0, %entry ], [ %sel, %loop ]
  %gep = getelementptr inbounds float, ptr %p, i32 %i
  %v = load float, ptr %gep, align 4
  %cmp = fcmp ogt float %v, %acc
  %sel = select i1 %cmp, float %v, float %acc
  %inc = add nuw nsw i32 %i, 1
  %done = icmp eq i32 %inc, %n
  br i1 %done, label %try.end, label %loop

try.end:
  invoke void @llvm.seh.try.end()
          to label %exit unwind label %catch.disp

catch.disp:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr null, i32 64, ptr null]
  catchret from %cp to label %exit

exit:
  %res = phi float [ %sel, %try.end ], [ -1.0, %catch ]
  ret float %res
}

; 2. Under async EH, MachineSink must NOT sink the unconditional faulting load
;    out of %try.body into conditional %cold (doing so would suppress a fault
;    when %c is true). The unconditional load stays wrapped in %try.body, and
;    %cold still receives valid async-EH labels.
define i32 @sink_into_empty_mbb(ptr %p, i1 %c) personality ptr @__C_specific_handler {
; CHECK-LABEL: sink_into_empty_mbb:
; CHECK:       # %try.body
; CHECK-NEXT:  .Ltmp{{[0-9]+}}:
; CHECK-NEXT:    nop
; CHECK-NEXT:    movl (%rcx), %[[V:[a-z0-9]+]]
; CHECK:       # %cold
; CHECK-NEXT:  .Ltmp{{[0-9]+}}:
; CHECK-NEXT:    movl %[[V]], %eax
; CHECK-NEXT:  .Ltmp{{[0-9]+}}:
entry:
  invoke void @llvm.seh.try.begin()
          to label %try.body unwind label %except.disp

try.body:
  %v = load i32, ptr %p, align 4
  br i1 %c, label %hot, label %cold

hot:
  br label %try.end

cold:
  br label %try.end

try.end:
  %r = phi i32 [ 0, %hot ], [ %v, %cold ]
  invoke void @llvm.seh.try.end()
          to label %exit unwind label %except.disp

except.disp:
  %cs = catchswitch within none [label %except] unwind to caller

except:
  %cp = catchpad within %cs [ptr null]
  catchret from %cp to label %exit

exit:
  %out = phi i32 [ %r, %try.end ], [ -1, %except ]
  ret i32 %out
}

; 3. Faulting indirectbr terminator (JMP64m) must be covered by an async-EH
;    range (non-empty .Llsda_begin / .Llsda_end).
define i32 @faulting_indirectbr_terminator(ptr %pp) personality ptr @__C_specific_handler {
; CHECK-LABEL: faulting_indirectbr_terminator:
; CHECK:       .Ltmp[[IB_S:[0-9]+]]:
; CHECK-NEXT:    nop
; CHECK-NEXT:    jmpq *(%rcx)
; CHECK-NEXT:  .Ltmp[[IB_E:[0-9]+]]:
; CHECK-LABEL: .Llsda_begin1:
; CHECK-NEXT:    .long .Ltmp[[IB_S]]@IMGREL
; CHECK-NEXT:    .long .Ltmp[[IB_E]]@IMGREL
entry:
  invoke void @llvm.seh.try.begin()
          to label %try.body unwind label %except.disp

try.body:
  %addr = load ptr, ptr %pp, align 8
  indirectbr ptr %addr, [label %t1, label %t2]

t1:
  invoke void @llvm.seh.try.end()
          to label %e1 unwind label %except.disp
e1:
  ret i32 1

t2:
  invoke void @llvm.seh.try.end()
          to label %e2 unwind label %except.disp
e2:
  ret i32 2

except.disp:
  %cs = catchswitch within none [label %except] unwind to caller

except:
  %cp = catchpad within %cs [ptr null]
  catchret from %cp to label %e3
e3:
  ret i32 -1
}

; 4. FH4 direct destructor optimization must bail out when an over-aligned byval
;    call triggers dynamic stack realignment, keeping the outlined cleanup
;    funclet instead of emitting DtorWithObj.
define void @fh4_byval_align32(ptr %src) personality ptr @__CxxFrameHandler4 {
; CHECK-LABEL: fh4_byval_align32:
; CHECK:       andq $-32, %rsp
; CHECK-LABEL: "?dtor${{[0-9]+}}@?0?fh4_byval_align32@4HA":
; CHECK:       callq dtor
; CHECK-LABEL: $stateUnwindMap$fh4_byval_align32:
; CHECK-NOT:   dtor@IMGREL
; CHECK:       "?dtor${{[0-9]+}}@?0?fh4_byval_align32@4HA"@IMGREL
entry:
  %obj = alloca i32, align 4
  invoke void @callee_byval(ptr byval([64 x i8]) align 32 %src)
          to label %cont unwind label %ehcleanup

cont:
  call void @dtor(ptr %obj)
  ret void

ehcleanup:
  %cp = cleanuppad within none []
  call void @dtor(ptr %obj) [ "funclet"(token %cp) ]
  cleanupret from %cp unwind to caller
}

; 5. Unused non-dereferenceable load under async-EH must be emitted by
;    SelectionDAG so hardware access violations are preserved.
define i32 @unused_load_preserved_eha(ptr %p) "async-exceptions" personality ptr @__C_specific_handler {
; CHECK-LABEL: unused_load_preserved_eha:
; CHECK:       movl (%rcx), %{{.*}}
entry:
  invoke void @llvm.seh.try.begin()
          to label %try.body unwind label %except.disp

try.body:
  %dead = load i32, ptr %p, align 4
  invoke void @llvm.seh.try.end()
          to label %exit unwind label %except.disp

except.disp:
  %cs = catchswitch within none [label %except] unwind to caller

except:
  %cp = catchpad within %cs [ptr null]
  catchret from %cp to label %exit

exit:
  %r = phi i32 [ 14, %try.body ], [ 99, %except ]
  ret i32 %r
}
