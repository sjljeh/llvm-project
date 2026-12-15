// RUN: %clang_cl /c -### /Zc:preprocessor -- %s 2>&1 | FileCheck --check-prefix=CONF-PP %s
// RUN: %clang_cl /c -### /std:c11 -- %s 2>&1 | FileCheck --check-prefix=CONF-PP %s
// RUN: %clang_cl /c -### /std:c17 -- %s 2>&1 | FileCheck --check-prefix=CONF-PP %s
// RUN: %clang_cl /c -### /std:clatest -- %s 2>&1 | FileCheck --check-prefix=CONF-PP %s
// CONF-PP: "-fms-conforming-preprocessor"

// RUN: %clang_cl /c -### /std:c17 /Zc:preprocessor- -- %s 2>&1 | FileCheck --check-prefix=TRAD-PP %s
// RUN: %clang_cl /c -### -- %s 2>&1 | FileCheck --check-prefix=TRAD-PP %s
// TRAD-PP-NOT: "-fms-conforming-preprocessor"
