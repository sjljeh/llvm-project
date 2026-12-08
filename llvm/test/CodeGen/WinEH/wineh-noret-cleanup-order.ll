; RUN: llc -mtriple=x86_64-pc-windows-msvc < %s | FileCheck %s

declare i32 @__C_specific_handler(...)
declare void @may_throw()
declare void @noret_throw() noreturn
declare void @outer_fin()

; HIGH-02: A multi-block noreturn nested cleanup pad appearing BEFORE its
; enclosing cleanup pad in IR block order must still unwind to the outer
; cleanup pad (both inner and outer handlers must appear in the scope table).
; CHECK-LABEL: noret_nested_cleanup_order:
; CHECK:       .seh_handlerdata
; CHECK:       "?dtor${{[0-9]+}}@?0?noret_nested_cleanup_order@4HA"@IMGREL
; CHECK:       "?dtor${{[0-9]+}}@?0?noret_nested_cleanup_order@4HA"@IMGREL
define void @noret_nested_cleanup_order(i1 %cond) personality ptr @__C_specific_handler {
entry:
  invoke void @may_throw()
          to label %done unwind label %inner.cleanup

inner.cleanup:
  %inner.cp = cleanuppad within none []
  br i1 %cond, label %inner.left, label %inner.right

inner.left:
  invoke void @noret_throw() [ "funclet"(token %inner.cp) ]
          to label %unreach unwind label %outer.cleanup

inner.right:
  invoke void @noret_throw() [ "funclet"(token %inner.cp) ]
          to label %unreach unwind label %outer.cleanup

outer.cleanup:
  %outer.cp = cleanuppad within none []
  call void @outer_fin() [ "funclet"(token %outer.cp) ]
  cleanupret from %outer.cp unwind to caller

unreach:
  unreachable

done:
  ret void
}
