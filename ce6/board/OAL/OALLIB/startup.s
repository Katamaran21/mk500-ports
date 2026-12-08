; MK500 RAM handoff. Use the CE 6 kxarm macros and KernelStart contract.
; SDRAM, GPIO mux and CPU clock rates are inherited from the running CE 5.
; The caller must clean caches before disabling the MMU and branching here.
    INCLUDE kxarm.h
    IMPORT KernelStart
    IMPORT CacheBufferFlag
    IMPORT MK500KernelAbort
    IMPORT MK500TraceAbort
    STARTUPTEXT

    LEAF_ENTRY StartUp
    mov     r1, #0xD3
    msr     cpsr_c, r1
    mrc     p15, 0, r1, c1, c0, 0
    bic     r1, r1, #0x00000005
    bic     r1, r1, #0x00001000
    mcr     p15, 0, r1, c1, c0, 0
    mov     r1, #0
    mcr     p15, 0, r1, c7, c5, 0
    mcr     p15, 0, r1, c7, c6, 0
    mcr     p15, 0, r1, c8, c7, 0
    ; CE5 leaves a nonzero FCSE PID for its 32 MiB process slots.
    ; CE6 uses a flat user address space: reset the PID before enabling MMU.
    mcr     p15, 0, r1, c13, c0, 0

    ; Stop interrupt delivery and inherited timer matches, preserving OSCR.
    ldr     r2, =0x40D00000
    str     r1, [r2, #0x04]
    str     r1, [r2, #0x08]
    str     r1, [r2, #0xA0]
    str     r1, [r2, #0xA4]
    ldr     r2, =0x40A00000
    str     r1, [r2, #0x1C]
    ldr     r1, =0x00000FFF
    str     r1, [r2, #0x14]

    adr     r0, g_oalAddressTable
    mov     r11, r0
    b       KernelStart
    ENTRY_END
    LTORG

    EXPORT g_oalAddressTable[DATA]
    ALIGN
g_oalAddressTable
    DCD 0x8C000000, 0xA0000000, 64
    DCD 0x86000000, 0xE0000000, 1
    DCD 0x85D00000, 0x5C000000, 1
    DCD 0x85E00000, 0x58000000, 1
    DCD 0x85F00000, 0x4C000000, 1
    DCD 0x86100000, 0x48000000, 1
    DCD 0x87F00000, 0x44000000, 1
    DCD 0x86200000, 0x40000000, 29
    ; Flash is deliberately absent from this experimental kernel's map.
    DCD 0, 0, 0

    TEXTAREA
    LEAF_ENTRY MK500CpuIdle
    mov     r0, #1
    mcr     p14, 0, r0, c7, c0, 0
    bx      lr
    ENTRY_END

    ; Read-only diagnostics for early MMU/vector setup.
    LEAF_ENTRY MK500ReadCpuState
    mrc     p15, 0, r1, c0, c0, 0
    str     r1, [r0, #0]
    mrc     p15, 0, r1, c1, c0, 0
    str     r1, [r0, #4]
    mrc     p15, 0, r1, c2, c0, 0
    str     r1, [r0, #8]
    mrc     p15, 0, r1, c3, c0, 0
    str     r1, [r0, #12]
    mrc     p15, 0, r1, c13, c0, 0
    str     r1, [r0, #16]
    bx      lr
    ENTRY_END

    ; The common PXA implementation drains through VA A0000000 (Mainstone).
    ; MK500's uncached SDRAM alias is AC000000. Keep this BSP override local.
    LEAF_ENTRY XScaleFlushDCache
    ; CacheRangeFlush can run in a preemptible thread, not just in KCall.
    ; Protect the buffer selection and the complete eviction/drain sequence.
    mrs     r3, cpsr
    orr     r12, r3, #0xC0
    msr     cpsr_c, r12
    stmdb   sp!, {r3, r4}
    ldr     r4, =CacheBufferFlag
    ldr     r3, [r4]
    tst     r3, #1
    addne   r2, r2, #0x8000
    eor     r3, r3, #1
    str     r3, [r4]
MK500EvictLine
    mcr     p15, 0, r2, c7, c2, 5
    add     r2, r2, r1
    subs    r0, r0, #1
    bne     MK500EvictLine
    mov     r0, #0
    ; Allocation already evicts the old lines with writeback. A global
    ; invalidate here would drop any dirty line refilled by an interrupt.
    mcr     p15, 0, r0, c7, c10, 4
    ldr     r2, =0xAC000000
    ldr     r1, [r2]
    ldmia   sp!, {r3, r4}
    msr     cpsr_c, r3
    bx      lr
    ENTRY_END

    LEAF_ENTRY XScaleDrainWriteBuffer
    mov     r0, #0
    mcr     p15, 0, r0, c7, c10, 4
    ldr     r2, =0xAC000000
    ldr     r1, [r2]
    bx      lr
    ENTRY_END

    LEAF_ENTRY XScaleCleanDCacheLines
MK500CleanLine
    mcr     p15, 0, r0, c7, c10, 1
    add     r0, r0, r2
    subs    r1, r1, r2
    bgt     MK500CleanLine
    b       XScaleDrainWriteBuffer
    ENTRY_END

    LEAF_ENTRY XScaleFlushDCacheLines
    mrs     r3, cpsr
    stmdb   sp!, {r3, lr}
    orr     r3, r3, #0xC0
    msr     cpsr_c, r3
MK500FlushLine
    mcr     p15, 0, r0, c7, c10, 1
    mcr     p15, 0, r0, c7, c6, 1
    add     r0, r0, r2
    subs    r1, r1, r2
    bgt     MK500FlushLine
    bl      XScaleDrainWriteBuffer
    ldmia   sp!, {r3, lr}
    msr     cpsr_c, r3
    bx      lr
    ENTRY_END

    LEAF_ENTRY MK500AbortTrace
    sub     sp, sp, #4
    stmdb   sp!, {r0-r12, lr}
    mov     r0, sp
    mrc     p15, 0, r1, c6, c0, 0
    mrs     r2, spsr
    bl      MK500TraceAbort
    ldr     r0, =MK500KernelAbort
    ldr     r0, [r0]
    str     r0, [sp, #56]
    ldmia   sp!, {r0-r12, lr, pc}
    ENTRY_END

    LEAF_ENTRY MK500ReadFaultOrigin
    mrs     r2, cpsr
    mrs     r1, spsr
    and     r1, r1, #0x1F
    cmp     r1, #0x10
    moveq   r1, #0x1F
    orr     r1, r1, #0xC0
    msr     cpsr_c, r1
    mov     r1, sp
    mov     r3, lr
    msr     cpsr_c, r2
    str     r1, [r0]
    str     r3, [r0, #4]
    bx      lr
    ENTRY_END
    END
