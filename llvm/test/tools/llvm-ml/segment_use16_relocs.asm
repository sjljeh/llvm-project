; RUN: llvm-ml -m32 /c /Fo %t.obj %s
; RUN: llvm-readobj --sections --relocations %t.obj | FileCheck %s --check-prefix=COFF
; RUN: llvm-objdump -s -j .text %t.obj | FileCheck %s --check-prefix=BYTES

.686P
.MODEL FLAT
ASSUME FS:NOTHING, GS:NOTHING

EXTERN _ext_fn16:PROC

.text SEGMENT use16 PUBLIC 'CODE'
_start16:
    call _local16
    call _ext_fn16
    mov ax, OFFSET _local16
    mov word ptr ss:[bp-2], 0
    mov word ptr ds:[bp-2], 0
    mov word ptr ds:[bx], 0
    mov word ptr ss:[bx], 0
    mov ax, word ptr ds:[1234h]
    mov ax, word ptr es:[bx]
    ret
    retf
_local16:
    ret
.text ENDS
END

; COFF: Name: .text
; COFF: IMAGE_SCN_MEM_16BIT
; COFF: Relocations [
; COFF:   Section (1) .text {
; COFF:     IMAGE_REL_I386_REL16 _ext_fn16
; COFF:     IMAGE_REL_I386_DIR16 _local16
; COFF:   }
; COFF: ]

; Verify exact 16-bit encodings without 0x66 on call/ret/retf and with MASM
; redundant default segment prefix elision (no 0x36 on ss:[bp-2], no 0x3e on
; ds:[bx] or ds:[1234h], while keeping 0x3e on ds:[bp-2], 0x36 on ss:[bx],
; and 0x26 on es:[bx]):
;   call _local16            : e8 1e 00 (3B)
;   call _ext_fn16           : e8 00 00 (3B, REL16 addend = 0)
;   mov ax, OFFSET _local16  : b8 00 00 (3B, DIR16)
;   mov word ptr ss:[bp-2],0 : c7 46 fe 00 00 (5B, no 0x36)
;   mov word ptr ds:[bp-2],0 : 3e c7 46 fe 00 00 (6B, keeps 0x3e)
;   mov word ptr ds:[bx], 0  : c7 07 00 00 (4B, no 0x3e)
;   mov word ptr ss:[bx], 0  : 36 c7 07 00 00 (5B, keeps 0x36)
;   mov ax, ds:[1234h]       : a1 34 12 (3B, no 0x3e)
;   mov ax, es:[bx]          : 26 8b 07 (3B, keeps 0x26)
;   ret / retf / ret         : c3 cb c3
; BYTES: Contents of section .text:
; BYTES-NEXT: 0000 e82200e8 0000b800 00c746fe 00003ec7
; BYTES-NEXT: 0010 46fe0000 c7070000 36c70700 00a13412
; BYTES-NEXT: 0020 268b07c3 cbc3
