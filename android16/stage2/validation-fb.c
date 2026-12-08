/* Single-buffer RGB565 framebuffer for ARMv5 GUI tests; no MK500 MMIO.
 * SPDX-License-Identifier: GPL-2.0
 */
#include <linux/module.h>
#include <linux/fb.h>
#include <linux/mm.h>
#include <linux/io.h>

static struct fb_info *validation_fb;
static unsigned long framebuffer_pages;
static u32 palette[16];

static int check_var(struct fb_var_screeninfo *v, struct fb_info *info)
{
    if (v->xres!=320 || v->yres!=240 || v->bits_per_pixel!=16 ||
        v->xres_virtual!=320 || v->yres_virtual!=240 || v->xoffset || v->yoffset)
        return -EINVAL;
    v->red.offset=11;v->red.length=5;
    v->green.offset=5;v->green.length=6;
    v->blue.offset=0;v->blue.length=5;
    v->transp.offset=0;v->transp.length=0;
    return 0;
}

static int color(unsigned int index,unsigned int r,unsigned int g,
                 unsigned int b,unsigned int a,struct fb_info *info)
{
    if(index>=16) return -EINVAL;
    palette[index]=((r>>11)<<11)|((g>>10)<<5)|(b>>11);return 0;
}

static int map(struct fb_info *info,struct vm_area_struct *vma)
{
    unsigned long offset=vma->vm_pgoff<<PAGE_SHIFT;
    unsigned long bytes=vma->vm_end-vma->vm_start;
    if(offset>=PAGE_ALIGN(info->fix.smem_len) || bytes>PAGE_ALIGN(info->fix.smem_len)-offset)
        return -EINVAL;
    vma->vm_flags|=VM_RESERVED;
    return remap_pfn_range(vma,vma->vm_start,(virt_to_phys((void *)framebuffer_pages)+offset)>>PAGE_SHIFT,bytes,vma->vm_page_prot);
}

static struct fb_ops ops={.owner=THIS_MODULE,.fb_check_var=check_var,.fb_setcolreg=color,
    .fb_fillrect=cfb_fillrect,.fb_copyarea=cfb_copyarea,.fb_imageblit=cfb_imageblit,.fb_mmap=map};

static int __init start(void)
{
    struct fb_info *info;int result;
    framebuffer_pages=__get_free_pages(GFP_KERNEL|__GFP_ZERO,get_order(153600));
    if(!framebuffer_pages) return -ENOMEM;
    info=framebuffer_alloc(0,NULL);if(!info) return -ENOMEM;
    strlcpy(info->fix.id,"mk500-gui-test",sizeof(info->fix.id));
    info->fix.smem_start=virt_to_phys((void *)framebuffer_pages);
    info->fix.smem_len=153600;info->fix.line_length=640;
    info->fix.type=FB_TYPE_PACKED_PIXELS;info->fix.visual=FB_VISUAL_TRUECOLOR;
    info->fix.accel=FB_ACCEL_NONE;
    info->var.xres=info->var.xres_virtual=320;info->var.yres=info->var.yres_virtual=240;
    info->var.bits_per_pixel=16;info->var.width=info->var.height=-1;
    info->var.pixclock=96154;info->var.left_margin=65;info->var.right_margin=20;
    info->var.upper_margin=17;info->var.lower_margin=4;info->var.hsync_len=2;info->var.vsync_len=1;
    check_var(&info->var,info);info->screen_base=(void __iomem *)framebuffer_pages;
    info->pseudo_palette=palette;info->fbops=&ops;info->flags=FBINFO_DEFAULT;
    result=fb_alloc_cmap(&info->cmap,16,0);if(result) return result;
    result=register_framebuffer(info);if(result) return result;
    validation_fb=info;
    pr_info("GUI validation: 320x240 RGB565, single buffer, finite pixclock; no MK500 hardware emulation\n");
    return 0;
}
static void __exit finish(void)
{if(validation_fb) {unregister_framebuffer(validation_fb);fb_dealloc_cmap(&validation_fb->cmap);framebuffer_release(validation_fb);} if(framebuffer_pages) free_pages(framebuffer_pages,get_order(153600));}
module_init(start);module_exit(finish);MODULE_LICENSE("GPL");
