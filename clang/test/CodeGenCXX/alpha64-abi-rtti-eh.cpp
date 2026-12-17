// REQUIRES: alpha-registered-target

// RUN: %clang_cc1 -triple alpha64-pc-windows-msvc -fexceptions -fcxx-exceptions \
// RUN:   -emit-llvm -o - %s | FileCheck %s --check-prefix=WIN-IR
// RUN: %clang_cc1 -triple alpha64-pc-windows-msvc -fexceptions -fcxx-exceptions \
// RUN:   -O2 -S -o - %s | FileCheck %s --check-prefix=WIN-ASM
// RUN: %clang_cc1 -triple alpha64-pc-windows-msvc -fexceptions -fcxx-exceptions \
// RUN:   -O2 -emit-obj -o %t.win.obj %s
// RUN: llvm-readobj --relocations %t.win.obj | FileCheck %s --check-prefix=WIN-OBJ
// RUN: %clang_cc1 -triple alpha-unknown-linux-gnu -emit-llvm -o - %s \
// RUN:   | FileCheck %s --check-prefixes=ELF-IR,LINUX-IR
// RUN: %clang_cc1 -triple alpha-unknown-openbsd -emit-llvm -o - %s \
// RUN:   | FileCheck %s --check-prefixes=ELF-IR,OPENBSD-IR

#if defined(_WIN64)
static_assert(sizeof(void *) == 8, "AXP64 pointer size");
static_assert(sizeof(long double) == 8, "Windows long double is 64-bit");
#if !defined(_ALPHA_) || !defined(_AXP64_) || !defined(_M_ALPHA) || \
    !defined(_M_ALPHA64) || !defined(_M_AXP64)
#error "Missing AXP64 predefined macros"
#endif
#elif defined(__OpenBSD__)
static_assert(sizeof(long double) == 8, "OpenBSD Alpha long double is 64-bit");
#ifdef __LONG_DOUBLE_128__
#error "OpenBSD Alpha must not define __LONG_DOUBLE_128__"
#endif
#if !defined(_IEEE_FP) || !defined(__alpha_ev4__)
#error "Missing OpenBSD Alpha macros"
#endif
#elif defined(__linux__)
static_assert(sizeof(long double) == 16, "Linux Alpha long double is 128-bit");
#if !defined(__LONG_DOUBLE_128__) || !defined(_LONGLONG) || \
    !defined(_IEEE_FP) || !defined(__alpha_ev4__)
#error "Missing Linux Alpha macros"
#endif
#endif

// Packed ThrowInfo (28B): <{ i32, ptr, ptr, ptr }>
// WIN-IR-DAG: %eh.ThrowInfo = type <{ i32, ptr, ptr, ptr }>
// Packed CatchableType (36B): <{ i32, ptr, i32, i32, i32, i32, ptr }>
// WIN-IR-DAG: %eh.CatchableType = type <{ i32, ptr, i32, i32, i32, i32, ptr }>
// Packed CatchableTypeArray: <{ i32, [{{[0-9]+}} x ptr] }>
// WIN-IR-DAG: %eh.CatchableTypeArray.{{[0-9]+}} = type <{ i32, [{{[0-9]+}} x ptr] }>
// Unpacked CompleteObjectLocator (32B, no pSelf): { i32, i32, i32, ptr, ptr }
// WIN-IR-DAG: %rtti.CompleteObjectLocator = type { i32, i32, i32, ptr, ptr }
// WIN-IR-DAG: @"??_R4Derived@@6B@" = linkonce_odr constant %rtti.CompleteObjectLocator { i32 0, i32 0, i32 0, ptr @"??_R0?AUDerived@@@8", ptr @"??_R3Derived@@8" }
// WIN-IR-DAG: @"_TI2?AUDerived@@" = linkonce_odr unnamed_addr constant %eh.ThrowInfo

struct Float1 { float f; };
struct Double1 { double d; };
struct Small8 { int a; int b; };
struct Big16 { long long a; long long b; };

extern "C" {

// Windows AXP64 returns 1-float / 1-double POD structs in $f0, other <=8B POD
// structs in $0, and >8B structs via sret. Alpha ELF returns ALL structs via
// sret (only _Complex returns directly).

// WIN-IR-LABEL: define dso_local float @ret_float1(float noundef %x)
// WIN-ASM-LABEL: ret_float1:
// WIN-ASM:       cpys $f16,$f16,$f0
// WIN-ASM:       ret
// ELF-IR-LABEL: define dso_local void @ret_float1(ptr {{.*}}sret(%struct.Float1) align 4 %agg.result, float noundef %x)
Float1 ret_float1(float x) {
  Float1 r = { x };
  return r;
}

// WIN-IR-LABEL: define dso_local double @ret_double1(double noundef %x)
// WIN-ASM-LABEL: ret_double1:
// WIN-ASM:       cpys $f16,$f16,$f0
// WIN-ASM:       ret
// ELF-IR-LABEL: define dso_local void @ret_double1(ptr {{.*}}sret(%struct.Double1) align 8 %agg.result, double noundef %x)
Double1 ret_double1(double x) {
  Double1 r = { x };
  return r;
}

// WIN-IR-LABEL: define dso_local i64 @ret_small8(i32 noundef signext %a, i32 noundef signext %b)
// ELF-IR-LABEL: define dso_local void @ret_small8(ptr {{.*}}sret(%struct.Small8) align 4 %agg.result, i32 noundef signext %a, i32 noundef signext %b)
Small8 ret_small8(int a, int b) {
  Small8 r = { a, b };
  return r;
}

// WIN-IR-LABEL: define dso_local void @ret_big16(ptr {{.*}}sret(%struct.Big16) align 8 %agg.result, i64 noundef %a, i64 noundef %b)
// ELF-IR-LABEL: define dso_local void @ret_big16(ptr {{.*}}sret(%struct.Big16) align 8 %agg.result, i64 noundef %a, i64 noundef %b)
Big16 ret_big16(long long a, long long b) {
  Big16 r = { a, b };
  return r;
}

// WIN-IR-LABEL: define dso_local { double, double } @ret_complex(double noundef %a, double noundef %b)
// ELF-IR-LABEL: define dso_local { double, double } @ret_complex(double noundef %a, double noundef %b)
_Complex double ret_complex(double a, double b) {
  return __builtin_complex(a, b);
}

// LINUX-IR-LABEL: define dso_local fp128 @ret_ldbl(fp128 noundef %x)
// OPENBSD-IR-LABEL: define dso_local double @ret_ldbl(double noundef %x)
// WIN-IR-LABEL: define dso_local double @ret_ldbl(double noundef %x)
long double ret_ldbl(long double x) {
  return x;
}

// va_arg(ap, float) loads a double from the FP save area and fptruncs when
// offset < 48, and loads a float from the stack spill area when offset >= 48.
// WIN-IR-LABEL: define dso_local float @va_read_float(i32 noundef signext %n, ...)
// WIN-IR:       %va.in_fp_regs = icmp ult i32 %va.offset, 48
// WIN-IR:       br i1 %va.in_fp_regs, label %vaarg.fp_reg, label %vaarg.stack
// WIN-IR:       vaarg.fp_reg:
// WIN-IR:       %va.fp_ptr = getelementptr i8, ptr %va.int_ptr, i64 -48
// WIN-IR:       %va.fp_double = load double, ptr %va.fp_ptr, align 8
// WIN-IR:       %va.fp_float = fptrunc double %va.fp_double to float
// WIN-IR:       vaarg.stack:
// WIN-IR:       load float, ptr %va.int_ptr, align 4
// ELF-IR-LABEL: define dso_local float @va_read_float(i32 noundef signext %n, ...)
// ELF-IR:       %va.fp_float = fptrunc double %va.fp_double to float
float va_read_float(int n, ...) {
  __builtin_va_list ap;
  __builtin_va_start(ap, n);
  float f = __builtin_va_arg(ap, float);
  __builtin_va_end(ap);
  return f;
}

} // extern "C"

#ifdef _WIN64
// AXP64 RTTI uses unpacked 64-bit absolute VAs (REFQUAD, not imagerel32),
// with CompleteObjectLocator (??_R4) = 32 bytes (no pSelf).
// AXP64 ThrowInfo/CatchableType/CatchableTypeArray use #pragma pack(4) with
// 64-bit absolute VAs (ThrowInfo=28B, CatchableType=36B, CatchableTypeArray=4+8N).
struct Base {
  virtual ~Base();
  virtual int f() { return 1; }
};
struct Derived : Base {
  int f() override { return 2; }
};

void emit_rtti_and_throw() {
  Derived d;
  throw d;
}

// Verify COFF object emits REFQUAD (64-bit VA) relocations for RTTI and ThrowInfo,
// never REFLONGNB (imagerel32).
// WIN-OBJ-NOT: IMAGE_REL_ALPHA_REFLONGNB
// WIN-OBJ-DAG: IMAGE_REL_ALPHA_REFQUAD ??_R0?AUDerived@@@8
// WIN-OBJ-DAG: IMAGE_REL_ALPHA_REFQUAD ??_R3Derived@@8
// WIN-OBJ-DAG: IMAGE_REL_ALPHA_REFQUAD _CTA2?AUDerived@@
#endif
