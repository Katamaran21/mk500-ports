#ifndef MK500_LINUX_H
#define MK500_LINUX_H

/* Private ABI shared by the CE5 RAM loader and this Linux board port. */
#define MK500_RAM_BASE       0xA0000000u
#define MK500_RAM_SIZE       0x04000000u
#define MK500_LINUX_RAM_SIZE 0x03E00000u
#define MK500_ZIMAGE_PA      0xA0008000u
#define MK500_ATAGS_PA       0xA0000100u
#define MK500_MACHINE_ID     49005u /* Local ID, not an upstream allocation. */
#define MK500_LINUX_HANDOFF  0xA3E00000u
#define MK500_LINUX_DESC     0xA3E01000u
#define MK500_LINUX_FB       0xA3E10000u
#define MK500_LINUX_FB_BYTES (320u * 240u * 2u)
#define MK500_LINUX_MAGIC    0x4C354B4Du
#define MK500_LINUX_VERSION  1u

/* 32-bit little-endian words; the sum of all words, including checksum, is 0. */
struct mk500_linux_handoff {
    unsigned int magic, version, bytes, checksum;
    unsigned int cpuid, cccr, cken, reserved;
    unsigned int lccr[6];
    unsigned int width, height, stride, framebuffer, framebuffer_bytes;
    unsigned int flags;
};

#endif
