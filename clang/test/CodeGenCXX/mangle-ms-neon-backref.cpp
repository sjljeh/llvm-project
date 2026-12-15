// RUN: %clang_cc1 -triple aarch64-pc-windows-msvc -target-feature +neon -fms-extensions -emit-llvm -o - %s | FileCheck %s --check-prefix=ARM64-ALIASED
// RUN: %clang_cc1 -triple aarch64-pc-windows-msvc -target-feature +neon -fms-extensions -fno-arm64-aliased-neon-types -emit-llvm -o - %s | FileCheck %s --check-prefix=ARM64-DISTINCT
// RUN: %clang_cc1 -triple aarch64-pc-windows-msvc -target-feature +neon -fms-extensions -fclang-abi-compat=23 -emit-llvm -o - %s | FileCheck %s --check-prefix=ARM64-ABI23
// RUN: %clang_cc1 -triple thumbv7-pc-windows-msvc -target-feature +neon -fms-extensions -emit-llvm -o - %s | FileCheck %s --check-prefix=ARM32

typedef __attribute__((neon_vector_type(8))) signed char int8x8_t;
typedef __attribute__((neon_vector_type(4))) unsigned short uint16x4_t;
typedef __attribute__((neon_vector_type(4))) float float32x4_t;
typedef __attribute__((neon_vector_type(4))) int int32x4_t;

// ARM64-ALIASED-DAG: define dso_local void @"?f_val64@@YAXT__n64@@0@Z"
// ARM64-DISTINCT-DAG: define dso_local void @"?f_val64@@YAXT__Int8x8_t@@T__Uint16x4_t@@@Z"
// ARM64-ABI23-DAG: define dso_local void @"?f_val64@@YAXT?$__vector@C$07@__clang@@T?$__vector@G$03@2@@Z"
// ARM32-DAG: define dso_local arm_aapcs_vfpcc void @"?f_val64@@YAXT__n64@@0@Z"
void f_val64(int8x8_t a, uint16x4_t b) {}

// ARM64-ALIASED-DAG: define dso_local void @"?f_ptr128@@YAXPEAT__n128@@0@Z"
// ARM64-DISTINCT-DAG: define dso_local void @"?f_ptr128@@YAXPEAT__Float32x4_t@@PEAT__Int32x4_t@@@Z"
// ARM32-DAG: define dso_local arm_aapcs_vfpcc void @"?f_ptr128@@YAXPAT__n128@@0@Z"
void f_ptr128(float32x4_t *a, int32x4_t *b) {}

// ARM64-ALIASED-DAG: define dso_local void @"?f_ref128@@YAXAEBT__n128@@0@Z"
// ARM64-DISTINCT-DAG: define dso_local void @"?f_ref128@@YAXAEBT__Float32x4_t@@AEBT__Int32x4_t@@@Z"
// ARM32-DAG: define dso_local arm_aapcs_vfpcc void @"?f_ref128@@YAXABT__n128@@0@Z"
void f_ref128(const float32x4_t &a, const int32x4_t &b) {}

struct S {
  int8x8_t x;
  uint16x4_t y;
};
template <typename T> struct Box {
  T v;
};

// ARM64-ALIASED-DAG: define dso_local void @"?br_fnptr@@YAXP6AXT__n64@@@Z1@Z"
// ARM32-DAG: define dso_local arm_aapcs_vfpcc void @"?br_fnptr@@YAXP6AXT__n64@@@Z1@Z"
void br_fnptr(void (*a)(int8x8_t), void (*b)(uint16x4_t)) {}

// ARM64-ALIASED-DAG: define dso_local void @"?br_fnptr2@@YAXP6A?AT__n64@@T__n128@@@Z1@Z"
// ARM32-DAG: define dso_local arm_aapcs_vfpcc void @"?br_fnptr2@@YAXP6A?AT__n64@@T__n128@@@Z1@Z"
void br_fnptr2(int8x8_t (*a)(float32x4_t), uint16x4_t (*b)(int32x4_t)) {}

// ARM64-ALIASED-DAG: define dso_local void @"?br_memptr@@YAXPEQS@@T__n64@@0@Z"
// ARM32-DAG: define dso_local arm_aapcs_vfpcc void @"?br_memptr@@YAXPQS@@T__n64@@0@Z"
void br_memptr(int8x8_t S::*a, uint16x4_t S::*b) {}

// ARM64-ALIASED-DAG: define dso_local void @"?br_tmpl@@YAXU?$Box@T__n64@@@@0@Z"
// ARM32-DAG: define dso_local arm_aapcs_vfpcc void @"?br_tmpl@@YAXU?$Box@T__n64@@@@0@Z"
void br_tmpl(Box<int8x8_t> a, Box<uint16x4_t> b) {}

// ARM64-ALIASED-DAG: define dso_local void @"?br_tmpl_ptr@@YAXPEAU?$Box@T__n64@@@@0@Z"
// ARM32-DAG: define dso_local arm_aapcs_vfpcc void @"?br_tmpl_ptr@@YAXPAU?$Box@T__n64@@@@0@Z"
void br_tmpl_ptr(Box<int8x8_t> *a, Box<uint16x4_t> *b) {}

template <typename T> struct Outer {
  struct Inner {};
  enum E { A };
  template <typename U> struct InnerT {};
};

// ARM64-ALIASED-DAG: define dso_local void @"?br_nested_struct@@YAXUInner@?$Outer@T__n128@@@@0@Z"
// ARM32-DAG: define dso_local arm_aapcs_vfpcc void @"?br_nested_struct@@YAXUInner@?$Outer@T__n128@@@@0@Z"
void br_nested_struct(Outer<float32x4_t>::Inner, Outer<int32x4_t>::Inner) {}

// ARM64-ALIASED-DAG: define dso_local void @"?br_nested_enum@@YAXW4E@?$Outer@T__n128@@@@0@Z"
// ARM32-DAG: define dso_local arm_aapcs_vfpcc void @"?br_nested_enum@@YAXW4E@?$Outer@T__n128@@@@0@Z"
void br_nested_enum(Outer<float32x4_t>::E, Outer<int32x4_t>::E) {}

// ARM64-ALIASED-DAG: define dso_local void @"?br_nested_tmpl@@YAXU?$InnerT@H@?$Outer@T__n128@@@@0@Z"
// ARM32-DAG: define dso_local arm_aapcs_vfpcc void @"?br_nested_tmpl@@YAXU?$InnerT@H@?$Outer@T__n128@@@@0@Z"
void br_nested_tmpl(Outer<float32x4_t>::InnerT<int>, Outer<int32x4_t>::InnerT<int>) {}

// ARM64-ALIASED-DAG: define dso_local void @"?br_nested_memptr@@YAXP8Inner@?$Outer@T__n128@@@@EAAXXZ0@Z"
// ARM32-DAG: define dso_local arm_aapcs_vfpcc void @"?br_nested_memptr@@YAXP8Inner@?$Outer@T__n128@@@@AAXXZ0@Z"
void br_nested_memptr(void (Outer<float32x4_t>::Inner::*)(),
                      void (Outer<int32x4_t>::Inner::*)()) {}

// ARM64-ALIASED-DAG: define dso_local void @"?br_nested_ptr@@YAXPEAUInner@?$Outer@T__n128@@@@0@Z"
// ARM32-DAG: define dso_local arm_aapcs_vfpcc void @"?br_nested_ptr@@YAXPAUInner@?$Outer@T__n128@@@@0@Z"
void br_nested_ptr(Outer<float32x4_t>::Inner *, Outer<int32x4_t>::Inner *) {}
