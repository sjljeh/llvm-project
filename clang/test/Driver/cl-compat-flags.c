// Test /constexpr:* mapping and ignored WDK / MSVC compatibility flags.

// RUN: %clang_cl /c -### /WX \
// RUN:   -cbstring /cbstring \
// RUN:   /d1import_no_registry \
// RUN:   /d2AllowCompatibleILVersions \
// RUN:   /homeparams \
// RUN:   /Qspectre /Qspectre- /Qspectre-load /Qspectre-load-cf \
// RUN:   /volatileMetadata /volatileMetadata- \
// RUN:   /PD /PH \
// RUN:   /experimental:c11atomics \
// RUN:   /favor:AMD64 /favor:INTEL64 /favor:ATOM \
// RUN:   /Zc:u8EscapeEncoding \
// RUN:   /Zc:externConstexpr \
// RUN:   /Zc:nrvo \
// RUN:   /Zc:throwingNew \
// RUN:   /Zc:noexceptTypes \
// RUN:   /Zc:hiddenFriend \
// RUN:   /Zc:referenceBinding \
// RUN:   /Zc:lambda \
// RUN:   /Zc:gotoScope \
// RUN:   /Zc:templateScope \
// RUN:   /Zc:checkGwOdr \
// RUN:   /Zc:enumTypes /Zc:enumTypes- \
// RUN:   -- %s 2>&1 | FileCheck --check-prefix=IGNORED %s
// IGNORED-NOT: error:
// IGNORED-NOT: warning:
// IGNORED-NOT: argument unused during compilation

// RUN: %clang_cl /c -### /constexpr:depth256 /constexpr:steps2000000 /constexpr:backtrace20 -- %s 2>&1 | FileCheck --check-prefix=CONSTEXPR %s
// CONSTEXPR: "-fconstexpr-depth=256"
// CONSTEXPR: "-fconstexpr-steps=2000000"
// CONSTEXPR: "-fconstexpr-backtrace-limit=20"
