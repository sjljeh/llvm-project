// RUN: %clang_cc1 -triple powerpcle-pc-windows-msvc -emit-llvm -o - %s | FileCheck %s

// Aggregates larger than the 32-byte (8-register) window must be passed as a
// single non-flattened [N x i32] argument rather than N scalar i32 parameters.
typedef struct {
  int words[16];
} Large64;

// CHECK-LABEL: define dso_local void @take_large([16 x i32] inreg %x.coerce)
void take_large(Large64 x) {
  (void)x;
}
