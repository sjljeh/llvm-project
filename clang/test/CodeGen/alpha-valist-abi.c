// RUN: %clang_cc1 -triple alpha-pc-windows-msvc -target-feature +taso -fms-extensions -fms-compatibility -emit-llvm -o - %s \
// RUN:   | FileCheck %s --check-prefixes=CHECK,WIN
// RUN: %clang_cc1 -triple alpha-pc-windows-msvc -fms-extensions -fms-compatibility -emit-llvm -o - %s \
// RUN:   | FileCheck %s --check-prefixes=CHECK,WIN
// RUN: %clang_cc1 -triple alpha-unknown-linux-gnu -emit-llvm -o - %s \
// RUN:   | FileCheck %s --check-prefix=CHECK

#if defined(_WIN32) && !defined(_WIN64)
_Static_assert(sizeof(__builtin_va_list) == 8,
               "Alpha32 va_list must be { char *, int } (8 bytes)");
_Static_assert(_Alignof(__builtin_va_list) == 4,
               "Alpha32 va_list alignment must be 4");
#else
_Static_assert(sizeof(__builtin_va_list) == 16,
               "Alpha64/ELF va_list must be { char *, int } (16 bytes)");
_Static_assert(_Alignof(__builtin_va_list) == 8,
               "Alpha64/ELF va_list alignment must be 8");
#endif

struct Pair16 {
  long long a;
  long long b;
};

// CHECK: %struct.__va_list_tag = type { ptr, i32{{(, \[4 x i8\])?}} }

// CHECK-LABEL: define {{.*}}double @read_varargs(i32 noundef signext %n, ...)
// CHECK: call void @llvm.va_start.p0(ptr %ap)
// CHECK: %va.base_addr = getelementptr {{.*}}%struct.__va_list_tag, ptr %ap, i32 0, i32 0
// CHECK: %va.offset_addr = getelementptr {{.*}}%struct.__va_list_tag, ptr %ap, i32 0, i32 1
// CHECK: add i32 %va.offset, 8
// CHECK: %va.fp_ptr = getelementptr i8, ptr %va.int_ptr{{[0-9]*}}, i32 -48
// CHECK: %va.in_fp_regs = icmp ult i32 %va.offset{{[0-9]*}}, 48
// CHECK: %va.ptr = select i1 %va.in_fp_regs, ptr %va.fp_ptr, ptr %va.int_ptr{{[0-9]*}}
// CHECK: add i32 %va.offset{{[0-9]*}}, 16
// CHECK: call void @llvm.va_end.p0(ptr %ap)
double read_varargs(int n, ...) {
  __builtin_va_list ap;
  __builtin_va_start(ap, n);
  int x = __builtin_va_arg(ap, int);
  double d = __builtin_va_arg(ap, double);
  struct Pair16 p = __builtin_va_arg(ap, struct Pair16);
  __builtin_va_end(ap);
  return d + (double)(x + p.a + p.b);
}

#ifdef _WIN32
// Historical Windows Alpha <stdarg.h> forward-declares __builtin_va_start with
// a custom return type and calls the 3-argument spelling.
typedef struct {
  char *a0;
  int offset;
} legacy_va_list;

extern void *__builtin_va_start(legacy_va_list, ...);

// WIN-LABEL: define dso_local void @legacy_ms_vastart(i32 noundef signext %n, ...)
// WIN: call void @llvm.va_start.p0(ptr %ap)
void legacy_ms_vastart(int n, ...) {
  legacy_va_list ap;
  __builtin_va_start(ap, n, 1);
}
#endif
