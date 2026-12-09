// Test Round 3 WDK & MSVC 14.50-14.53 driver flags, /constexpr:* mapping,
// /Zc:arm64-aliased-neon-types[-], /Zc:enumEncoding[-], and /Zc:preprocessor /
// /std:c11/c17/clatest -> _MSVC_TRADITIONAL=0.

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

// RUN: %clang_cl /c -### /Zc:arm64-aliased-neon-types -- %s 2>&1 | FileCheck --check-prefix=NEON-ALIASED %s
// NEON-ALIASED-NOT: "-fno-arm64-aliased-neon-types"
// NEON-ALIASED-NOT: argument unused

// RUN: %clang_cl /c -### /Zc:arm64-aliased-neon-types- -- %s 2>&1 | FileCheck --check-prefix=NEON-DISTINCT %s
// NEON-DISTINCT: "-fno-arm64-aliased-neon-types"

// RUN: %clang_cl /c -### /Zc:enumEncoding -- %s 2>&1 | FileCheck --check-prefix=ENUM-ENC %s
// ENUM-ENC: "-fms-enum-encoding"

// RUN: %clang_cl /c -### /Zc:enumEncoding- -- %s 2>&1 | FileCheck --check-prefix=ENUM-NO-ENC %s
// ENUM-NO-ENC-NOT: "-fms-enum-encoding"
// ENUM-NO-ENC-NOT: argument unused

// RUN: %clang_cl /c -### /Zc:preprocessor -- %s 2>&1 | FileCheck --check-prefix=CONF-PP %s
// RUN: %clang_cl /c -### /std:c11 -- %s 2>&1 | FileCheck --check-prefix=CONF-PP %s
// RUN: %clang_cl /c -### /std:c17 -- %s 2>&1 | FileCheck --check-prefix=CONF-PP %s
// RUN: %clang_cl /c -### /std:clatest -- %s 2>&1 | FileCheck --check-prefix=CONF-PP %s
// CONF-PP: "-fms-conforming-preprocessor"

// RUN: %clang_cl /c -### /std:c17 /Zc:preprocessor- -- %s 2>&1 | FileCheck --check-prefix=TRAD-PP %s
// RUN: %clang_cl /c -### -- %s 2>&1 | FileCheck --check-prefix=TRAD-PP %s
// TRAD-PP-NOT: "-fms-conforming-preprocessor"
