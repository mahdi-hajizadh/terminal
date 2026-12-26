bits 64
default rel

section .text
global terminal_write
global terminal_read

terminal_write:
    mov eax, 1          ; SYS_write
    syscall
    ret

terminal_read:
    xor eax, eax        ; SYS_read = 0
    syscall
    ret

section .note.GNU-stack noalloc noexec nowrite progbits
