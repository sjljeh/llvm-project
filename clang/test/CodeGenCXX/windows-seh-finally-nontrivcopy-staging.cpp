// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -emit-llvm -o - %s | FileCheck %s

// Types with a non-trivial copy constructor and trivial
// destructor must still use return-value staging inside __finally so an
// aborted inner return does not clobber the outer pending return value.

struct NonTrivCopy {
  int id;
  NonTrivCopy(int i) : id(i) {}
  NonTrivCopy(const NonTrivCopy &o) : id(o.id) {}
};

NonTrivCopy aborted_nontrivcopy_return() {
  __try {
    return NonTrivCopy(1);
  } __finally {
    __try {
      return NonTrivCopy(2);
    } __finally {
      goto done;
    }
  done:;
  }
}

// CHECK-LABEL: define internal void @"?fin$0@0@aborted_nontrivcopy_return@@"
// CHECK: %seh.finally.retval.tmp = alloca %struct.NonTrivCopy
