/* Fixed 320x240 RGB565 framebuffer retaining hardware-confirmed CE5 timings.
 * SPDX-License-Identifier: GPL-2.0
 * The top 2 MiB is excluded from Linux RAM by the loader's ATAG_MEM.
 */
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/fb.h>
#include <linux/mm.h>
#include <linux/io.h>
#include <linux/delay.h>
#include <linux/mk500_linux.h>

struct mk500fb {
    void __iomem *lcd, *clock, *descriptor;
    struct mk500_linux_handoff hw;
    u32 pseudo_palette[16];
};

static int mk500fb_check_var(struct fb_var_screeninfo *v, struct fb_info *info)
{
    if (v->xres != 320 || v->yres != 240 || v->bits_per_pixel != 16 ||
        v->xres_virtual != 320 || v->yres_virtual != 240 ||
        v->xoffset || v->yoffset) return -EINVAL;
    v->red.offset = 11; v->red.length = 5; v->red.msb_right = 0;
    v->green.offset = 5; v->green.length = 6; v->green.msb_right = 0;
    v->blue.offset = 0; v->blue.length = 5; v->blue.msb_right = 0;
    v->transp.offset = v->transp.length = v->transp.msb_right = 0;
    return 0;
}

static int mk500fb_color(unsigned int n, unsigned int r, unsigned int g,
                       unsigned int b, unsigned int t, struct fb_info *info)
{
    struct mk500fb *p = info->par;
    if (n >= 16) return -EINVAL;
    p->pseudo_palette[n] = ((r >> 11) << 11) | ((g >> 10) << 5) | (b >> 11);
    return 0;
}

static void mk500fb_start(struct fb_info *info)
{
    struct mk500fb *p = info->par;
    u32 lccr0 = p->hw.lccr[0];
    unsigned int i;
    writel(readl(p->clock + 4) | (1u << 16), p->clock + 4);
    writel(lccr0 & ~1u, p->lcd);
    for (i = 1; i < 5; i++) writel(p->hw.lccr[i], p->lcd + i * 4);
    /* Mask DMA completion/underrun interrupts on every LCD channel. */
    writel(0x3f3f3f3f, p->lcd + 20);
    writel(MK500_LINUX_DESC, p->descriptor);
    writel(MK500_LINUX_FB, p->descriptor + 4);
    writel(0, p->descriptor + 8);
    writel(MK500_LINUX_FB_BYTES, p->descriptor + 12);
    wmb();
    writel(MK500_LINUX_DESC, p->lcd + 0x200);
    writel((lccr0 & ~0x400u) | 0x00200079u, p->lcd);
}

static int mk500fb_blank(int blank, struct fb_info *info)
{
    struct mk500fb *p = info->par;
    /* Retain board power/backlight pins; no unverified power sequencing. */
    if (blank == FB_BLANK_UNBLANK) mk500fb_start(info);
    else writel(readl(p->lcd) & ~1u, p->lcd);
    return 0;
}

static int mk500fb_mmap(struct fb_info *info, struct vm_area_struct *vma)
{
    unsigned long off = vma->vm_pgoff << PAGE_SHIFT;
    unsigned long bytes = vma->vm_end - vma->vm_start;
    if (off >= PAGE_ALIGN(info->fix.smem_len) ||
        bytes > PAGE_ALIGN(info->fix.smem_len) - off) return -EINVAL;
    vma->vm_flags |= VM_IO | VM_RESERVED;
    vma->vm_page_prot = pgprot_noncached(vma->vm_page_prot);
    return remap_pfn_range(vma, vma->vm_start,
                          (MK500_LINUX_FB + off) >> PAGE_SHIFT,
                          bytes, vma->vm_page_prot);
}

static struct fb_ops mk500fb_ops = {
    .owner = THIS_MODULE, .fb_check_var = mk500fb_check_var,
    .fb_setcolreg = mk500fb_color, .fb_blank = mk500fb_blank,
    .fb_fillrect = cfb_fillrect, .fb_copyarea = cfb_copyarea,
    .fb_imageblit = cfb_imageblit, .fb_mmap = mk500fb_mmap,
};

static int __devinit mk500fb_probe(struct platform_device *pdev)
{
    struct fb_info *info;
    struct mk500fb *p;
    void __iomem *handoff;
    u32 sum = 0;
    unsigned int i;
    int rc = -EINVAL;
    info = framebuffer_alloc(sizeof(*p), &pdev->dev);
    if (!info) return -ENOMEM;
    p = info->par;
    handoff = ioremap(MK500_LINUX_HANDOFF, 4096);
    if (!handoff) { rc = -ENOMEM; goto fail; }
    memcpy_fromio(&p->hw, handoff, sizeof(p->hw));
    iounmap(handoff);
    for (i = 0; i < sizeof(p->hw) / 4; i++) sum += ((u32 *)&p->hw)[i];
    if (sum || p->hw.magic != MK500_LINUX_MAGIC ||
        p->hw.version != MK500_LINUX_VERSION || p->hw.bytes != sizeof(p->hw) ||
        p->hw.width != 320 || p->hw.height != 240 || p->hw.stride != 640 ||
        p->hw.framebuffer != MK500_LINUX_FB ||
        p->hw.framebuffer_bytes != MK500_LINUX_FB_BYTES ||
        (p->hw.lccr[1] & 1023) != 319 || (p->hw.lccr[2] & 1023) != 239 ||
        ((p->hw.lccr[3] >> 24) & 7) != 4) {
        dev_err(&pdev->dev, "Invalid CE5 LCD handoff; refusing panel reconfiguration\n");
        goto fail;
    }
    p->lcd = ioremap(0x44000000, 4096);
    p->clock = ioremap(0x41300000, 4096);
    p->descriptor = ioremap(MK500_LINUX_DESC, 4096);
    info->screen_base = ioremap(MK500_LINUX_FB, PAGE_ALIGN(MK500_LINUX_FB_BYTES));
    if (!p->lcd || !p->clock || !p->descriptor || !info->screen_base) {
        rc = -ENOMEM; goto fail;
    }
    strlcpy(info->fix.id, "mk500", sizeof(info->fix.id));
    info->fix.smem_start = MK500_LINUX_FB;
    info->fix.smem_len = MK500_LINUX_FB_BYTES;
    info->fix.type = FB_TYPE_PACKED_PIXELS;
    info->fix.visual = FB_VISUAL_TRUECOLOR;
    info->fix.line_length = 640;
    info->fix.accel = FB_ACCEL_NONE;
    info->var.xres = info->var.xres_virtual = 320;
    info->var.yres = info->var.yres_virtual = 240;
    info->var.bits_per_pixel = 16;
    info->var.activate = FB_ACTIVATE_NOW;
    info->var.width = info->var.height = -1;
    mk500fb_check_var(&info->var, info);
    info->fbops = &mk500fb_ops;
    info->pseudo_palette = p->pseudo_palette;
    info->flags = FBINFO_DEFAULT;
    memset_io(info->screen_base, 0, MK500_LINUX_FB_BYTES);
    rc = fb_alloc_cmap(&info->cmap, 16, 0);
    if (rc) goto fail;
    mk500fb_start(info);
    rc = register_framebuffer(info);
    if (rc) { fb_dealloc_cmap(&info->cmap); goto fail; }
    platform_set_drvdata(pdev, info);
    dev_info(&pdev->dev, "fb%d: 320x240 RGB565, inherited CE5 timings, RAM A3E10000\n", info->node);
    return 0;
fail:
    if (info->screen_base) iounmap(info->screen_base);
    if (p->descriptor) iounmap(p->descriptor);
    if (p->clock) iounmap(p->clock);
    if (p->lcd) iounmap(p->lcd);
    framebuffer_release(info);
    return rc;
}

static int __devexit mk500fb_remove(struct platform_device *pdev)
{
    struct fb_info *info = platform_get_drvdata(pdev);
    struct mk500fb *p = info->par;
    unregister_framebuffer(info);
    fb_dealloc_cmap(&info->cmap);
    iounmap(info->screen_base); iounmap(p->descriptor);
    iounmap(p->clock); iounmap(p->lcd);
    framebuffer_release(info);
    return 0;
}

static struct platform_driver mk500fb_driver = {
    .probe = mk500fb_probe, .remove = __devexit_p(mk500fb_remove),
    .driver = { .name = "mk500-fb", .owner = THIS_MODULE },
};
static int __init mk500fb_init(void) { return platform_driver_register(&mk500fb_driver); }
module_init(mk500fb_init);
MODULE_LICENSE("GPL");
