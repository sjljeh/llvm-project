// RUN: %clang_cc1 -emit-llvm -std=c++20 -triple x86_64-pc-windows-msvc -fcxx-exceptions -fexceptions %s -o - | FileCheck %s

// Regression test for https://github.com/llvm/llvm-project/issues/191462:
// On the Microsoft C++ ABI, CatchableType::copyFunction lookup must perform
// copy-initialization (ignoring explicit constructors, including explicit
// forwarding-reference constructor templates like MSVC STL's
// std::_With_nested_v2), matching MSVC across explicit, explicit(true/false),
// deleted copy constructors, and explicit-copy-only fallback.

struct NonTrivial {
  int x;
  NonTrivial();
  NonTrivial(const NonTrivial &);
  ~NonTrivial();
};

// 1. Explicit template ctor + implicit copy ctor (std::_With_nested_v2 shape):
//    must record the implicit copy constructor, NOT the template constructor.
struct WithNestedLike : NonTrivial {
  WithNestedLike();
  template <class T> explicit WithNestedLike(T &&);
};
void throw_with_nested_like() { throw WithNestedLike(); }
// CHECK-DAG: @"_CT??_R0?AUWithNestedLike@@@8??0WithNestedLike@@QEAA@AEBU0@@Z4" = linkonce_odr unnamed_addr constant %eh.CatchableType {{.*}} @"??0WithNestedLike@@QEAA@AEBU0@@Z"
// CHECK-NOT: ??$?0AEAUWithNestedLike@@@WithNestedLike@@

// 2. Non-explicit template ctor + user copy ctor: copy-init from non-const
//    lvalue selects the template constructor (matching MSVC and [over.match.copy]).
struct NonExplicitTmpl {
  int x;
  NonExplicitTmpl();
  template <class T> NonExplicitTmpl(T &&);
  NonExplicitTmpl(const NonExplicitTmpl &);
};
void throw_non_explicit_tmpl() { throw NonExplicitTmpl(); }
// CHECK-DAG: @"_CT??_R0?AUNonExplicitTmpl@@@8??$?0AEAUNonExplicitTmpl@@@NonExplicitTmpl@@QEAA@AEAU0@@Z4" = linkonce_odr unnamed_addr constant %eh.CatchableType {{.*}} @"??$?0AEAUNonExplicitTmpl@@@NonExplicitTmpl@@QEAA@AEAU0@@Z"

// 3. C++20 explicit(true) vs explicit(false) template constructors.
struct CondExplicitTrue {
  int x;
  CondExplicitTrue();
  template <class T> explicit(true) CondExplicitTrue(T &&);
  CondExplicitTrue(const CondExplicitTrue &);
};
void throw_cond_explicit_true() { throw CondExplicitTrue(); }
// CHECK-DAG: @"_CT??_R0?AUCondExplicitTrue@@@8??0CondExplicitTrue@@QEAA@AEBU0@@Z4" = linkonce_odr unnamed_addr constant %eh.CatchableType {{.*}} @"??0CondExplicitTrue@@QEAA@AEBU0@@Z"
// CHECK-NOT: ??$?0AEAUCondExplicitTrue@@@CondExplicitTrue@@

struct CondExplicitFalse {
  int x;
  CondExplicitFalse();
  template <class T> explicit(false) CondExplicitFalse(T &&);
  CondExplicitFalse(const CondExplicitFalse &);
};
void throw_cond_explicit_false() { throw CondExplicitFalse(); }
// CHECK-DAG: @"_CT??_R0?AUCondExplicitFalse@@@8??$?0AEAUCondExplicitFalse@@@CondExplicitFalse@@QEAA@AEAU0@@Z4" = linkonce_odr unnamed_addr constant %eh.CatchableType {{.*}} @"??$?0AEAUCondExplicitFalse@@@CondExplicitFalse@@QEAA@AEAU0@@Z"

// 4. Explicit non-const copy ctor + non-explicit const copy ctor:
//    copy-init must skip the explicit mutable copy ctor and pick const&.
struct ExplicitMutableCopy {
  int x;
  ExplicitMutableCopy();
  explicit ExplicitMutableCopy(ExplicitMutableCopy &);
  ExplicitMutableCopy(const ExplicitMutableCopy &);
};
void throw_explicit_mutable_copy() { throw ExplicitMutableCopy(); }
// CHECK-DAG: @"_CT??_R0?AUExplicitMutableCopy@@@8??0ExplicitMutableCopy@@QEAA@AEBU0@@Z4" = linkonce_odr unnamed_addr constant %eh.CatchableType {{.*}} @"??0ExplicitMutableCopy@@QEAA@AEBU0@@Z"

// 5. Explicit-copy-only class: fall back to the explicit copy constructor
//    (matching MSVC so std::current_exception() can clone caught-by-ref objects).
struct ExplicitCopyOnly {
  int x;
  ExplicitCopyOnly();
  explicit ExplicitCopyOnly(const ExplicitCopyOnly &);
};
void throw_explicit_copy_only() { throw ExplicitCopyOnly(); }
// CHECK-DAG: @"_CT??_R0?AUExplicitCopyOnly@@@8??0ExplicitCopyOnly@@QEAA@AEBU0@@Z4" = linkonce_odr unnamed_addr constant %eh.CatchableType {{.*}} @"??0ExplicitCopyOnly@@QEAA@AEBU0@@Z"

// 6. Deleted copy ctor + explicit template ctor: must NOT fall back to the
//    explicit template constructor (copyFunction must be null).
struct DeletedCopyWithExplicitTmpl {
  int x;
  DeletedCopyWithExplicitTmpl();
  DeletedCopyWithExplicitTmpl(const DeletedCopyWithExplicitTmpl &) = delete;
  template <class T> explicit DeletedCopyWithExplicitTmpl(T &&);
};
void throw_deleted_copy() { throw DeletedCopyWithExplicitTmpl(); }
// CHECK-DAG: @"_CT??_R0?AUDeletedCopyWithExplicitTmpl@@@84" = linkonce_odr unnamed_addr constant %eh.CatchableType { i32 0, i32 trunc (i64 sub nuw nsw (i64 ptrtoint (ptr @"??_R0?AUDeletedCopyWithExplicitTmpl@@@8" to i64), i64 ptrtoint (ptr @__ImageBase to i64)) to i32), i32 0, i32 -1, i32 0, i32 4, i32 0 }
// CHECK-NOT: ??$?0AEAUDeletedCopyWithExplicitTmpl@@@DeletedCopyWithExplicitTmpl@@
