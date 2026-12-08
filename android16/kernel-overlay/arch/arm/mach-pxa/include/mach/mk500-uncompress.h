/* Visible decompressor output, no serial keyboard/cable required. GPL-2.0. */
#include <linux/mk500_linux.h>
#include <mach/mk500-font8x8.h>

static unsigned int mk500_decomp_x, mk500_decomp_y;

static inline void putc(char c)
{
    volatile unsigned short *fb = (volatile unsigned short *)MK500_LINUX_FB;
    unsigned int x, y, row;
    unsigned char bits;
    if (c == '\r') { mk500_decomp_x = 0; return; }
    if (c == '\n') { mk500_decomp_x = 0; mk500_decomp_y += 8; return; }
    if (mk500_decomp_x >= 320) { mk500_decomp_x = 0; mk500_decomp_y += 8; }
    if (mk500_decomp_y >= 232) {
        for (row = 0; row < 76800; row++) fb[row] = 0;
        mk500_decomp_y = 0;
    }
    for (y = 0; y < 8; y++) {
        bits = font8x8[(unsigned char)c * 8 + y];
        for (x = 0; x < 8; x++)
            fb[(mk500_decomp_y + y) * 320 + mk500_decomp_x + x] =
                (bits & (0x80 >> x)) ? 0xffff : 0;
    }
    mk500_decomp_x += 8;
}

static inline void flush(void) {}

static inline void arch_decomp_setup(void)
{
    volatile unsigned int *lcd = (volatile unsigned int *)0x44000000;
    volatile unsigned int *clock = (volatile unsigned int *)0x41300000;
    volatile unsigned int *desc = (volatile unsigned int *)MK500_LINUX_DESC;
    volatile unsigned short *fb = (volatile unsigned short *)MK500_LINUX_FB;
    volatile struct mk500_linux_handoff *h =
        (volatile struct mk500_linux_handoff *)MK500_LINUX_HANDOFF;
    unsigned int i;
    const char *title = "MK500 Linux 2.6.29 / SD boot\n";
    if (h->magic != MK500_LINUX_MAGIC) return;
    for (i = 0; i < 76800; i++) fb[i] = 0;
    clock[1] |= 1u << 16;
    lcd[0] = h->lccr[0] & ~1u;
    for (i = 1; i < 5; i++) lcd[i] = h->lccr[i];
    lcd[5] = 0x3f3f3f3f;
    desc[0] = MK500_LINUX_DESC; desc[1] = MK500_LINUX_FB;
    desc[2] = 0; desc[3] = MK500_LINUX_FB_BYTES;
    asm volatile ("mcr p15, 0, %0, c7, c10, 4" : : "r" (0) : "memory");
    lcd[0x200 / 4] = MK500_LINUX_DESC;
    lcd[0] = (h->lccr[0] & ~0x400u) | 0x00200079u;
    while (*title) putc(*title++);
}
#define arch_decomp_wdog()
