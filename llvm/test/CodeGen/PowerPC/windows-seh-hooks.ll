; RUN: llc -mtriple=powerpcle-pc-windows-msvc12.0 -O2 -verify-machineinstrs < %s | FileCheck %s

; Verify PowerPC NT WinEH backend hooks:
; 1. llvm.seh.localunwind lowers to ..__jump_unwind(ParentEstablisherFrame, TargetPc),
;    using r31 + ParentFrameSize (or r30 + 0 when realigned), NOT raw r31.
; 2. llvm.frameaddress(0) and llvm.sponentry() resolve to the current function
;    or funclet's own entry SP (r1 + FuncletSize inside funclets).
; 3. Leaf EH functions with FrameSize == 0 still save r2 (TOC) at 8(r1).
; 4. Realigned SEH parent publishes .L...$parent_frame_align_mask via WinException.
; 5. Dynamic allocas inside funclets restore from the backchain 0(r1).

%rtti.TypeDescriptor2 = type { ptr, ptr, [3 x i8] }
@"??_7type_info@@6B@" = external constant ptr
@"??_R0H@8" = linkonce_odr global %rtti.TypeDescriptor2 { ptr @"??_7type_info@@6B@", ptr null, [3 x i8] c".H\00" }

declare i32 @__C_specific_handler(...)
declare i32 @__CxxFrameHandler(...)
declare void @llvm.seh.localunwind()
declare ptr @llvm.frameaddress.p0(i32 immarg)
declare ptr @llvm.sponentry.p0()
declare void @llvm.localescape(...)
declare ptr @llvm.eh.recoverfp(ptr, ptr)
declare ptr @llvm.localrecover(ptr, ptr, i32 immarg)
declare void @may_fault()
declare void @use_ptrs(ptr, ptr)
declare i32 @filt_cb(i32)

define internal i32 @__clang_seh_local_unwind_filter(ptr, ptr) {
entry:
  ret i32 0
}

; CHECK-LABEL: ..seh_localunwind_v2:
; CHECK:         stwu 1, -[[LU_FS:[0-9]+]](1)
; CHECK:         addi 3, 31, [[LU_FS]]
; CHECK:         bl ..__jump_unwind
define i32 @seh_localunwind_v2(i32 %cond) personality ptr @__C_specific_handler {
entry:
  invoke void @may_fault()
          to label %check unwind label %ehcleanup

check:
  %c = icmp ne i32 %cond, 0
  br i1 %c, label %bail, label %normal

bail:
  invoke void @llvm.seh.localunwind()
          to label %unreach unwind label %dispatch

unreach:
  unreachable

normal:
  invoke void @may_fault()
          to label %done unwind label %ehcleanup

ehcleanup:
  %cp = cleanuppad within none []
  call void @may_fault() [ "funclet"(token %cp) ]
  cleanupret from %cp unwind label %dispatch

dispatch:
  %cs = catchswitch within none [label %target_pad] unwind to caller

target_pad:
  %cp2 = catchpad within %cs [ptr @__clang_seh_local_unwind_filter]
  catchret from %cp2 to label %target

done:
  ret i32 0

target:
  ret i32 42
}

; CHECK-LABEL: ..funclet_frameaddr_sponentry:
; CHECK:         stwu 1, -[[PARENT_FS:[0-9]+]](1)
; CHECK-DAG:     addi 3, 31, [[PARENT_FS]]
; CHECK-DAG:     addi 4, 31, [[PARENT_FS]]
; CHECK:         bl ..use_ptrs
; CHECK-LABEL: "?catch${{[0-9]+}}@?0?funclet_frameaddr_sponentry@4HA":
; CHECK:         stwu 1, -[[FUNC_FS:[0-9]+]](1)
; CHECK:         .seh_endprologue
; CHECK-DAG:     addi 3, 1, [[FUNC_FS]]
; CHECK-DAG:     addi 4, 1, [[FUNC_FS]]
; CHECK:         bl ..use_ptrs
; CHECK:         .seh_handlerdata $cppxdata$funclet_frameaddr_sponentry
define void @funclet_frameaddr_sponentry() personality ptr @__CxxFrameHandler {
entry:
  %e = alloca i32, align 4
  %fa0 = call ptr @llvm.frameaddress.p0(i32 0)
  %sp0 = call ptr @llvm.sponentry.p0()
  call void @use_ptrs(ptr %fa0, ptr %sp0)
  invoke void @may_fault()
          to label %done unwind label %dispatch

dispatch:
  %cs = catchswitch within none [label %catch] unwind to caller

catch:
  %cp = catchpad within %cs [ptr @"??_R0H@8", i32 0, ptr %e]
  %fa1 = call ptr @llvm.frameaddress.p0(i32 0) [ "funclet"(token %cp) ]
  %sp1 = call ptr @llvm.sponentry.p0() [ "funclet"(token %cp) ]
  call void @use_ptrs(ptr %fa1, ptr %sp1) [ "funclet"(token %cp) ]
  catchret from %cp to label %done

done:
  ret void
}

; CHECK-LABEL: ..leaf_eh_saves_toc:
; CHECK:         .seh_proc ..leaf_eh_saves_toc
; CHECK:         stw 2, 8(1)
; CHECK-NEXT:    .seh_endprologue
; CHECK:         blr
define i32 @leaf_eh_saves_toc(ptr %p) personality ptr @__C_specific_handler {
entry:
  %v = load volatile i32, ptr %p, align 4
  ret i32 %v
}

; CHECK-LABEL: ..realigned_seh_parent:
; CHECK:         stwux 1, 1, 12
; CHECK:         .Lrealigned_seh_parent$parent_frame_offset = -{{[0-9]+}}
; CHECK:         .Lrealigned_seh_parent$parent_frame_align_mask = -64
; CHECK-LABEL: "..?filt$0@0@realigned_seh_parent@@":
; CHECK:         .Lrealigned_seh_parent$parent_frame_offset@ha
; CHECK:         .Lrealigned_seh_parent$parent_frame_align_mask@ha
define i32 @realigned_seh_parent(i32 %x) personality ptr @__C_specific_handler {
entry:
  %buf = alloca [16 x i32], align 64
  call void (...) @llvm.localescape(ptr %buf)
  store i32 %x, ptr %buf, align 64
  invoke void @may_fault()
          to label %done unwind label %dispatch

dispatch:
  %cs = catchswitch within none [label %except] unwind to caller

except:
  %cp = catchpad within %cs [ptr @"?filt$0@0@realigned_seh_parent@@"]
  catchret from %cp to label %done

done:
  %v = load i32, ptr %buf, align 64
  ret i32 %v
}

define internal i32 @"?filt$0@0@realigned_seh_parent@@"(ptr %eptrs, ptr %frame) {
entry:
  %fp = call ptr @llvm.eh.recoverfp(ptr @realigned_seh_parent, ptr %frame)
  %buf = call ptr @llvm.localrecover(ptr @realigned_seh_parent, ptr %fp, i32 0)
  %v = load i32, ptr %buf, align 64
  %r = call i32 @filt_cb(i32 %v)
  ret i32 %r
}

; CHECK-LABEL: ..funclet_vla_epilogue:
; CHECK-LABEL: "?dtor${{[0-9]+}}@?0?funclet_vla_epilogue@4HA":
; CHECK:         .seh_endprologue
; CHECK:         lwz 12, 0(1)
; CHECK:         mr 1, 12
; CHECK:         blr
define void @funclet_vla_epilogue(i32 %n) personality ptr @__C_specific_handler {
entry:
  invoke void @may_fault()
          to label %done unwind label %ehcleanup

ehcleanup:
  %cp = cleanuppad within none []
  %vla = alloca i8, i32 %n, align 4
  call void @use_ptrs(ptr %vla, ptr %vla) [ "funclet"(token %cp) ]
  cleanupret from %cp unwind to caller

done:
  ret void
}
