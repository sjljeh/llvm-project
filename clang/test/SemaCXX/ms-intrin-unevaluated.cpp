// RUN: %clang_cc1 -triple x86_64-pc-windows-msvc -fms-extensions -fms-compatibility -fms-compatibility-version=19 -ffreestanding -fsyntax-only -verify %s
// RUN: %clang_cc1 -triple i386-pc-windows-msvc -fms-extensions -fms-compatibility -fms-compatibility-version=19 -ffreestanding -fsyntax-only -verify %s

typedef __SIZE_TYPE__ size_t;
#include <intrin.h>

static_assert(sizeof(&__cpuid) == sizeof(void *), "");
static_assert(__is_same(decltype(&__cpuid), void (*)(int *, int) noexcept), "");
static_assert(__is_same(decltype(__cpuid), void(int *, int) noexcept), "");
static_assert(__is_same(decltype(&_BitScanForward),
                        unsigned char (*)(unsigned long *, unsigned long) noexcept),
              "");
static_assert(__is_same(decltype(&_InterlockedIncrement),
                        long (*)(long volatile *) noexcept),
              "");

void evaluated_address_rejected() {
  auto p = &__cpuid; // expected-error {{builtin functions must be directly called}}
  (void)p;
}
