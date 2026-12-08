#ifndef MK500_HANDOFF_H
#define MK500_HANDOFF_H

#define MK500_RAM_PA             0xA0000000u
#define MK500_RAM_BYTES          0x04000000u
#define MK500_HANDOFF_PA         0xA000F000u
#define MK500_LCD_DESCRIPTOR_PA  0xA000F800u
#define MK500_FRAMEBUFFER_PA     0xA0020000u
#define MK500_FRAMEBUFFER_BYTES  (320u * 240u * 2u)
#define MK500_HANDOFF_MAGIC      0x36434B4Du
#define MK500_HANDOFF_VERSION    1u
#define MK500_HANDOFF_LCD        1u
#define MK500_HANDOFF_LAB        2u
#define MK500_SYSINTR_TOUCH      17u

/* All fields are 32-bit little-endian. The sum of all words must be zero. */
typedef struct MK500_HANDOFF {
    unsigned int magic, version, bytes, checksum, flags;
    unsigned int cpuId, cpuControl, clockCCCR, clockCKEN;
    unsigned int lccr[6];
    unsigned int width, height, stride, framebufferPA, framebufferBytes;
} MK500_HANDOFF;

#endif
