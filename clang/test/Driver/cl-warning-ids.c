// RUN: %clang_cl /wd4133 /wd4047 /wd4113 /wd4838 /wd4090 /wd4101 /wd4057 /wd4239 -### -- %s 2>&1 | FileCheck -check-prefix=WD %s
// WD: "-cc1"
// WD-SAME: "-Wno-incompatible-pointer-types"
// WD-SAME: "-Wno-int-conversion"
// WD-SAME: "-Wno-incompatible-pointer-types"
// WD-SAME: "-Wno-incompatible-function-pointer-types"
// WD-SAME: "-Wno-c++11-narrowing"
// WD-SAME: "-Wno-incompatible-pointer-types-discards-qualifiers"
// WD-SAME: "-Wno-unused-local-variable"
// WD-SAME: "-Wno-pointer-sign"
// WD-SAME: "-Wno-microsoft-ref-bind-to-temp"
// WD-NOT: argument unused

// RUN: %clang_cl /we4013 /we4090 /we4133 /we4477 /we4715 -### -- %s 2>&1 | FileCheck -check-prefix=WE %s
// WE: "-cc1"
// WE-SAME: "-Werror=implicit-function-declaration"
// WE-SAME: "-Werror=incompatible-pointer-types-discards-qualifiers"
// WE-SAME: "-Werror=incompatible-pointer-types"
// WE-SAME: "-Werror=format-type-mismatch"
// WE-SAME: "-Werror=return-type"
// WE-NOT: argument unused

// Ordering: later /wd overrides earlier /we.
// RUN: %clang_cl /we4133 /wd4133 -### -- %s 2>&1 | FileCheck -check-prefix=ORDER %s
// ORDER: "-Werror=incompatible-pointer-types"
// ORDER-SAME: "-Wno-incompatible-pointer-types"

// /w1..4 level gating:
// RUN: %clang_cl /W3 /w14115 /w44057 -### -- %s 2>&1 | FileCheck -check-prefix=WLEVEL3 %s
// WLEVEL3: "-Wvisibility"
// WLEVEL3-NOT: "-Wpointer-sign"

// RUN: %clang_cl /W4 /w14115 /w44057 -### -- %s 2>&1 | FileCheck -check-prefix=WLEVEL4 %s
// WLEVEL4: "-Wvisibility"
// WLEVEL4-SAME: "-Wpointer-sign"

// RUN: %clang_cl /wd4056 /wd4717 /wd5054 /wd5286 /wd5287 -### -- %s 2>&1 | FileCheck -check-prefix=WD2 %s
// WD2: "-cc1"
// WD2-SAME: "-Wno-literal-range-overflow"
// WD2-SAME: "-Wno-infinite-recursion"
// WD2-SAME: "-Wno-deprecated-enum-compare"
// WD2-SAME: "-Wno-deprecated-enum-compare-conditional"
// WD2-SAME: "-Wno-deprecated-enum-enum-conversion"
// WD2-SAME: "-Wno-implicit-enum-enum-cast"
// WD2-SAME: "-Wno-enum-compare-switch"
// WD2-SAME: "-Wno-enum-compare"

// Unknown warning IDs remain silently accepted.
// RUN: %clang_cl /wd9999 /we9999 /w19999 -### -- %s 2>&1 | FileCheck -check-prefix=UNKNOWN %s
// UNKNOWN: "-cc1"
// UNKNOWN-NOT: argument unused
