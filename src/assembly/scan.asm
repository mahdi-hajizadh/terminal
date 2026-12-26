bits 64
default rel

section .rodata
align 16
low_limit: times 16 db 0x1F
del_byte:  times 16 db 0x7F

section .text
global terminal_scan_ascii

; rdi = data, rsi = length, returns count of leading bytes in 0x20..0x7E
terminal_scan_ascii:
    xor eax, eax
    cmp rsi, 16
    jb .tail
    movdqa xmm1, [low_limit]
    movdqa xmm2, [del_byte]
.vector:
    mov rdx, rsi
    sub rdx, rax
    cmp rdx, 16
    jb .tail
    movdqu xmm0, [rdi + rax]
    movdqa xmm3, xmm0
    pcmpgtb xmm0, xmm1      ; signed: bytes >= 0x80 fail automatically
    pcmpeqb xmm3, xmm2
    pandn xmm3, xmm0        ; printable and not DEL
    pmovmskb edx, xmm3
    xor edx, 0xFFFF
    jnz .found
    add rax, 16
    jmp .vector
.found:
    bsf edx, edx
    add rax, rdx
    ret
.tail:
    cmp rax, rsi
    jae .done
    movzx edx, byte [rdi + rax]
    sub edx, 0x20
    cmp edx, 0x5E
    ja .done
    inc rax
    jmp .tail
.done:
    ret

section .note.GNU-stack noalloc noexec nowrite progbits
