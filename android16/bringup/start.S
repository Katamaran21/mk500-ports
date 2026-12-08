    .text
    .global _start
    .type _start, %function
_start:
    mov r0, sp
    bl init_main
1:  b 1b
