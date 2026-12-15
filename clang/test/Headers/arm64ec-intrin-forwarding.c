// RUN: split-file %s %t
// RUN: %clang_cc1 -triple arm64ec-windows-msvc -fms-extensions -fms-compatibility \
// RUN:   -fms-compatibility-version=19.33 -ffreestanding -isystem %t/msvc -fsyntax-only -verify %t/test.c
// RUN: %clang_cc1 -triple arm64ec-windows-msvc -fms-extensions -fms-compatibility \
// RUN:   -fms-compatibility-version=19.33 -ffreestanding -D_DISABLE_SOFTINTRIN_ -isystem %t/msvc \
// RUN:   -fsyntax-only -verify %t/test-disabled.c

//--- msvc/immintrin.h
#define MOCK_MSVC_IMMINTRIN 1

//--- msvc/emmintrin.h
#define MOCK_MSVC_EMMINTRIN 1

//--- msvc/xmmintrin.h
#define MOCK_MSVC_XMMINTRIN 1

//--- msvc/softintrin.h
#define MOCK_MSVC_SOFTINTRIN 1
static __inline__ void __cpuid(int cpuInfo[4], int function_id) {
  cpuInfo[0] = function_id;
}

//--- test.c
// expected-no-diagnostics
#include <intrin.h>
#include <emmintrin.h>
#include <xmmintrin.h>

#ifndef __INTRIN_H_
#error "__INTRIN_H_ should be defined by intrin.h"
#endif
#ifndef MOCK_MSVC_IMMINTRIN
#error "immintrin.h should be forwarded to MSVC on ARM64EC"
#endif
#ifndef MOCK_MSVC_SOFTINTRIN
#error "softintrin.h should be included from intrin.h on ARM64EC"
#endif
#ifndef MOCK_MSVC_EMMINTRIN
#error "emmintrin.h should be forwarded to MSVC on ARM64EC"
#endif
#ifndef MOCK_MSVC_XMMINTRIN
#error "xmmintrin.h should be forwarded to MSVC on ARM64EC"
#endif

//--- test-disabled.c
// expected-no-diagnostics
#include <intrin.h>

#ifdef MOCK_MSVC_IMMINTRIN
#error "immintrin.h should not be included when _DISABLE_SOFTINTRIN_ is defined"
#endif
#ifdef MOCK_MSVC_SOFTINTRIN
#error "softintrin.h should not be included when _DISABLE_SOFTINTRIN_ is defined"
#endif
