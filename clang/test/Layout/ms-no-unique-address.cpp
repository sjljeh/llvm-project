// RUN: %clang_cc1 -std=c++2a -fsyntax-only -triple x86_64-windows-msvc -fms-compatibility -fdump-record-layouts %s | FileCheck %s
// RUN: %clang_cc1 -std=c++2a -fsyntax-only -triple x86_64-uefi -fms-compatibility -fdump-record-layouts %s | FileCheck %s

namespace Empty {
  struct A {};
  struct A2 {};
  struct A3 { [[msvc::no_unique_address]] A a; };
  struct alignas(8) A4 {};

  struct B {
    [[msvc::no_unique_address]] A a;
    char b;
  };
  static_assert(sizeof(B) == 1);

  // CHECK:*** Dumping AST Record Layout
  // CHECK:          0 | struct Empty::B
  // CHECK-NEXT:     0 |   struct Empty::A a (empty)
  // CHECK-NEXT:     0 |   char b
  // CHECK-NEXT:       | [sizeof=1, align=1,
  // CHECK-NEXT:       |  nvsize=1, nvalign=1]

  struct C {
    [[msvc::no_unique_address]] A a;
    [[msvc::no_unique_address]] A2 a2;
    char c;
  };
  static_assert(sizeof(C) == 1);

  // CHECK:*** Dumping AST Record Layout
  // CHECK:          0 | struct Empty::C
  // CHECK-NEXT:     0 |   struct Empty::A a (empty)
  // CHECK-NEXT:     0 |   struct Empty::A2 a2 (empty)
  // CHECK-NEXT:     0 |   char c
  // CHECK-NEXT:       | [sizeof=1, align=1,
  // CHECK-NEXT:       |  nvsize=1, nvalign=1]

  struct D {
    [[msvc::no_unique_address]] A3 a;
    int i;
  };
  static_assert(sizeof(D) == 4);
  static_assert(__builtin_offsetof(D, i) == 0);

  // CHECK:*** Dumping AST Record Layout
  // CHECK:          0 | struct Empty::D
  // CHECK-NEXT:     0 |   struct Empty::A3 a (empty)
  // CHECK-NEXT:     0 |     struct Empty::A a (empty)
  // CHECK-NEXT:     0 |   int i
  // CHECK-NEXT:       | [sizeof=4, align=4,
  // CHECK-NEXT:       |  nvsize=4, nvalign=4]

  struct PlainField { A a; };
  struct TwoNUA {
    [[msvc::no_unique_address]] A a1;
    [[msvc::no_unique_address]] A2 a2;
  };
  struct TwoSameNUA {
    [[msvc::no_unique_address]] A a1;
    [[msvc::no_unique_address]] A a2;
  };

  struct WrapPlain {
    [[msvc::no_unique_address]] PlainField f;
    int i;
  };
  static_assert(sizeof(WrapPlain) == 8);
  static_assert(__builtin_offsetof(WrapPlain, i) == 4);

  // CHECK:*** Dumping AST Record Layout
  // CHECK:          0 | struct Empty::WrapPlain
  // CHECK-NEXT:     0 |   struct Empty::PlainField f
  // CHECK-NEXT:     0 |     struct Empty::A a (empty)
  // CHECK-NEXT:     4 |   int i
  // CHECK-NEXT:       | [sizeof=8, align=4,
  // CHECK-NEXT:       |  nvsize=8, nvalign=4]

  struct WrapTwoNUA {
    [[msvc::no_unique_address]] TwoNUA f;
    int i;
  };
  static_assert(sizeof(WrapTwoNUA) == 4);
  static_assert(__builtin_offsetof(WrapTwoNUA, i) == 0);

  // CHECK:*** Dumping AST Record Layout
  // CHECK:          0 | struct Empty::WrapTwoNUA
  // CHECK-NEXT:     0 |   struct Empty::TwoNUA f (empty)
  // CHECK-NEXT:     0 |     struct Empty::A a1 (empty)
  // CHECK-NEXT:     0 |     struct Empty::A2 a2 (empty)
  // CHECK-NEXT:     0 |   int i
  // CHECK-NEXT:       | [sizeof=4, align=4,
  // CHECK-NEXT:       |  nvsize=4, nvalign=4]

  struct WrapTwoSameNUA {
    [[msvc::no_unique_address]] TwoSameNUA f;
    int i;
  };
  static_assert(sizeof(WrapTwoSameNUA) == 8);
  static_assert(__builtin_offsetof(WrapTwoSameNUA, i) == 4);

  // CHECK:*** Dumping AST Record Layout
  // CHECK:          0 | struct Empty::WrapTwoSameNUA
  // CHECK-NEXT:     0 |   struct Empty::TwoSameNUA f (empty)
  // CHECK-NEXT:     0 |     struct Empty::A a1 (empty)
  // CHECK-NEXT:     1 |     struct Empty::A a2 (empty)
  // CHECK-NEXT:     4 |   int i
  // CHECK-NEXT:       | [sizeof=8, align=4,
  // CHECK-NEXT:       |  nvsize=8, nvalign=4]

  struct E {
    [[msvc::no_unique_address]] A a1;
    [[msvc::no_unique_address]] A a2;
    char e;
  };
  static_assert(sizeof(E) == 2);

  // CHECK:*** Dumping AST Record Layout
  // CHECK:          0 | struct Empty::E
  // CHECK-NEXT:     0 |   struct Empty::A a1 (empty)
  // CHECK-NEXT:     1 |   struct Empty::A a2 (empty)
  // CHECK-NEXT:     0 |   char e
  // CHECK-NEXT:       | [sizeof=2, align=1,
  // CHECK-NEXT:       |  nvsize=2, nvalign=1]

  struct F {
    ~F();
    [[msvc::no_unique_address]] A a1;
    [[msvc::no_unique_address]] A a2;
    char f;
  };
  static_assert(sizeof(F) == 2);

  // CHECK:*** Dumping AST Record Layout
  // CHECK:          0 | struct Empty::F
  // CHECK-NEXT:     0 |   struct Empty::A a1 (empty)
  // CHECK-NEXT:     1 |   struct Empty::A a2 (empty)
  // CHECK-NEXT:     0 |   char f
  // CHECK-NEXT:       | [sizeof=2, align=1,
  // CHECK-NEXT:       |  nvsize=2, nvalign=1]

  struct G { [[msvc::no_unique_address]] A a; ~G(); };
  static_assert(sizeof(G) == 1);

  // CHECK:*** Dumping AST Record Layout
  // CHECK:          0 | struct Empty::G
  // CHECK-NEXT:     0 |   struct Empty::A a (empty)
  // CHECK-NEXT:       | [sizeof=1, align=1,
  // CHECK-NEXT:       |  nvsize=1, nvalign=1]

  struct H {
    [[msvc::no_unique_address]] A a;
    [[msvc::no_unique_address]] A b;
    ~H();
  };
  static_assert(sizeof(H) == 2);

  // CHECK:*** Dumping AST Record Layout
  // CHECK:          0 | struct Empty::H
  // CHECK-NEXT:     0 |   struct Empty::A a (empty)
  // CHECK-NEXT:     1 |   struct Empty::A b (empty)
  // CHECK-NEXT:       | [sizeof=2, align=1,
  // CHECK-NEXT:       |  nvsize=2, nvalign=1]

  struct I {
    [[msvc::no_unique_address]] A4 a;
    [[msvc::no_unique_address]] A4 b;
  };
  static_assert(sizeof(I) == 16);

  // CHECK:*** Dumping AST Record Layout
  // CHECK:          0 | struct Empty::I
  // CHECK-NEXT:     0 |   struct Empty::A4 a (empty)
  // CHECK-NEXT:     8 |   struct Empty::A4 b (empty)
  // CHECK-NEXT:       | [sizeof=16, align=8,
  // CHECK-NEXT:       |  nvsize=16, nvalign=8]

  struct J {
    [[msvc::no_unique_address]] A4 a;
    A4 b;
  };
  static_assert(sizeof(J) == 16);

  // MSVC puts a and b at the same offset.
  // CHECK:*** Dumping AST Record Layout
  // CHECK:          0 | struct Empty::J
  // CHECK-NEXT:     0 |   struct Empty::A4 a (empty)
  // CHECK-NEXT:     8 |   struct Empty::A4 b (empty)
  // CHECK-NEXT:       | [sizeof=16, align=8,
  // CHECK-NEXT:       |  nvsize=16, nvalign=8]

  struct K {
    [[msvc::no_unique_address]] A4 a;
    [[msvc::no_unique_address]] char c;
    [[msvc::no_unique_address]] A4 b;
  };
  static_assert(sizeof(K) == 16);

  // CHECK:*** Dumping AST Record Layout
  // CHECK:          0 | struct Empty::K
  // CHECK-NEXT:     0 |   struct Empty::A4 a (empty)
  // CHECK-NEXT:     0 |   char c
  // CHECK-NEXT:     8 |   struct Empty::A4 b (empty)
  // CHECK-NEXT:       | [sizeof=16, align=8,
  // CHECK-NEXT:       |  nvsize=16, nvalign=8]

  struct OversizedEmpty : A {
    ~OversizedEmpty();
    [[msvc::no_unique_address]] A a;
  };
  static_assert(sizeof(OversizedEmpty) == 2);

  // CHECK:*** Dumping AST Record Layout
  // CHECK:          0 | struct Empty::OversizedEmpty
  // CHECK-NEXT:     0 |   struct Empty::A (base) (empty)
  // CHECK-NEXT:     1 |   struct Empty::A a (empty)
  // CHECK-NEXT:       | [sizeof=2, align=1,
  // CHECK-NEXT:       |  nvsize=2, nvalign=1]

  struct HasOversizedEmpty {
    [[msvc::no_unique_address]] OversizedEmpty m;
  };
  static_assert(sizeof(HasOversizedEmpty) == 2);

  // CHECK:*** Dumping AST Record Layout
  // CHECK:          0 | struct Empty::HasOversizedEmpty
  // CHECK-NEXT:     0 |   struct Empty::OversizedEmpty m (empty)
  // CHECK-NEXT:     0 |     struct Empty::A (base) (empty)
  // CHECK-NEXT:     1 |     struct Empty::A a (empty)
  // CHECK-NEXT:       | [sizeof=2, align=1,
  // CHECK-NEXT:       |  nvsize=2, nvalign=1]

  struct InheritAfterInt : A {
    int x;
    [[msvc::no_unique_address]] A a;
  };
  static_assert(sizeof(InheritAfterInt) == 8);
  static_assert(__builtin_offsetof(InheritAfterInt, x) == 0);
  static_assert(__builtin_offsetof(InheritAfterInt, a) == 4);

  // CHECK:*** Dumping AST Record Layout
  // CHECK:          0 | struct Empty::InheritAfterInt
  // CHECK-NEXT:     0 |   struct Empty::A (base) (empty)
  // CHECK-NEXT:     0 |   int x
  // CHECK-NEXT:     4 |   struct Empty::A a (empty)
  // CHECK-NEXT:       | [sizeof=8, align=4,
  // CHECK-NEXT:       |  nvsize=8, nvalign=4]

  struct BInt {
    int b;
  };
  struct NonEmptyAndEmptyBases : BInt, A {
    [[msvc::no_unique_address]] A a;
    int x;
  };
  static_assert(sizeof(NonEmptyAndEmptyBases) == 8);
  static_assert(__builtin_offsetof(NonEmptyAndEmptyBases, a) == 4);
  static_assert(__builtin_offsetof(NonEmptyAndEmptyBases, x) == 4);

  // CHECK:*** Dumping AST Record Layout
  // CHECK:          0 | struct Empty::NonEmptyAndEmptyBases
  // CHECK-NEXT:     0 |   struct Empty::BInt (base)
  // CHECK-NEXT:     0 |     int b
  // CHECK-NEXT:     4 |   struct Empty::A (base) (empty)
  // CHECK-NEXT:     4 |   struct Empty::A a (empty)
  // CHECK-NEXT:     4 |   int x
  // CHECK-NEXT:       | [sizeof=8, align=4,
  // CHECK-NEXT:       |  nvsize=8, nvalign=4]

  struct MultiEmptyBases : A, A2 {
    [[msvc::no_unique_address]] A a;
    [[msvc::no_unique_address]] A2 b;
    int x;
  };
  static_assert(sizeof(MultiEmptyBases) == 8);
  static_assert(__builtin_offsetof(MultiEmptyBases, a) == 1);
  static_assert(__builtin_offsetof(MultiEmptyBases, b) == 2);
  static_assert(__builtin_offsetof(MultiEmptyBases, x) == 4);

  // CHECK:*** Dumping AST Record Layout
  // CHECK:          0 | struct Empty::MultiEmptyBases
  // CHECK-NEXT:     0 |   struct Empty::A (base) (empty)
  // CHECK-NEXT:     1 |   struct Empty::A2 (base) (empty)
  // CHECK-NEXT:     1 |   struct Empty::A a (empty)
  // CHECK-NEXT:     2 |   struct Empty::A2 b (empty)
  // CHECK-NEXT:     4 |   int x
  // CHECK-NEXT:       | [sizeof=8, align=4,
  // CHECK-NEXT:       |  nvsize=8, nvalign=4]

  struct OverAlignedLead {
    [[msvc::no_unique_address]] A4 e;
    char d;
  };
  static_assert(sizeof(OverAlignedLead) == 8);
  static_assert(alignof(OverAlignedLead) == 8);
  static_assert(__builtin_offsetof(OverAlignedLead, e) == 0);
  static_assert(__builtin_offsetof(OverAlignedLead, d) == 0);

  // CHECK:*** Dumping AST Record Layout
  // CHECK:          0 | struct Empty::OverAlignedLead
  // CHECK-NEXT:     0 |   struct Empty::A4 e (empty)
  // CHECK-NEXT:     0 |   char d
  // CHECK-NEXT:       | [sizeof=8, align=8,
  // CHECK-NEXT:       |  nvsize=8, nvalign=8]

  struct WAlign8 {
    [[msvc::no_unique_address]] A4 e;
  };
  struct OverAlignedWrapperMiddle {
    int x;
    [[msvc::no_unique_address]] WAlign8 a;
    int y;
  };
  static_assert(sizeof(OverAlignedWrapperMiddle) == 24);
  static_assert(alignof(OverAlignedWrapperMiddle) == 8);
  static_assert(__builtin_offsetof(OverAlignedWrapperMiddle, x) == 0);
  static_assert(__builtin_offsetof(OverAlignedWrapperMiddle, a) == 8);
  static_assert(__builtin_offsetof(OverAlignedWrapperMiddle, y) == 16);

  // CHECK:*** Dumping AST Record Layout
  // CHECK:          0 | struct Empty::OverAlignedWrapperMiddle
  // CHECK-NEXT:     0 |   int x
  // CHECK-NEXT:     8 |   struct Empty::WAlign8 a (empty)
  // CHECK-NEXT:     8 |     struct Empty::A4 e (empty)
  // CHECK-NEXT:    16 |   int y
  // CHECK-NEXT:       | [sizeof=24, align=8,
  // CHECK-NEXT:       |  nvsize=24, nvalign=8]

  struct OverAlignedWrapperLead {
    [[msvc::no_unique_address]] WAlign8 a;
    int x;
  };
  static_assert(sizeof(OverAlignedWrapperLead) == 16);
  static_assert(alignof(OverAlignedWrapperLead) == 8);
  static_assert(__builtin_offsetof(OverAlignedWrapperLead, a) == 0);
  static_assert(__builtin_offsetof(OverAlignedWrapperLead, x) == 8);

  // CHECK:*** Dumping AST Record Layout
  // CHECK:          0 | struct Empty::OverAlignedWrapperLead
  // CHECK-NEXT:     0 |   struct Empty::WAlign8 a (empty)
  // CHECK-NEXT:     0 |     struct Empty::A4 e (empty)
  // CHECK-NEXT:     8 |   int x
  // CHECK-NEXT:       | [sizeof=16, align=8,
  // CHECK-NEXT:       |  nvsize=16, nvalign=8]

  struct EmptyWithNonzeroDSize {
    [[msvc::no_unique_address]] A a;
    int x;
    [[msvc::no_unique_address]] A b;
    int y;
    [[msvc::no_unique_address]] A c;
  };
  static_assert(sizeof(EmptyWithNonzeroDSize) == 12);

  // CHECK:*** Dumping AST Record Layout
  // CHECK:          0 | struct Empty::EmptyWithNonzeroDSize
  // CHECK-NEXT:     0 |   struct Empty::A a (empty)
  // CHECK-NEXT:     0 |   int x
  // CHECK-NEXT:     4 |   struct Empty::A b (empty)
  // CHECK-NEXT:     4 |   int y
  // CHECK-NEXT:     8 |   struct Empty::A c (empty)
  // CHECK-NEXT:       | [sizeof=12, align=4,
  // CHECK-NEXT:       |  nvsize=12, nvalign=4]

  struct EmptyWithNonzeroDSizeNonPOD {
    ~EmptyWithNonzeroDSizeNonPOD();
    [[msvc::no_unique_address]] A a;
    int x;
    [[msvc::no_unique_address]] A b;
    int y;
    [[msvc::no_unique_address]] A c;
  };
  static_assert(sizeof(EmptyWithNonzeroDSizeNonPOD) == 12);

  // CHECK:*** Dumping AST Record Layout
  // CHECK:          0 | struct Empty::EmptyWithNonzeroDSizeNonPOD
  // CHECK-NEXT:     0 |   struct Empty::A a (empty)
  // CHECK-NEXT:     0 |   int x
  // CHECK-NEXT:     4 |   struct Empty::A b (empty)
  // CHECK-NEXT:     4 |   int y
  // CHECK-NEXT:     8 |   struct Empty::A c (empty)
  // CHECK-NEXT:       | [sizeof=12, align=4,
  // CHECK-NEXT:       |  nvsize=12, nvalign=4]
}

namespace POD {
  struct A { int n; char c[3]; };
  struct B { [[msvc::no_unique_address]] A a; char d; };
  static_assert(sizeof(B) == 12);

  // CHECK:*** Dumping AST Record Layout
  // CHECK:          0 | struct POD::B
  // CHECK-NEXT:     0 |   struct POD::A a
  // CHECK-NEXT:     0 |     int n
  // CHECK-NEXT:     4 |     char[3] c
  // CHECK-NEXT:     8 |   char d
  // CHECK-NEXT:       | [sizeof=12,  align=4,
  // CHECK-NEXT:       |  nvsize=12, nvalign=4]
}

namespace NonPOD {
  struct A { int n; char c[3]; ~A(); };
  struct B { [[msvc::no_unique_address]] A a; char d; };
  static_assert(sizeof(B) == 12);

  // CHECK:*** Dumping AST Record Layout
  // CHECK:          0 | struct NonPOD::B
  // CHECK-NEXT:     0 |   struct NonPOD::A a
  // CHECK-NEXT:     0 |     int n
  // CHECK-NEXT:     4 |     char[3] c
  // CHECK-NEXT:     8 |   char d
  // CHECK-NEXT:       | [sizeof=12, align=4,
  // CHECK-NEXT:       |  nvsize=12, nvalign=4]
}

namespace VBases {
  // The nvsize of an object includes the complete size of its empty subobjects
  // (although it's unclear why). Ensure this corner case is handled properly.
  struct Empty {};
  struct alignas(8) A {}; // dsize 0, nvsize 0, size 8
  struct B : A { char c; }; // dsize 1, nvsize 8, size 8
  static_assert(sizeof(B) == 8);

  // CHECK:*** Dumping AST Record Layout
  // CHECK:          0 | struct VBases::B
  // CHECK-NEXT:     0 |   struct VBases::A (base) (empty)
  // CHECK-NEXT:     0 |   char c
  // CHECK-NEXT:       | [sizeof=8, align=8,
  // CHECK-NEXT:       |  nvsize=8, nvalign=8]

  struct V { int n; };

  struct C : B, virtual V {};
  static_assert(sizeof(C) == 24);

  // CHECK:*** Dumping AST Record Layout
  // CHECK:          0 | struct VBases::C
  // CHECK-NEXT:     0 |   struct VBases::B (base)
  // CHECK-NEXT:     0 |     struct VBases::A (base) (empty)
  // CHECK-NEXT:     0 |     char c
  // CHECK-NEXT:     8 |   (C vbtable pointer)
  // CHECK-NEXT:    16 |   struct VBases::V (virtual base)
  // CHECK-NEXT:    16 |     int n
  // CHECK-NEXT:       | [sizeof=24, align=8,
  // CHECK-NEXT:       |  nvsize=16, nvalign=8]

  struct D : virtual Empty {
    [[msvc::no_unique_address]] Empty a;
  };
  static_assert(sizeof(D) == 16);

  // CHECK:*** Dumping AST Record Layout
  // CHECK:          0 | struct VBases::D
  // CHECK-NEXT:     0 |   (D vbtable pointer)
  // CHECK-NEXT:     8 |   struct VBases::Empty a
  // CHECK-NEXT:    16 |   struct VBases::Empty (virtual base) (empty)
  // CHECK-NEXT:       | [sizeof=16, align=8,
  // CHECK-NEXT:       |  nvsize=16, nvalign=8]

  struct E : virtual V {
    [[msvc::no_unique_address]] B b;
  };
  static_assert(sizeof(E) == 24);

  // CHECK:*** Dumping AST Record Layout
  // CHECK:          0 | struct VBases::E
  // CHECK-NEXT:     0 |   (E vbtable pointer)
  // CHECK-NEXT:     8 |   struct VBases::B b
  // CHECK-NEXT:     8 |     struct VBases::A (base) (empty)
  // CHECK-NEXT:     8 |     char c
  // CHECK-NEXT:    16 |   struct VBases::V (virtual base)
  // CHECK-NEXT:    16 |     int n
  // CHECK-NEXT:       | [sizeof=24, align=8,
  // CHECK-NEXT:       |  nvsize=16, nvalign=8]

  struct X : virtual A { [[msvc::no_unique_address]] A a; };
  struct F : virtual A {
    [[msvc::no_unique_address]] A a;
    [[msvc::no_unique_address]] X x;
  };
  static_assert(sizeof(F) == 24);

  // MSVC places x after a and the total size is 48.
  // CHECK:*** Dumping AST Record Layout
  // CHECK:          0 | struct VBases::F
  // CHECK-NEXT:     0 |   (F vbtable pointer)
  // CHECK-NEXT:     8 |   struct VBases::A a (empty)
  // CHECK-NEXT:     8 |   struct VBases::X x
  // CHECK-NEXT:     8 |     (X vbtable pointer)
  // CHECK-NEXT:    16 |     struct VBases::A a (empty)
  // CHECK-NEXT:    24 |     struct VBases::A (virtual base) (empty)
  // CHECK-NEXT:    24 |   struct VBases::A (virtual base) (empty)
  // CHECK-NEXT:       | [sizeof=24, align=8,
  // CHECK-NEXT:       |  nvsize=24, nvalign=8]

  struct G : virtual Empty {
    int i;
    [[msvc::no_unique_address]] A a;
  };
  static_assert(sizeof(G) == 16);

  // MSVC places a at offset 12.
  // CHECK:*** Dumping AST Record Layout
  // CHECK:         0 | struct VBases::G
  // CHECK-NEXT:    0 |   (G vbtable pointer)
  // CHECK-NEXT:    8 |   int i
  // CHECK-NEXT:    8 |   struct VBases::A a (empty)
  // CHECK-NEXT:   16 | struct VBases::Empty (virtual base) (empty)
  // CHECK-NEXT:      | [sizeof=16, align=8,
  // CHECK-NEXT:      |  nvsize=16, nvalign=8]
}

namespace ZeroSize {
  struct empty {};

  union empty_union {};

  struct empty_union_container {
    [[msvc::no_unique_address]] empty_union x;
  };

  union union_of_empty {
    [[msvc::no_unique_address]] empty x;
  };

  struct struct_of_empty {
    [[msvc::no_unique_address]] empty x;
  };

  struct union_of_empty_container {
    [[msvc::no_unique_address]] union_of_empty x;
  };
  static_assert(sizeof(union_of_empty_container) == 1);
  static_assert(__is_empty(union_of_empty_container));
  // CHECK:*** Dumping AST Record Layout
  // CHECK:         0 | struct ZeroSize::union_of_empty_container (empty)
  // CHECK:         0 |   union ZeroSize::union_of_empty x (empty)
  // CHECK:         0 |     struct ZeroSize::empty x (empty)
  // CHECK:           | [sizeof=1, align=1,
  // CHECK:           |  nvsize=1, nvalign=1] 

  struct struct_of_empty_container {
    [[msvc::no_unique_address]] struct_of_empty x;
  }; 
  static_assert(sizeof(struct_of_empty_container) == 1);
  static_assert(__is_empty(struct_of_empty_container));
  // CHECK:*** Dumping AST Record Layout
  // CHECK:         0 | struct ZeroSize::struct_of_empty_container (empty)
  // CHECK:         0 |   struct ZeroSize::struct_of_empty x (empty)
  // CHECK:         0 |     struct ZeroSize::empty x (empty)
  // CHECK:           | [sizeof=1, align=1,
  // CHECK:           |  nvsize=1, nvalign=1] 

  struct struct_of_empty_container_int {
    [[msvc::no_unique_address]] struct_of_empty_container w;
    int x;
  };
  static_assert(sizeof(struct_of_empty_container_int) == 4);
  // CHECK:*** Dumping AST Record Layout
  // CHECK:         0 | struct ZeroSize::struct_of_empty_container_int
  // CHECK:         0 |   struct ZeroSize::struct_of_empty_container w (empty)
  // CHECK:         0 |     struct ZeroSize::struct_of_empty x (empty)
  // CHECK:         0 |       struct ZeroSize::empty x (empty)
  // CHECK:         0 |   int x
  // CHECK:           | [sizeof=4, align=4,
  // CHECK:           |  nvsize=4, nvalign=4]

}

namespace ConsecutiveEmpty {
  struct EmptyTag {};

  struct SimpleTwoEmpty {
    int x;
    [[msvc::no_unique_address]] EmptyTag e1;
    [[msvc::no_unique_address]] EmptyTag e2;
    int y;
  };
  static_assert(sizeof(SimpleTwoEmpty) == 8);
  static_assert(__builtin_offsetof(SimpleTwoEmpty, x) == 0);
  static_assert(__builtin_offsetof(SimpleTwoEmpty, e1) == 0);
  static_assert(__builtin_offsetof(SimpleTwoEmpty, e2) == 4);
  static_assert(__builtin_offsetof(SimpleTwoEmpty, y) == 4);

  // CHECK:*** Dumping AST Record Layout
  // CHECK:         0 | struct ConsecutiveEmpty::SimpleTwoEmpty
  // CHECK-NEXT:    0 |   int x
  // CHECK-NEXT:    0 |   struct ConsecutiveEmpty::EmptyTag e1 (empty)
  // CHECK-NEXT:    4 |   struct ConsecutiveEmpty::EmptyTag e2 (empty)
  // CHECK-NEXT:    4 |   int y
  // CHECK-NEXT:      | [sizeof=8, align=4,
  // CHECK-NEXT:      |  nvsize=8, nvalign=4]

  struct RichStruct {
    unsigned int a : 5;
    unsigned int b : 11;
    unsigned int : 0;
    unsigned int c : 7;
    union {
      int i;
      float f;
      struct { unsigned short lo, hi; };
    };
    struct Nested { int x; double y; } nested;
    [[msvc::no_unique_address]] EmptyTag tag1;
    [[msvc::no_unique_address]] EmptyTag tag2;
    int tail;
  };
  static_assert(sizeof(RichStruct) == 40);
  static_assert(__builtin_offsetof(RichStruct, nested) == 16);
  static_assert(__builtin_offsetof(RichStruct, tag1) == 8);
  static_assert(__builtin_offsetof(RichStruct, tag2) == 32);
  static_assert(__builtin_offsetof(RichStruct, tail) == 36);

  // CHECK:*** Dumping AST Record Layout
  // CHECK:         0 | struct ConsecutiveEmpty::RichStruct
  // CHECK:        16 |   struct ConsecutiveEmpty::RichStruct::Nested nested
  // CHECK:         8 |   struct ConsecutiveEmpty::EmptyTag tag1 (empty)
  // CHECK-NEXT:   32 |   struct ConsecutiveEmpty::EmptyTag tag2 (empty)
  // CHECK-NEXT:   36 |   int tail
  // CHECK-NEXT:      | [sizeof=40, align=8,
  // CHECK-NEXT:      |  nvsize=40, nvalign=8]

  struct NonConsecutiveSame {
    [[msvc::no_unique_address]] EmptyTag a;
    int x;
    [[msvc::no_unique_address]] EmptyTag b;
    [[msvc::no_unique_address]] EmptyTag c;
    int y;
  };
  static_assert(sizeof(NonConsecutiveSame) == 8);
  static_assert(__builtin_offsetof(NonConsecutiveSame, a) == 0);
  static_assert(__builtin_offsetof(NonConsecutiveSame, x) == 0);
  static_assert(__builtin_offsetof(NonConsecutiveSame, b) == 4);
  static_assert(__builtin_offsetof(NonConsecutiveSame, c) == 5);
  static_assert(__builtin_offsetof(NonConsecutiveSame, y) == 4);

  // CHECK:*** Dumping AST Record Layout
  // CHECK:         0 | struct ConsecutiveEmpty::NonConsecutiveSame
  // CHECK-NEXT:    0 |   struct ConsecutiveEmpty::EmptyTag a (empty)
  // CHECK-NEXT:    0 |   int x
  // CHECK-NEXT:    4 |   struct ConsecutiveEmpty::EmptyTag b (empty)
  // CHECK-NEXT:    5 |   struct ConsecutiveEmpty::EmptyTag c (empty)
  // CHECK-NEXT:    4 |   int y
  // CHECK-NEXT:      | [sizeof=8, align=4,
  // CHECK-NEXT:      |  nvsize=8, nvalign=4]

  struct BitfieldLeadEmpty {
    int bf : 3;
    [[msvc::no_unique_address]] EmptyTag a;
    int x;
  };
  static_assert(sizeof(BitfieldLeadEmpty) == 12);
  static_assert(__builtin_offsetof(BitfieldLeadEmpty, a) == 4);
  static_assert(__builtin_offsetof(BitfieldLeadEmpty, x) == 8);

  // CHECK:*** Dumping AST Record Layout
  // CHECK:         0 | struct ConsecutiveEmpty::BitfieldLeadEmpty
  // CHECK-NEXT:  0:0-2 |   int bf
  // CHECK-NEXT:    4 |   struct ConsecutiveEmpty::EmptyTag a (empty)
  // CHECK-NEXT:    8 |   int x
  // CHECK-NEXT:      | [sizeof=12, align=4,
  // CHECK-NEXT:      |  nvsize=12, nvalign=4]

  struct BitfieldLeadTwoEmpty {
    int bf : 3;
    [[msvc::no_unique_address]] EmptyTag a;
    [[msvc::no_unique_address]] EmptyTag b;
    int x;
  };
  static_assert(sizeof(BitfieldLeadTwoEmpty) == 12);
  static_assert(__builtin_offsetof(BitfieldLeadTwoEmpty, a) == 4);
  static_assert(__builtin_offsetof(BitfieldLeadTwoEmpty, b) == 5);
  static_assert(__builtin_offsetof(BitfieldLeadTwoEmpty, x) == 8);

  // CHECK:*** Dumping AST Record Layout
  // CHECK:         0 | struct ConsecutiveEmpty::BitfieldLeadTwoEmpty
  // CHECK-NEXT:  0:0-2 |   int bf
  // CHECK-NEXT:    4 |   struct ConsecutiveEmpty::EmptyTag a (empty)
  // CHECK-NEXT:    5 |   struct ConsecutiveEmpty::EmptyTag b (empty)
  // CHECK-NEXT:    8 |   int x
  // CHECK-NEXT:      | [sizeof=12, align=4,
  // CHECK-NEXT:      |  nvsize=12, nvalign=4]

  struct EmptyWrap {
    [[msvc::no_unique_address]] EmptyTag e;
  };
  struct BitfieldLeadWrap {
    int bf : 3;
    [[msvc::no_unique_address]] EmptyWrap a;
    int x;
  };
  static_assert(sizeof(BitfieldLeadWrap) == 12);
  static_assert(__builtin_offsetof(BitfieldLeadWrap, a) == 4);
  static_assert(__builtin_offsetof(BitfieldLeadWrap, x) == 8);

  // CHECK:*** Dumping AST Record Layout
  // CHECK:         0 | struct ConsecutiveEmpty::BitfieldLeadWrap
  // CHECK-NEXT:  0:0-2 |   int bf
  // CHECK-NEXT:    4 |   struct ConsecutiveEmpty::EmptyWrap a (empty)
  // CHECK-NEXT:    4 |     struct ConsecutiveEmpty::EmptyTag e (empty)
  // CHECK-NEXT:    8 |   int x
  // CHECK-NEXT:      | [sizeof=12, align=4,
  // CHECK-NEXT:      |  nvsize=12, nvalign=4]

  struct ZeroWidthBitfieldLead {
    int : 0;
    [[msvc::no_unique_address]] EmptyTag e;
    int b;
  };
  static_assert(sizeof(ZeroWidthBitfieldLead) == 8);
  static_assert(__builtin_offsetof(ZeroWidthBitfieldLead, e) == 0);
  static_assert(__builtin_offsetof(ZeroWidthBitfieldLead, b) == 4);

  struct EmptyTag2 {};
  struct AlternatingEmpty {
    [[msvc::no_unique_address]] EmptyTag a;
    [[msvc::no_unique_address]] EmptyTag2 b;
    [[msvc::no_unique_address]] EmptyTag c;
    [[msvc::no_unique_address]] EmptyTag2 d;
    int x;
  };
  static_assert(sizeof(AlternatingEmpty) == 4);
  static_assert(__builtin_offsetof(AlternatingEmpty, a) == 0);
  static_assert(__builtin_offsetof(AlternatingEmpty, b) == 0);
  static_assert(__builtin_offsetof(AlternatingEmpty, c) == 1);
  static_assert(__builtin_offsetof(AlternatingEmpty, d) == 2);
  static_assert(__builtin_offsetof(AlternatingEmpty, x) == 0);

  struct BaseChar {
    char c;
  };
  struct BaseCharIntEmpty : BaseChar {
    int y;
    [[msvc::no_unique_address]] EmptyTag e;
  };
  static_assert(sizeof(BaseCharIntEmpty) == 8);
  static_assert(__builtin_offsetof(BaseCharIntEmpty, y) == 4);
  static_assert(__builtin_offsetof(BaseCharIntEmpty, e) == 4);
}
