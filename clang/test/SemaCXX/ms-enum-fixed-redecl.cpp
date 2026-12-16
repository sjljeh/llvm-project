// RUN: %clang_cc1 -fsyntax-only -triple x86_64-pc-windows-msvc -fms-compatibility -verify=ms %s
// RUN: %clang_cc1 -fsyntax-only -triple x86_64-pc-windows-msvc -fms-compatibility -Wno-microsoft-fixed-enum -verify=ms-nowarn %s
// RUN: %clang_cc1 -fsyntax-only -triple x86_64-unknown-linux-gnu -verify=std %s

// Pattern from WDK wdfdevice.h + wdfrequest.h: forward-declared unscoped enum
// with fixed underlying type 'int', followed by definition omitting ': int'.
enum _WDF_REQUEST_TYPE : int; // ms-note {{previous declaration is here}} std-note {{previous declaration is here}}
typedef enum _WDF_REQUEST_TYPE WDF_REQUEST_TYPE;
typedef enum _WDF_REQUEST_TYPE { // ms-warning {{enumeration previously declared with fixed underlying type is a Microsoft extension}} std-error {{enumeration previously declared with fixed underlying type}}
  WdfRequestTypeCreate = 0x0,
  WdfRequestTypeRead = 0x3,
} WDF_REQUEST_TYPE;

static_assert(sizeof(WDF_REQUEST_TYPE) == sizeof(int), "");

// Non-int fixed underlying types are still diagnosed even in MS compat mode.
enum NonIntFixed : short; // ms-note {{previous declaration is here}} ms-nowarn-note {{previous declaration is here}} std-note {{previous declaration is here}}
enum NonIntFixed { NIF_A = 1 }; // ms-error {{enumeration previously declared with fixed underlying type}} ms-nowarn-error {{enumeration previously declared with fixed underlying type}} std-error {{enumeration previously declared with fixed underlying type}}

// Scoped enums still require matching fixed underlying types.
enum class ScopedEnum : int; // ms-note {{previous declaration is here}} ms-nowarn-note {{previous declaration is here}} std-note {{previous declaration is here}}
enum class ScopedEnum : short { SE_A = 1 }; // ms-error {{enumeration redeclared with different underlying type 'short' (was 'int')}} ms-nowarn-error {{enumeration redeclared with different underlying type 'short' (was 'int')}} std-error {{enumeration redeclared with different underlying type 'short' (was 'int')}}

// Reverse fixed-enum redeclaration: unscoped enum defined without ': int',
// followed by opaque redeclaration specifying ': int'. Accepted under MSVC
// compatibility when underlying type is 'int', rejected in standard mode.
enum ReverseInt { RI_A = 1 }; // ms-note {{previous declaration is here}} std-note {{previous declaration is here}}
enum ReverseInt : int; // ms-warning {{enumeration previously declared with nonfixed underlying type is a Microsoft extension}} std-error {{enumeration previously declared with nonfixed underlying type}}
static_assert(sizeof(ReverseInt) == sizeof(int), "");

// Reverse fixed-enum redeclaration with non-int fixed underlying types is
// still rejected in both MSVC compatibility and standard modes.
enum ReverseUInt { RU_A = 1 }; // ms-note {{previous declaration is here}} ms-nowarn-note {{previous declaration is here}} std-note {{previous declaration is here}}
enum ReverseUInt : unsigned int; // ms-error {{enumeration previously declared with nonfixed underlying type}} ms-nowarn-error {{enumeration previously declared with nonfixed underlying type}} std-error {{enumeration previously declared with nonfixed underlying type}}

enum ReverseShort { RS_A = 1 }; // ms-note {{previous declaration is here}} ms-nowarn-note {{previous declaration is here}} std-note {{previous declaration is here}}
enum ReverseShort : short; // ms-error {{enumeration previously declared with nonfixed underlying type}} ms-nowarn-error {{enumeration previously declared with nonfixed underlying type}} std-error {{enumeration previously declared with nonfixed underlying type}}

enum ReverseLong { RL_A = 1 }; // ms-note {{previous declaration is here}} ms-nowarn-note {{previous declaration is here}} std-note {{previous declaration is here}}
enum ReverseLong : long; // ms-error {{enumeration previously declared with nonfixed underlying type}} ms-nowarn-error {{enumeration previously declared with nonfixed underlying type}} std-error {{enumeration previously declared with nonfixed underlying type}}
