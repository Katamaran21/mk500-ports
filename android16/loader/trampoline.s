    AREA |.text|, CODE, READONLY
    CODE32
    EXPORT MK500ReadCpsr
    EXPORT MK500ReadCpu
    EXPORT MK500LinuxTrampolineBegin
    EXPORT MK500LinuxTrampolineEnd
    EXPORT MK500LinuxCopyMovesBegin
    EXPORT MK500LinuxCopyHandoff
    EXPORT MK500LinuxPhysicalFailure
    EXPORT MK500LinuxPhysicalHalt

MK500ReadCpsr
    mrs     r0, cpsr
    bx      lr

MK500ReadCpu
    mrs     r1, cpsr
    str     r1, [r0]
    mrc     p15, 0, r1, c0, c0, 0
    str     r1, [r0, #4]
    mrc     p15, 0, r1, c1, c0, 0
    str     r1, [r0, #8]
    mrc     p15, 0, r1, c2, c0, 0
    str     r1, [r0, #12]
    mrc     p15, 0, r1, c3, c0, 0
    str     r1, [r0, #16]
    mrc     p15, 0, r1, c13, c0, 0
    str     r1, [r0, #20]
    bx      lr

    ; This entire region is copied to uncached RAM. All references are local
    ; PC-relative constants or values supplied in the BOOT_ARGS structure.
    ALIGN 4
MK500LinuxTrampolineBegin
    stmdb   sp!, {r4-r11, lr}
    mrs     r11, cpsr
    orr     r1, r11, #0xC0
    msr     cpsr_c, r1
    mov     r7, r0
    mrc     p15, 0, r1, c2, c0, 0
    ldr     r2, =0xFFFFC000
    and     r1, r1, r2
    ldr     r2, [r7, #44]
    cmp     r1, r2
    bne     MK500LinuxBeforeBootReturn

    ; Snapshot the active CE5 page directory with interrupts disabled.
    ldr     r0, [r7, #40]
    ldr     r4, [r7, #52]
    mov     r1, r4
    mov     r2, #0x1000
MK500LinuxCopyL1
    ldr     r3, [r0], #4
    str     r3, [r1], #4
    subs    r2, r2, #1
    bne     MK500LinuxCopyL1

    ; Identity-map both possible MiB sections covering the 128-KiB block.
    ldr     r5, [r7, #16]
    mov     r2, r5, lsr #20
    mov     r3, r2, lsl #20
    orr     r3, r3, #0xC00
    orr     r3, r3, #2
    str     r3, [r4, r2, lsl #2]
    ldr     r1, =0x1FFFF
    add     r1, r5, r1
    mov     r2, r1, lsr #20
    mov     r3, r2, lsl #20
    orr     r3, r3, #0xC00
    orr     r3, r3, #2
    str     r3, [r4, r2, lsl #2]

    ldr     r8, [r7, #0]
    ldr     r9, [r7, #4]
    ldr     r10, [r7, #8]
    ldr     r11, [r7, #12]
    ldr     r6, [r7, #24]
    adr     r1, MK500LinuxPhysicalEntry
    adr     r2, MK500LinuxTrampolineBegin
    sub     r1, r1, r2
    add     r6, r6, r1
    ldr     r7, [r7, #56]
    mov     r0, #0
    mcr     p15, 0, r0, c7, c10, 4
    ldr     r1, [r4]
    mvn     r0, #0
    mcr     p15, 0, r0, c3, c0, 0
    mcr     p15, 0, r5, c2, c0, 0
    mov     r0, #0
    mcr     p15, 0, r0, c8, c7, 0
    mrc     p15, 0, r0, c2, c0, 0
    mov     r0, r0
    sub     pc, pc, #4
    bx      r6

MK500LinuxPhysicalEntry
    mrc     p15, 0, r0, c1, c0, 0
    bic     r0, r0, #5
    bic     r0, r0, #0x1000
    mcr     p15, 0, r0, c1, c0, 0
    mrc     p15, 0, r0, c2, c0, 0
    mov     r0, r0
    sub     pc, pc, #4
    mov     r0, #0
    mcr     p15, 0, r0, c7, c5, 0
    mcr     p15, 0, r0, c7, c6, 0
    mcr     p15, 0, r0, c8, c7, 0
    ; Drop the inherited CE5 FCSE process slot only after MMU is off.
    mcr     p15, 0, r0, c13, c0, 0
    mcr     p15, 0, r0, c7, c10, 4
    ; Linux ARM boot protocol: SVC, ARM, IRQ and FIQ masked.
    mov     r1, #0xD3
    msr     cpsr_c, r1
    ldr     sp, [r7, #28]

    ; Interrupts, PXA DMA, OHCI and LCD are stopped before overwriting CE5.
    ; No Flash address, SDRAM timing register or GPIO mux is written.
    ldr     r2, =0x40D00000
    str     r0, [r2, #4]
    str     r0, [r2, #0xA0]
    ldr     r2, =0x40000000
    mov     r1, #32
MK500LinuxStopDMA
    str     r0, [r2], #4
    subs    r1, r1, #1
    bne     MK500LinuxStopDMA
    ldr     r2, =0x4C000000
    str     r0, [r2, #4]
    mov     r1, #1
    str     r1, [r2, #8]
    ldr     r2, =0x44000000
    ldr     r1, [r2]
    bic     r1, r1, #1
    str     r1, [r2]
    mcr     p15, 0, r0, c7, c10, 4

    ; Each move copies one pinned page. A validated plan may save a page in
    ; scratch first to break a cycle when source pages overlap the destination.
MK500LinuxCopyMovesBegin
    ldr     r6, [r7, #60]
    ldr     r4, [r7, #64]
MK500LinuxNextPageMove
    cmp     r4, #0
    beq     MK500LinuxCopyHandoff
    ldmia   r6!, {r8, r9, lr}
    mov     r1, lr, lsr #2
MK500LinuxCopyImageWords
    cmp     r1, #0
    beq     MK500LinuxCopyImageTail
    ldr     r2, [r8], #4
    str     r2, [r9], #4
    subs    r1, r1, #1
    bne     MK500LinuxCopyImageWords
MK500LinuxCopyImageTail
    ands    r1, lr, #3
    beq     MK500LinuxPageMoveDone
MK500LinuxCopyImageBytes
    ldrb    r2, [r8], #1
    strb    r2, [r9], #1
    subs    r1, r1, #1
    bne     MK500LinuxCopyImageBytes
MK500LinuxPageMoveDone
    subs    r4, r4, #1
    bne     MK500LinuxNextPageMove
MK500LinuxCopyHandoff
    ldr     r8, [r7, #32]
    ldr     r9, =0xA3E00000
    mov     r1, #20
MK500LinuxHandoffWord
    ldr     r2, [r8], #4
    str     r2, [r9], #4
    subs    r1, r1, #1
    bne     MK500LinuxHandoffWord
    mov     r0, #0
    mcr     p15, 0, r0, c7, c10, 4

    ; ATAG list is copied only after all source pages have been consumed.
    ldr     r8, [r7, #68]
    ldr     r9, [r7, #72]
    ldr     r1, [r7, #36]
    mov     r1, r1, lsr #2
MK500LinuxAtagWord
    ldr     r2, [r8], #4
    str     r2, [r9], #4
    subs    r1, r1, #1
    bne     MK500LinuxAtagWord
    mov     r0, #0
    mcr     p15, 0, r0, c7, c10, 4

    ; Compare the physical destination after copying, while all caches are off.
    ldr     r8, [r7, #4]
    mov     r1, r10
    mov     r3, #0
MK500LinuxVerifyImage
    ldrb    r2, [r8], #1
    add     r3, r3, r2
    subs    r1, r1, #1
    bne     MK500LinuxVerifyImage
    ldr     r2, [r7, #48]
    cmp     r3, r2
    bne     MK500LinuxPhysicalFailure
    mov     r0, #0
    mcr     p15, 0, r0, c7, c5, 0
    ldr     r1, [r7, #76] ; private MK500 Linux machine ID
    ldr     r2, [r7, #72] ; physical ATAG list address
    mov     r3, #0
    bx      r11

MK500LinuxBeforeBootReturn
    mov     r0, #2
    msr     cpsr_c, r11
    ldmia   sp!, {r4-r11, lr}
    bx      lr

    ; A failed RAM copy is shown as a red panel. It cannot enter a bad kernel.
MK500LinuxPhysicalFailure
    ldr     r0, =0xA3E10000
    ldr     r1, =76800
    ldr     r2, =0xF800
MK500LinuxRedPixel
    strh    r2, [r0], #2
    subs    r1, r1, #1
    bne     MK500LinuxRedPixel
    ldr     r0, =0xA3E01000
    str     r0, [r0]
    ldr     r1, =0xA3E10000
    str     r1, [r0, #4]
    mov     r1, #0
    str     r1, [r0, #8]
    ldr     r1, =153600
    str     r1, [r0, #12]
    ldr     r2, =0xA3E00000
    ldr     r3, =0x44000000
    ldr     r1, [r2, #36]
    str     r1, [r3, #4]
    ldr     r1, [r2, #40]
    str     r1, [r3, #8]
    ldr     r1, [r2, #44]
    str     r1, [r3, #12]
    ldr     r1, [r2, #48]
    str     r1, [r3, #16]
    ldr     r1, =0x3F3F3F3F
    str     r1, [r3, #20]
    str     r0, [r3, #0x200]
    ldr     r1, [r2, #32]
    bic     r1, r1, #0x400
    ldr     r0, =0x00200079
    orr     r1, r1, r0
    str     r1, [r3]
MK500LinuxPhysicalHalt
    b       MK500LinuxPhysicalHalt
    LTORG
MK500LinuxTrampolineEnd
    END
