; RUN: split-file %s %t
; RUN: llvm-ml -filetype=s %t/valid.asm /Fo - | FileCheck %s --check-prefix=VALID
; RUN: not llvm-ml -filetype=s %t/no_delim.asm /Fo /dev/null 2>&1 | FileCheck %s --check-prefix=NODELIM
; RUN: not llvm-ml -filetype=s %t/unmatched.asm /Fo /dev/null 2>&1 | FileCheck %s --check-prefix=UNMATCHED

;--- valid.asm
COMMENT *
bare delimiter on first line
don't fail on unmatched ' quote or ; semicolon
* trailing text on closing line is ignored

COMMENT @ single-line comment @ trailing text
COMMENT **
COMMENT !no space after delimiter
multi-line! ignored
COMMENT ; semicolon as delimiter ;

.data
; VALID-LABEL: x:
; VALID-NEXT: .long 42
x DD 42
END

;--- no_delim.asm
; NODELIM: error: no delimiter in 'comment' directive
COMMENT
END

;--- unmatched.asm
; UNMATCHED: error: unmatched delimiter in 'comment' directive
COMMENT *
unclosed comment block
