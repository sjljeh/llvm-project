; RUN: llc -mtriple=arm64ec-pc-windows-msvc < %s | FileCheck %s

; Odd-sized (3/5/6/7B) aggregates lowered as i24/i40/i48/i56 must be passed
; and returned indirectly via pointer ($m3/$m5/$m6/$m7) in ARM64EC thunks,
; matching x64 ABI rules where only power-of-two sizes <= 8 go in registers.

define dso_local i24 @entry_ret_3b(i24 %a) {
  ret i24 %a
}

define dso_local i40 @entry_ret_5b(i40 %a) {
  ret i40 %a
}

define dso_local i48 @entry_ret_6b(i48 %a) {
  ret i48 %a
}

define dso_local i56 @entry_ret_7b(i56 %a) {
  ret i56 %a
}

declare i24 @ext_3b(i24)
declare i40 @ext_5b(i40)
declare i48 @ext_6b(i48)
declare i56 @ext_7b(i56)

define dso_local i24 @exit_call_3b(i24 %a) {
  %r = call i24 @ext_3b(i24 %a)
  ret i24 %r
}

define dso_local i40 @exit_call_5b(i40 %a) {
  %r = call i40 @ext_5b(i40 %a)
  ret i40 %r
}

define dso_local i48 @exit_call_6b(i48 %a) {
  %r = call i48 @ext_6b(i48 %a)
  ret i48 %r
}

define dso_local i56 @exit_call_7b(i56 %a) {
  %r = call i56 @ext_7b(i56 %a)
  ret i56 %r
}

; CHECK-DAG: .def $ientry_thunk$cdecl$m3$m3;
; CHECK-DAG: .def $ientry_thunk$cdecl$m5$m5;
; CHECK-DAG: .def $ientry_thunk$cdecl$m6$m6;
; CHECK-DAG: .def $ientry_thunk$cdecl$m7$m7;
; CHECK-DAG: .def $iexit_thunk$cdecl$m3$m3;
; CHECK-DAG: .def $iexit_thunk$cdecl$m5$m5;
; CHECK-DAG: .def $iexit_thunk$cdecl$m6$m6;
; CHECK-DAG: .def $iexit_thunk$cdecl$m7$m7;
