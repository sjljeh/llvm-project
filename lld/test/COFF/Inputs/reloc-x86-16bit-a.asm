.686P
.MODEL FLAT
EXTERN _target16:PROC
.text SEGMENT use16 PUBLIC 'CODE'
PUBLIC _start16
_start16:
    call _target16
    mov ax, OFFSET _target16
    ret
.text ENDS
END
