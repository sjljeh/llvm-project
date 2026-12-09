// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fms-compatibility -ffreestanding -fsyntax-only -verify %s
// RUN: %clang_cc1 -triple i386-pc-windows-msvc -fms-extensions -fms-compatibility -ffreestanding -fsyntax-only -verify %s

typedef __SIZE_TYPE__ size_t;
#include <intrin.h>

#ifdef _M_X64
static_assert(__is_same(decltype(&__writecr0), void (*)(unsigned __int64)), "");
static_assert(__is_same(decltype(__writecr0), void(unsigned __int64)), "");
#else
static_assert(__is_same(decltype(&__writecr0), void (*)(unsigned int)), "");
static_assert(__is_same(decltype(__writecr0), void(unsigned int)), "");
#endif

static_assert(sizeof(&__writecr0) == sizeof(void *), "");
static_assert(__is_same(decltype(&__cpuid), void (*)(int *, int)), "");
static_assert(__is_same(decltype(&_BitScanForward),
                        unsigned char (*)(unsigned long *, unsigned long)),
              "");
static_assert(__is_same(decltype(&_InterlockedIncrement),
                        long (*)(long volatile *)),
              "");

void evaluated_address_rejected() {
  auto p = &__writecr0; // expected-error {{builtin functions must be directly called}}
  (void)p;
}
