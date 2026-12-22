// RUN: %clang_cc1 -fsyntax-only -triple x86_64-pc-windows-msvc -fms-extensions -fms-compatibility -fms-compatibility-version=19.33 -verify=ms %s
// RUN: %clang_cc1 -fsyntax-only -triple x86_64-pc-windows-msvc -fms-extensions -fms-compatibility -fms-compatibility-version=19.33 -Wno-pointer-sign -verify=ms-w3 %s
// RUN: %clang_cc1 -fsyntax-only -triple x86_64-pc-windows-msvc -fms-extensions -pedantic-errors -DPEDANTIC_TEST -verify=ped %s
// RUN: %clang_cc1 -fsyntax-only -triple x86_64-pc-windows-msvc -verify=std %s

#ifdef PEDANTIC_TEST
typedef void (*ped_pfn_t)(void *);
void *test_cond_pedantic(void *a, ped_pfn_t b) {
  return a ? a : b; // ped-error {{converts between void pointer and function pointer}}
}
#else

// 1. Same-width int/unsigned int <-> long/unsigned long pointers (MSVC C4057).
void take_vl(volatile long *p);      // ms-note 2 {{passing argument}} std-note 2 {{passing argument}}
void take_ul(unsigned long *p);      // ms-note 2 {{passing argument}} std-note 2 {{passing argument}}
void take_l(long *p);                // ms-note 3 {{passing argument}} ms-w3-note 2 {{passing argument}} std-note 3 {{passing argument}}
void take_ipp(int **p);              // ms-note {{passing argument}} std-note {{passing argument}}

void test_int_long_ptrs(unsigned int *u32p, int *i32p, long **lpp, short *sp, long long *llp) {
  take_vl(u32p); // ms-warning {{passing 'unsigned int *' to parameter of type 'volatile long *' converts between pointers to same-width integer types}} std-error {{incompatible pointer types}}
  take_vl(i32p); // ms-warning {{passing 'int *' to parameter of type 'volatile long *' converts between pointers to same-width integer types}} std-error {{incompatible pointer types}}
  take_ul(u32p); // ms-warning {{passing 'unsigned int *' to parameter of type 'unsigned long *' converts between pointers to same-width integer types}} std-error {{incompatible pointer types}}
  take_ul(i32p); // ms-warning {{passing 'int *' to parameter of type 'unsigned long *' converts between pointers to same-width integer types}} std-error {{incompatible pointer types}}
  take_l(i32p);  // ms-warning {{passing 'int *' to parameter of type 'long *' converts between pointers to same-width integer types}} std-error {{incompatible pointer types}}
  take_ipp(lpp); // ms-warning {{passing 'long **' to parameter of type 'int **' converts between pointers to same-width integer types}} std-error {{incompatible pointer types}}

  // Different-width integer pointers must still be rejected.
  take_l(sp);  // ms-error {{incompatible pointer types}} ms-w3-error {{incompatible pointer types}} std-error {{incompatible pointer types}}
  take_l(llp); // ms-error {{incompatible pointer types}} ms-w3-error {{incompatible pointer types}} std-error {{incompatible pointer types}}
}

// Single-level const int* -> long* must preserve discards-qualifiers (C4090),
// while multi-level const int** -> int** must not trigger spurious -Wpointer-sign.
void test_const_int_long(const int *cpi, const int **cppi) {
  long *pl = cpi; // ms-warning {{discards qualifiers}} ms-w3-warning {{discards qualifiers}} std-error {{incompatible pointer types}}
  int **ppi = cppi; // std-warning {{discards qualifiers in nested pointer types}}
  (void)pl;
  (void)ppi;
}

// 2. Multi-level T * [volatile] * -> void * [volatile] * (silent at /W3 and /W4 in MSVC).
struct KPRCB { int x; };
typedef struct KPRCB *PKPRCB;
void *InterlockedCmpXchgPtr(void *volatile *Dest, void *Exch, void *Comp); // std-note 2 {{passing argument}}
void take_vppp(void ***p); // std-note {{passing argument}}

void test_multilevel_void(PKPRCB volatile *p1, PKPRCB *p2, struct KPRCB ***p3, void **vp) {
  InterlockedCmpXchgPtr(p1, 0, 0); // std-error {{incompatible pointer types}}
  InterlockedCmpXchgPtr(p2, 0, 0); // std-error {{incompatible pointer types}}
  take_vppp(p3);                   // std-error {{incompatible pointer types}}

  // Reverse direction void** -> T** remains incompatible.
  struct KPRCB **kp = vp; // ms-error {{incompatible pointer types}} ms-w3-error {{incompatible pointer types}} std-error {{incompatible pointer types}}
  (void)kp;
}

// 3. C function-pointer compatibility (non-void -> void return, void* <-> ptr params).
typedef unsigned long DWORD;
typedef long NTSTATUS;
typedef struct XDR XDR;
struct cb_res { int a; };
struct A { int a; };
struct B { int b; };

void take_void_cb(void (*cb)(void *)); // std-note {{passing argument}}
DWORD my_cb(void *p) { (void)p; return 0; }

void (*g_fn)(int, void *);
NTSTATUS nt_fn(int a, void *b) { (void)a; (void)b; return 0; }

void take_xdr(int (*f1)(void *, void *), int (*f2)(void *, void *, void **)); // std-note 2 {{passing argument}}
int xdr_cb(XDR *x, struct cb_res *r) { (void)x; (void)r; return 1; }
int xdr_cb2(void *a, void *b, void *c) { (void)a; (void)b; (void)c; return 1; }

void take_int_ret(int (*f)(void)); // ms-note 2 {{passing argument}} ms-w3-note {{passing argument}} std-note 2 {{passing argument}}
long f_long(void) { return 0; }
void f_void(void) {}

void take_a_cb(int (*f)(struct A *)); // ms-note {{passing argument}} ms-w3-note {{passing argument}} std-note 2 {{passing argument}}
int f_voidp(void *p) { (void)p; return 0; }
int f_b(struct B *p) { (void)p; return 0; }

void noproto_fn();
void var_fn(int, ...);
int noproto_int();

void test_fnptrs(void) {
  take_void_cb(my_cb);         // std-error {{incompatible function pointer types}}
  g_fn = nt_fn;                // std-error {{incompatible function pointer types}}
  take_xdr(xdr_cb, xdr_cb2);   // std-error 2 {{incompatible function pointer types}}
  take_a_cb(f_voidp);          // std-error {{incompatible function pointer types}}
  take_int_ret(f_long);        // ms-warning {{converts between pointers to same-width integer types}} std-error {{incompatible function pointer types}}

  // NoProto <-> variadic proto compatibility in MSVC C mode.
  void (*fp_va)(int, ...) = noproto_fn;  // std-error {{incompatible function pointer types}}
  void (*fp_np)() = var_fn;              // std-error {{incompatible function pointer types}}
  void (*fp_va2)(int, ...) = noproto_int; // std-error {{incompatible function pointer types}}
  (void)fp_va; (void)fp_np; (void)fp_va2;

  // Negative cases must remain errors.
  take_int_ret(f_void); // ms-error {{incompatible function pointer types}} ms-w3-error {{incompatible function pointer types}} std-error {{incompatible function pointer types}}
  take_a_cb(f_b);       // ms-error {{incompatible function pointer types}} ms-w3-error {{incompatible function pointer types}} std-error {{incompatible function pointer types}}
}

// 4. Prototype-scoped forward struct tag promoted to enclosing scope (MSVC C4115).
int do_split(int x, struct dx_frame *frame); // std-warning {{declaration of 'struct dx_frame' will not be visible outside of this function}} \
                                             // std-note {{previous declaration is here}} \
                                             // std-note {{passing argument to parameter 'frame' here}}
struct dx_frame { int bh; };
int do_split(int x, struct dx_frame *frame) { return x + frame->bh; } // std-error {{conflicting types for 'do_split'}}
int test_proto_struct(void) {
  struct dx_frame f = { 1 };
  return do_split(2, &f); // std-error {{incompatible pointer types passing 'struct dx_frame *' to parameter of type 'struct dx_frame *'}}
}

struct OuterProtoTag { void (*fp)(struct OuterS *); }; // std-warning {{declaration of 'struct OuterS' will not be visible outside of this function}}
struct OuterS { int x; };
void outer_s_impl(struct OuterS *s) { (void)s; }
void use_outer_proto(void) { struct OuterProtoTag o; o.fp = outer_s_impl; } // std-error {{incompatible function pointer types}}

// Full struct definition inside prototype is NOT promoted (matches MSVC C2079).
void proto_def(struct ProtoOnly { int x; } *p); // ms-warning {{declaration of 'struct ProtoOnly'}} ms-w3-warning {{declaration of 'struct ProtoOnly'}} std-warning {{declaration of 'struct ProtoOnly'}}
void test_proto_def(void) {
  struct ProtoOnly po; // ms-error {{variable has incomplete type 'struct ProtoOnly'}} ms-w3-error {{variable has incomplete type 'struct ProtoOnly'}} std-error {{variable has incomplete type 'struct ProtoOnly'}}
  // ms-note@-1 {{forward declaration of 'struct ProtoOnly'}} ms-w3-note@-1 {{forward declaration of 'struct ProtoOnly'}} std-note@-1 {{forward declaration of 'struct ProtoOnly'}}
  (void)po;
}

// 5. Conditional operator (?:) combining void* with function pointer under -fms-extensions.
typedef void (*pfn_t)(void *);
void *test_cond_void_fnptr(void *a, pfn_t b, const void *ca, int *ip, double *dp) {
  void *r1 = a ? a : b;         // std-warning {{pointer type mismatch}}
  void *r2 = a ? b : a;         // std-warning {{pointer type mismatch}}
  const void *r3 = ca ? ca : b; // std-warning {{pointer type mismatch}}
  // Incompatible object pointers must still diagnose in all modes.
  void *r4 = a ? ip : dp; // ms-warning {{pointer type mismatch}} ms-w3-warning {{pointer type mismatch}} std-warning {{pointer type mismatch}}
  return r1 ? r2 : (r3 ? r4 : a);
}
#endif
