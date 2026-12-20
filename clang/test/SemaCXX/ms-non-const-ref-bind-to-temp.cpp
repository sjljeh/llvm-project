// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fms-compatibility -std=c++17 -fsyntax-only -verify=ms %s
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fms-compatibility -std=c++17 -Wmicrosoft-ref-bind-to-temp -fsyntax-only -verify=ms,warn %s
// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -std=c++17 -fsyntax-only -verify=std %s

struct Other { Other(int) {} };
struct Base {
  int x;
  Base(int v = 0) : x(v) {}
  operator Other() const { return Other(x); }
};
struct Derived : Base {
  Derived(int v = 0) : Base(v) {}
};

// Direct binding of non-const lvalue reference to class temporary (prvalue & xvalue).
void take_base(Base &b) { b.x++; }
Base &&my_move(Base &b);

void test_allowed(Base &lval) {
  take_base(Base(1));    // warn-warning {{binding non-const lvalue reference to type 'Base' to a temporary of type 'Base' is a Microsoft extension}} \
                         // std-error {{no matching function for call to 'take_base'}}
  take_base(Derived(2)); // warn-warning {{binding non-const lvalue reference to type 'Base' to a temporary of type 'Derived' is a Microsoft extension}} \
                         // std-error {{no matching function for call to 'take_base'}}
  take_base(my_move(lval)); // warn-warning {{binding non-const lvalue reference to type 'Base' to a temporary of type 'Base' is a Microsoft extension}} \
                            // std-error {{no matching function for call to 'take_base'}}
  Base &r1 = Base(3);    // warn-warning {{binding non-const lvalue reference to type 'Base' to a temporary of type 'Base' is a Microsoft extension}} \
                         // std-error {{non-const lvalue reference to type 'Base' cannot bind to a temporary of type 'Base'}}
  Base &r2 = Derived(4); // warn-warning {{binding non-const lvalue reference to type 'Base' to a temporary of type 'Derived' is a Microsoft extension}} \
                         // std-error {{non-const lvalue reference to type 'Base' cannot bind to a temporary of type 'Derived'}}
  (void)r1;
  (void)r2;
}
// std-note@16 3 {{candidate function not viable: expects an lvalue for 1st argument}}

// ATL CHeapPtr / CComHeapPtr pattern (auto_ptr-like copy constructor taking non-const ref).
struct AutoPtr {
  int *p;
  AutoPtr(int *ptr = nullptr) : p(ptr) {} // std-note {{candidate constructor not viable: no known conversion from 'DerivedAutoPtr' to 'int *' for 1st argument}}
  AutoPtr(AutoPtr &other) : p(other.p) { other.p = nullptr; } // std-note {{candidate constructor not viable: expects an lvalue for 1st argument}}
};
struct DerivedAutoPtr : AutoPtr {
  DerivedAutoPtr(int *ptr = nullptr) : AutoPtr(ptr) {}
};
void add_tail(AutoPtr &elem) { AutoPtr moved(elem); (void)moved; } // std-note {{candidate function not viable: expects an lvalue for 1st argument}}
void test_autoptr(int *p) {
  add_tail(DerivedAutoPtr(p)); // warn-warning {{binding non-const lvalue reference to type 'AutoPtr' to a temporary of type 'DerivedAutoPtr' is a Microsoft extension}} \
                               // std-error {{no matching function for call to 'add_tail'}}
  AutoPtr a = DerivedAutoPtr(p); // warn-warning {{binding non-const lvalue reference to type 'AutoPtr' to a temporary of type 'DerivedAutoPtr' is a Microsoft extension}} \
                                 // std-error {{no matching constructor for initialization of 'AutoPtr'}}
  (void)a;
}

// Disallowed even in MSVC mode: scalars, const rvalues, volatile refs, UDCs.
void take_int(int &);             // ms-note {{candidate function not viable}} std-note {{candidate function not viable}}
void take_vol(volatile Base &);   // ms-note {{candidate function not viable}} std-note {{candidate function not viable}}
struct Conv { operator Base() { return Base(3); } };
struct FromInt { FromInt(int) {} };
void take_from_int(FromInt &);    // ms-note {{candidate function not viable}} std-note {{candidate function not viable}}
const Base make_const();

void test_disallowed() {
  take_int(1);             // ms-error {{no matching function for call to 'take_int'}} std-error {{no matching function for call to 'take_int'}}
  take_vol(Base(1));       // ms-error {{no matching function for call to 'take_vol'}} std-error {{no matching function for call to 'take_vol'}}
  take_from_int(42);       // ms-error {{no matching function for call to 'take_from_int'}} std-error {{no matching function for call to 'take_from_int'}}
  Conv c;
  take_base(c);            // ms-error {{no matching function for call to 'take_base'}} std-error {{no matching function for call to 'take_base'}}
  take_base(make_const()); // ms-error {{no matching function for call to 'take_base'}} std-error {{no matching function for call to 'take_base'}}
}
// ms-note@16 2 {{candidate function not viable}}
// std-note@16 2 {{candidate function not viable}}

// Overload ranking: standard, UDC, and ellipsis conversions must all beat the MS extension.
char pick_const(Base &);
int  pick_const(const Base &);
static_assert(sizeof(pick_const(Base(1))) == sizeof(int), "");
static_assert(sizeof(pick_const(Derived(1))) == sizeof(int), "");

char pick_db(Derived &);
int  pick_db(const Base &);
static_assert(sizeof(pick_db(Derived(1))) == sizeof(int), "");

char pick_rref(Base &);
int  pick_rref(Base &&);
static_assert(sizeof(pick_rref(Base(1))) == sizeof(int), "");

char pick_udc(Base &);
int  pick_udc(Other);
static_assert(sizeof(pick_udc(Base(1))) == sizeof(int), "");

char pick_ell(Base &);
int  pick_ell(...);
static_assert(sizeof(pick_ell(Base(1))) == sizeof(int), "");

// Type traits must stay false (SFINAEFailure), matching MSVC.
static_assert(!__is_convertible_to(Base, Base &), "");
static_assert(!__is_convertible_to(Derived, Base &), "");
static_assert(!__is_constructible(Base &, Base), "");
static_assert(!__is_constructible(Base &, Base &&), "");
static_assert(__is_constructible(Base &, Base &), "");
