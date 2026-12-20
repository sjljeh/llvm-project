// Verify MSVC semantics and /O2 code generation for dllimport inline
// self-recursive wrappers (stlport _cstdio.h pattern) and transitive
// reachability for non-dllimport inline recursive functions:
// - dllimport inline self-recursive wrappers must NOT warn -Winfinite-recursion
//   even when called, and must emit a plain dllimport declaration (NEVER an
//   available_externally body that /O2 would fold callers into `unreachable`).
// - Uncalled static inline / inline / static wrappers calling a recursive
//   inline function must NOT warn.
// - Transitive calls from emitted roots (non-inline extern fn, dllexport fn,
//   or global variable initializer) MUST still warn -Winfinite-recursion.

// RUN: %clang_cl --target=i386-pc-windows-msvc /TP /W3 /WX /Od /clang:-S /clang:-emit-llvm /clang:-o /clang:- -- %s | FileCheck %s
// RUN: %clang_cl --target=i386-pc-windows-msvc /TP /W3 /WX /O2 /clang:-S /clang:-emit-llvm /clang:-o /clang:- -- %s | FileCheck %s
// RUN: %clang_cl --target=x86_64-pc-windows-msvc /TP /W3 /WX /O2 /clang:-S /clang:-emit-llvm /clang:-o /clang:- -- %s | FileCheck %s
// RUN: not %clang_cl --target=i386-pc-windows-msvc /TP /W3 /WX /DNEG_CHAIN_CALLED /Zs -- %s 2>&1 | FileCheck -check-prefix=ERR-REC %s
// RUN: not %clang_cl --target=i386-pc-windows-msvc /TP /W3 /WX /DNEG_GLOBAL_FP /Zs -- %s 2>&1 | FileCheck -check-prefix=ERR-REC %s
// RUN: not %clang_cl --target=i386-pc-windows-msvc /TP /W3 /WX /DNEG_DLLEXPORT_WRAP /Zs -- %s 2>&1 | FileCheck -check-prefix=ERR-REC %s
// RUN: not %clang_cl --target=i386-pc-windows-msvc /TP /W3 /WX /DNEG_STATIC_NONCONST_FP /Zs -- %s 2>&1 | FileCheck -check-prefix=ERR-REC %s
// RUN: not %clang_cl --target=i386-pc-windows-msvc /TP /W3 /WX /DNEG_STATIC_DYN_INIT /Zs -- %s 2>&1 | FileCheck -check-prefix=ERR-REC %s

// CHECK-NOT: define available_externally dllimport {{.*}} @_vsnprintf
// CHECK-LABEL: define dso_local {{.*}}i32 @"?real_caller@@
// CHECK-NOT: unreachable
// CHECK: call i32 @_vsnprintf(
// CHECK: declare dllimport i32 @_vsnprintf(

// ERR-REC: all paths through this function will call itself

typedef char *va_list;

extern "C" {
__declspec(dllimport) int __cdecl _vsnprintf(char *, unsigned int, const char *,
                                             va_list);
}
namespace std {
using ::_vsnprintf;
}
inline int _vsnprintf(char *s1, unsigned int n, const char *s2, va_list v) {
  return std::_vsnprintf(s1, n, s2, v);
}

int real_caller(char *b, unsigned int n, const char *f, va_list v) {
  return _vsnprintf(b, n, f, v);
}

// Non-dllimport inline recursive function called only from uncalled inline /
// static wrappers (e.g. <strsafe.h> calling an inline wrapper) must not warn.
inline int non_dllimport_rec(int x) { return non_dllimport_rec(x); }
static inline int uncalled_static_inline(int x) { return non_dllimport_rec(x); }
inline int uncalled_inline_chain(int x) { return uncalled_static_inline(x); }
static int uncalled_static_fn(int x) { return non_dllimport_rec(x); }

// Unevaluated contexts and unreferenced internal-linkage const globals in C++
// must not mark it reachable either.
int uneval_size = (int)sizeof(non_dllimport_rec(0));
static int (*const unref_const_fp)(int) = non_dllimport_rec;
int (*const unref_cxx_const_fp)(int) = non_dllimport_rec;

#ifdef NEG_CHAIN_CALLED
int chain_root(int x) { return uncalled_inline_chain(x); }
#endif

#ifdef NEG_GLOBAL_FP
int (*global_fp)(int) = non_dllimport_rec;
#endif

#ifdef NEG_DLLEXPORT_WRAP
__declspec(dllexport) inline int exported_wrap(int x) {
  return non_dllimport_rec(x);
}
#endif

#ifdef NEG_STATIC_NONCONST_FP
static int (*static_fp)(int) = non_dllimport_rec;
#endif

#ifdef NEG_STATIC_DYN_INIT
static int static_dyn = non_dllimport_rec(1);
#endif
