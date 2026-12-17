; RUN: llc -mtriple=riscv64-pc-windows-msvc -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=riscv64-pc-windows-msvc -filetype=obj < %s -o /dev/null
; RUN: llc -mtriple=riscv64-pc-windows-msvc -mattr=+zimop,+zicfiss,-zcmop -verify-machineinstrs < %s | FileCheck %s --check-prefix=NO-ZCMOP
; RUN: llc -mtriple=riscv64-pc-windows-msvc -mattr=+zimop,+zcmop,+zicfiss -verify-machineinstrs < %s | FileCheck %s --check-prefix=WITH-ZCMOP

declare dso_local i32 @__C_specific_handler(...)
declare dso_local i32 @__CxxFrameHandler4(...)
declare dso_local void @may_throw()
declare dso_local void @ext_use(ptr)
declare dso_local void @ext_i32(i32)

declare ptr @llvm.localaddress()
declare void @llvm.localescape(...)
declare ptr @llvm.localrecover(ptr, ptr, i32 immarg)
declare ptr @llvm.addressofreturnaddress()

@tls_var = dso_local thread_local global i32 0, align 4

; 1. SEH __finally using llvm.localaddress / llvm.localescape / llvm.localrecover.
define dso_local i32 @seh_localaddress(i32 %x) uwtable personality ptr @__C_specific_handler {
; CHECK-LABEL: seh_localaddress:
; CHECK:       .seh_proc seh_localaddress
; CHECK:       addi s0, sp, 16
; CHECK:       .seh_endprologue
; CHECK-LABEL: "?dtor$2@?0?seh_localaddress@4HA":
; CHECK:       .seh_proc "?dtor$2@?0?seh_localaddress@4HA"
; CHECK:       lpad 0
; CHECK-NEXT:  .seh_lpad
; CHECK:       .seh_endprologue
; CHECK:       addi s0, a1, -16
entry:
  %local = alloca i32, align 4
  call void (...) @llvm.localescape(ptr %local)
  store i32 %x, ptr %local, align 4
  invoke void @may_throw()
      to label %cont unwind label %ehcleanup

cont:
  %fp = call ptr @llvm.localaddress()
  %p = call ptr @llvm.localrecover(ptr @seh_localaddress, ptr %fp, i32 0)
  %v = load i32, ptr %p, align 4
  ret i32 %v

ehcleanup:
  %cp = cleanuppad within none []
  %fp2 = call ptr @llvm.localaddress()
  %p2 = call ptr @llvm.localrecover(ptr @seh_localaddress, ptr %fp2, i32 0)
  %v2 = load i32, ptr %p2, align 4
  call void @ext_i32(i32 %v2) [ "funclet"(token %cp) ]
  cleanupret from %cp unwind to caller
}

; 2. /GS security cookie XOR with sp_entry frame anchor in prologue and epilogue.
define dso_local void @gs_cookie_xor() sspreq uwtable {
; CHECK-LABEL: gs_cookie_xor:
; CHECK:       .seh_handler __GSHandlerCheck, @unwind, @except
; CHECK:       addi sp, sp, -[[FS:[0-9]+]]
; CHECK:       .seh_endprologue
; CHECK:       auipc {{[a-z0-9]+}}, %pcrel_hi(__security_cookie)
; CHECK:       ld [[C1:[a-z0-9]+]], %pcrel_lo({{.*}})
; CHECK:       addi [[ANC1:[a-z0-9]+]], sp, [[FS]]
; CHECK:       xor [[MIX1:[a-z0-9]+]], [[C1]], [[ANC1]]
; CHECK:       sd [[MIX1]],
; CHECK:       call ext_use
; CHECK:       ld [[STORED:[a-z0-9]+]],
; CHECK:       addi [[ANC2:[a-z0-9]+]], sp, [[FS]]
; CHECK:       xor [[UNMIX:[a-z0-9]+]], [[STORED]], [[ANC2]]
; CHECK:       bne
; CHECK:       call __security_check_cookie
entry:
  %buf = alloca [32 x i8], align 8
  call void @ext_use(ptr %buf)
  ret void
}

; 3. Dynamic alloca (__chkstk) with debug info / CallSitesInfo must not assert.
define dso_local void @chkstk_debug_callsite(i64 %n) uwtable !dbg !7 {
; CHECK-LABEL: chkstk_debug_callsite:
; CHECK:       call t0, __chkstk
; CHECK-NEXT:  sub sp, sp, t1
; CHECK:       call ext_use
entry:
  %p = alloca i8, i64 %n, align 16, !dbg !10
  call void @ext_use(ptr %p), !dbg !10
  ret void, !dbg !10
}

; 4. _AddressOfReturnAddress() returns fp + 8 on Windows.
define dso_local ptr @test_addr_of_retaddr() uwtable {
; CHECK-LABEL: test_addr_of_retaddr:
; CHECK:       sd s0, 0(sp)
; CHECK:       sd ra, 8(sp)
; CHECK:       mv s0, sp
; CHECK:       addi a0, s0, 8
entry:
  %r = call ptr @llvm.addressofreturnaddress()
  ret ptr %r
}

; 5. Zicfilp funclet lpad 0 + .seh_lpad on C++ FH4 cleanup funclet.
define dso_local void @fh4_lpad_funclet() uwtable personality ptr @__CxxFrameHandler4 {
; CHECK-LABEL: fh4_lpad_funclet:
; CHECK:       .seh_proc fh4_lpad_funclet
; CHECK:       lpad 0
; CHECK-NEXT:  .seh_lpad
; CHECK-LABEL: "?dtor$2@?0?fh4_lpad_funclet@4HA":
; CHECK:       .seh_proc "?dtor$2@?0?fh4_lpad_funclet@4HA"
; CHECK:       lpad 0
; CHECK-NEXT:  .seh_lpad
entry:
  invoke void @may_throw()
      to label %cont unwind label %ehcleanup
cont:
  ret void
ehcleanup:
  %cp = cleanuppad within none []
  call void @ext_i32(i32 1) [ "funclet"(token %cp) ]
  cleanupret from %cp unwind to caller
}

; 6. Zicfiss on Windows requires both Zimop and Zcmop.
define dso_local void @zicfiss_zcmop_gate() uwtable {
; NO-ZCMOP-LABEL:   zicfiss_zcmop_gate:
; NO-ZCMOP-NOT:     sspush
; NO-ZCMOP-NOT:     sspopchk
; NO-ZCMOP:         ret
;
; WITH-ZCMOP-LABEL: zicfiss_zcmop_gate:
; WITH-ZCMOP:       sspush ra
; WITH-ZCMOP:       sspopchk t0
entry:
  call void @may_throw()
  ret void
}

; 7. Mangler::addByteCountSuffix must handle scalable RVV x86_vectorcallcc.
define dso_local x86_vectorcallcc <vscale x 2 x i64> @rvv_vec_mangle(<vscale x 2 x i64> %a, <vscale x 2 x i64> %b) #0 {
; CHECK-LABEL: "rvv_vec_mangle@@32":
entry:
  %r = add <vscale x 2 x i64> %a, %b
  ret <vscale x 2 x i64> %r
}

; 8. Windows TLS offset combine must not trigger signed overflow on INT64_MAX.
define dso_local ptr @tls_max_offset() {
; CHECK-LABEL: tls_max_offset:
; CHECK:       %secrel_hi(tls_var)
entry:
  %p = getelementptr i8, ptr @tls_var, i64 9223372036854775807
  ret ptr %p
}

attributes #0 = { "target-features"="+v" }

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!3, !4, !5, !6}

!0 = distinct !DICompileUnit(language: DW_LANG_C11, file: !1, producer: "clang", isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug)
!1 = !DIFile(filename: "test.c", directory: ".")
!2 = !{}
!3 = !{i32 2, !"CodeView", i32 1}
!4 = !{i32 2, !"Debug Info Version", i32 3}
!5 = !{i32 8, !"cf-protection-branch", i32 1}
!6 = !{i32 7, !"uwtable", i32 2}
!7 = distinct !DISubprogram(name: "chkstk_debug_callsite", scope: !1, file: !1, line: 1, type: !8, scopeLine: 1, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0, retainedNodes: !2)
!8 = !DISubroutineType(types: !9)
!9 = !{null}
!10 = !DILocation(line: 2, column: 1, scope: !7)
