// RUN: %clang_cc1 -E -P -fms-compatibility -Werror %s | FileCheck %s --check-prefix=MS
// RUN: %clang_cc1 -E -P -DSTANDARD %s | FileCheck %s --check-prefix=STANDARD
// RUN: %clang_cc1 -E -P -fms-compatibility -fms-conforming-preprocessor -DSTANDARD %s | FileCheck %s --check-prefix=STANDARD

#define MAJOR 12
#define HEX(value) 0x##value
#define U 999
#define MAKE(x) 10##x

#ifdef STANDARD

standard HEX(MAJOR) MAKE(U)
// STANDARD: standard 0xMAJOR 10U

#else

numeric HEX(MAJOR) MAKE(U)
// MS: numeric 0x12 10999

#define DOT(member) .##member
#define ARROW(member) ->##member
member object DOT(field)
pointer pointer ARROW(field)
// MS: member object .field
// MS: pointer pointer ->field

#define IDENT_STRING(ident, string) ident##string
#define STRINGS(left, right) left##right
identifier_string IDENT_STRING(name, "suffix")
strings STRINGS("left", "right")
// MS: identifier_string name"suffix"
// MS: strings "left""right"

#define FUNCTION_STRING(string) __FUNCTION__##string
void function(void) {
  const char *name = FUNCTION_STRING(": suffix");
}
// MS: const char *name = __FUNCTION__": suffix";

// Numeric paste pre-expands only a terminal RHS after a standalone number.
#define EMPTY
#define AVG avg_
#define TWO_TOKS a b
#define NUM_PREFIX(value) 8_##value
#define CHAIN(dir, a) f16_##dir##8_##a
#define CONV(dir, avg, opt) f16_##dir##8_##avg##opt
#define SANDWICH(x) 1##x##2

numeric_prefix NUM_PREFIX(MAJOR) NUM_PREFIX(EMPTY) HEX(EMPTY)
// MS: numeric_prefix 8_12 8_ 0x

chained_numeric CHAIN(h, MAJOR)
// MS: chained_numeric f16_h8_MAJOR

empty_after_number CONV(h, , avx2) CONV(h, EMPTY, avx2) CONV(h, AVG, avx2) CONV(h, avg_, avx2)
// MS: empty_after_number f16_h8_avx2 f16_h8_EMPTYavx2 f16_h8_AVGavx2 f16_h8_avg_avx2

paste_after_numeric SANDWICH(MAJOR) SANDWICH(EMPTY) SANDWICH(TWO_TOKS)
// MS: paste_after_numeric 1MAJOR2 1EMPTY2 1TWO_TOKS2

#endif
