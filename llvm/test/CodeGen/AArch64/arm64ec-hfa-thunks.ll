; RUN: llc -mtriple=arm64ec-pc-windows-msvc < %s | FileCheck %s

%struct.F1 = type { float }
%struct.F2 = type { float, float }
%struct.F3 = type { float, float, float }
%struct.NestedF3 = type { %struct.F2, float }
%struct.D2 = type { double, double }

; Single-float HFA struct omits '4' -> $ientry_thunk$cdecl$F$v
define dso_local %struct.F1 @ret_f1() {
  ret %struct.F1 { float 1.0 }
}

; Two-float HFA struct -> $ientry_thunk$cdecl$F8$v
define dso_local %struct.F2 @ret_f2() {
  ret %struct.F2 { float 1.0, float 2.0 }
}

; Three-float HFA struct -> $ientry_thunk$cdecl$F12$v
define dso_local %struct.F3 @ret_f3() {
  ret %struct.F3 { float 1.0, float 2.0, float 3.0 }
}

; Nested HFA struct -> reuses $ientry_thunk$cdecl$F12$v
define dso_local %struct.NestedF3 @ret_nested_f3() {
  ret %struct.NestedF3 { %struct.F2 { float 1.0, float 2.0 }, float 3.0 }
}

; Two-double HFA struct -> $ientry_thunk$cdecl$D16$v
define dso_local %struct.D2 @ret_d2() {
  ret %struct.D2 { double 1.0, double 2.0 }
}

; Exit thunk for single-float HFA array return omits '4' -> $iexit_thunk$cdecl$F$v
declare [1 x float] @ext_ret_f1()
define dso_local [1 x float] @call_ext_ret_f1() {
  %r = call [1 x float] @ext_ret_f1()
  ret [1 x float] %r
}

; CHECK-NOT: $ientry_thunk$cdecl$F4$v
; CHECK-NOT: $iexit_thunk$cdecl$F4$v
; CHECK-DAG: .def $ientry_thunk$cdecl$F$v;
; CHECK-DAG: .def $ientry_thunk$cdecl$F8$v;
; CHECK-DAG: .def $ientry_thunk$cdecl$F12$v;
; CHECK-DAG: .def $ientry_thunk$cdecl$D16$v;
; CHECK-DAG: .def $iexit_thunk$cdecl$F$v;
; CHECK:     .hybmp$x
; CHECK-DAG: .symidx $ientry_thunk$cdecl$F$v
; CHECK-DAG: .symidx $ientry_thunk$cdecl$F8$v
; CHECK-DAG: .symidx $ientry_thunk$cdecl$F12$v
; CHECK-DAG: .symidx $ientry_thunk$cdecl$D16$v
