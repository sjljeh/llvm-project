; RUN: opt -S -passes=inline < %s | FileCheck %s

; Inlining an "async-exceptions" callee into a synchronous caller must propagate
; "async-exceptions" to the caller (matching null_pointer_is_valid propagation).
define internal i32 @eha_callee(ptr %p) #0 {
  %v = load i32, ptr %p, align 4
  ret i32 %v
}

define i32 @ehsc_caller(ptr %p) {
; CHECK: define i32 @ehsc_caller(ptr %p) #[[ATTR:[0-9]+]]
  %v = call i32 @eha_callee(ptr %p)
  ret i32 %v
}

; CHECK: attributes #[[ATTR]] = { {{.*}}"async-exceptions"{{.*}} }

attributes #0 = { alwaysinline null_pointer_is_valid "async-exceptions" }
