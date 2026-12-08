/* MK500 WM9713 touch, based on the hardware-confirmed CE6 register sequence.
 * SPDX-License-Identifier: GPL-2.0
 * No codec cold reset, pin changes for AC-link, or internal storage access.
 */
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/input.h>
#include <linux/workqueue.h>
#include <linux/gpio.h>
#include <linux/io.h>
#include <linux/slab.h>

#define SDONE (1u << 18)
#define CDONE (1u << 19)
#define RDCS  (1u << 15)
#define DIG1  0x74
#define DIG2  0x76
#define DIG3  0x78

struct mk500ts {
    struct input_dev *input;
    struct delayed_work work;
    void __iomem *ac97, *timer, *clock;
    u16 dig1, dig2;
    bool down, stopping;
    unsigned int errors, bad_samples, logged_presses;
};

static bool elapsed(struct mk500ts *p, u32 start)
{
    return (u32)(readl(p->timer + 0x10) - start) >= 16250;
}

static bool wait_status(struct mk500ts *p, u32 mask)
{
    u32 start = readl(p->timer + 0x10), budget = 200000;
    while (!(readl(p->ac97 + 0x1c) & mask))
        if (!--budget || elapsed(p, start)) return false;
    return true;
}

static bool reserve_codec(struct mk500ts *p)
{
    u32 start = readl(p->timer + 0x10), budget = 200000;
    while (readl(p->ac97 + 0x20) & 1)
        if (!--budget || elapsed(p, start)) return false;
    return true;
}

static bool codec_read(struct mk500ts *p, unsigned int reg, u16 *value)
{
    void __iomem *addr = p->ac97 + 0x200 + (reg << 1);
    if (!reserve_codec(p)) goto fail;
    writel(SDONE | RDCS, p->ac97 + 0x1c);
    readl(addr);
    if (!wait_status(p, SDONE)) goto fail;
    writel(SDONE, p->ac97 + 0x1c);
    *value = readl(addr);
    if (!wait_status(p, SDONE) || (readl(p->ac97 + 0x1c) & RDCS)) goto fail;
    writel(SDONE | CDONE, p->ac97 + 0x1c);
    return true;
fail:
    writel(0, p->ac97 + 0x20);
    return false;
}

static bool codec_write(struct mk500ts *p, unsigned int reg, u16 value)
{
    if (!reserve_codec(p)) goto fail;
    writel(CDONE, p->ac97 + 0x1c);
    writel(value, p->ac97 + 0x200 + (reg << 1));
    if (!wait_status(p, CDONE)) goto fail;
    writel(CDONE, p->ac97 + 0x1c);
    return true;
fail:
    writel(0, p->ac97 + 0x20);
    return false;
}

static bool codec_update(struct mk500ts *p, unsigned int reg, u16 mask, u16 value)
{
    u16 old;
    return codec_read(p, reg, &old) && codec_write(p, reg, (old & ~mask) | (value & mask));
}

static bool convert(struct mk500ts *p, unsigned int channel, u16 tag, u16 *sample)
{
    u32 start = readl(p->timer + 0x10), budget = 4000;
    u16 state;
    if (!codec_write(p, DIG2, p->dig2 | (channel == 2 ? 0x20 : 0)) ||
        !codec_write(p, DIG1, p->dig1 | 0x200 | channel)) return false;
    do {
        if (!codec_read(p, DIG1, &state)) return false;
        if (!(state & 0x200))
            return codec_read(p, 0x7a, sample) && (*sample & 0x7000) == tag;
    } while (--budget && !elapsed(p, start));
    return false;
}

static int median(int a, int b, int c)
{
    int t;
    if (a > b) { t = a; a = b; b = t; }
    if (b > c) { t = b; b = c; c = t; }
    return a > b ? a : b;
}

static void pen_up(struct mk500ts *p)
{
    if (p->down) {
        input_report_key(p->input, BTN_TOUCH, 0);
        input_report_abs(p->input, ABS_PRESSURE, 0);
        input_sync(p->input);
    }
    p->down = false;
    p->bad_samples = 0;
}

static void mk500ts_poll(struct work_struct *work)
{
    struct mk500ts *p = container_of(work, struct mk500ts, work.work);
    int x[3], y[3], i, raw_x, raw_y;
    u16 sx, sy;
    if (p->stopping) return;
    if (gpio_get_value(101)) { pen_up(p); goto next; }
    for (i = 0; i < 3; i++) {
        if (!convert(p, 2, 0x1000, &sx) || !convert(p, 4, 0x2000, &sy)) {
            if (++p->errors <= 3) printk(KERN_WARNING "MK500 touch: ADC timeout/tag error %u\n", p->errors);
            /* Release a stale press after bounded consecutive failures. */
            if (++p->bad_samples >= 5 || gpio_get_value(101)) pen_up(p);
            goto next;
        }
        if (!(sx & 0x8000) || !(sy & 0x8000) || gpio_get_value(101)) {
            pen_up(p); goto next;
        }
        x[i] = sx & 4095; y[i] = sy & 4095;
    }
    p->bad_samples = 0;
    raw_x = median(x[0], x[1], x[2]); raw_y = median(y[0], y[1], y[2]);
    if (!p->down && p->logged_presses < 5) {
        p->logged_presses++;
        printk(KERN_INFO "MK500 touch: ADC DOWN raw_x=%d raw_y=%d sample_x=%04x sample_y=%04x\n",
               raw_x, raw_y, sx, sy);
    }
    input_report_abs(p->input, ABS_X, raw_x);
    input_report_abs(p->input, ABS_Y, raw_y);
    input_report_abs(p->input, ABS_PRESSURE, 1);
    input_report_key(p->input, BTN_TOUCH, 1);
    input_sync(p->input);
    p->down = true;
next:
    if (!p->stopping) schedule_delayed_work(&p->work, msecs_to_jiffies(20));
}

static int __devinit mk500ts_probe(struct platform_device *pdev)
{
    struct mk500ts *p;
    u16 v1, v2, rev, dig3;
    int rc;
    p = kzalloc(sizeof(*p), GFP_KERNEL);
    if (!p) return -ENOMEM;
    rc = gpio_request(101, "mk500-pen");
    if (rc) { kfree(p); return rc; }
    rc = gpio_direction_input(101);
    if (rc) goto fail;
    p->ac97 = ioremap(0x40500000, 4096);
    p->timer = ioremap(0x40a00000, 4096);
    p->clock = ioremap(0x41300000, 4096);
    if (!p->ac97 || !p->timer || !p->clock) { rc = -ENOMEM; goto fail; }
    writel(readl(p->clock + 4) | 4, p->clock + 4);
    /* Keep COLD_RST set, clear LINK_OFF and completion IRQ enables.
     * Completion status is polled; no AC97 interrupt handler is installed. */
    writel((readl(p->ac97 + 0x0c) | 2) & ~(8u | SDONE | CDONE), p->ac97 + 0x0c);
    writel(0, p->ac97 + 0x20);
    rc = -ENODEV;
    if (!wait_status(p, 1u << 8) || !codec_read(p, 0x7c, &v1) ||
        !codec_read(p, 0x7e, &v2) || v1 != 0x574d || v2 != 0x4c13 ||
        !codec_read(p, 0x5a, &rev)) goto fail;
    if (!(rev & 0x1c) && (!codec_update(p, 0x5c, 0x80, 0) ||
        !codec_update(p, 0x68, 4, 4))) goto fail;
    if (!codec_read(p, DIG1, &p->dig1) || !codec_read(p, DIG2, &p->dig2) ||
        !codec_read(p, DIG3, &dig3)) goto fail;
    p->dig1 &= ~0x03ff; p->dig2 &= ~0x00f8;
    dig3 = (dig3 & ~0x0a00) | 0xc000;
    if (!(dig3 & 0x3f)) dig3 |= 8;
    if (!codec_update(p, 0x3c, 0x8000, 0) || !codec_write(p, DIG1, p->dig1) ||
        !codec_write(p, DIG2, p->dig2) || !codec_write(p, DIG3, dig3)) goto fail;
    p->input = input_allocate_device();
    if (!p->input) { rc = -ENOMEM; goto fail; }
    p->input->name = "MK500 WM9713 touchscreen";
    p->input->phys = "mk500/ac97/input0";
    p->input->id.bustype = BUS_HOST;
    p->input->dev.parent = &pdev->dev;
    __set_bit(EV_KEY, p->input->evbit);
    __set_bit(BTN_TOUCH, p->input->keybit);
    /* Linux 2.6.29 input_set_abs_params sets absbit, but not EV_ABS.
     * Without this type bit input_event silently drops X/Y/pressure. */
    __set_bit(EV_ABS, p->input->evbit);
    input_set_abs_params(p->input, ABS_X, 0, 4095, 0, 0);
    input_set_abs_params(p->input, ABS_Y, 0, 4095, 0, 0);
    input_set_abs_params(p->input, ABS_PRESSURE, 0, 1, 0, 0);
    rc = input_register_device(p->input);
    if (rc) { input_free_device(p->input); p->input = NULL; goto fail; }
    platform_set_drvdata(pdev, p);
    INIT_DELAYED_WORK(&p->work, mk500ts_poll);
    schedule_delayed_work(&p->work, msecs_to_jiffies(20));
    dev_info(&pdev->dev, "WM9713 revision %u, GPIO101, single-touch polling, 50Hz; EV_KEY/EV_ABS enabled\n", (rev & 0x1c) >> 2);
    return 0;
fail:
    dev_err(&pdev->dev, "Touch initialization failed: %d\n", rc);
    if (p->clock) iounmap(p->clock);
    if (p->timer) iounmap(p->timer);
    if (p->ac97) iounmap(p->ac97);
    gpio_free(101); kfree(p);
    return rc;
}

static int __devexit mk500ts_remove(struct platform_device *pdev)
{
    struct mk500ts *p = platform_get_drvdata(pdev);
    p->stopping = true;
    cancel_delayed_work_sync(&p->work);
    pen_up(p);
    input_unregister_device(p->input);
    iounmap(p->clock); iounmap(p->timer); iounmap(p->ac97);
    gpio_free(101); kfree(p);
    return 0;
}
static struct platform_driver mk500ts_driver = {
    .probe = mk500ts_probe, .remove = __devexit_p(mk500ts_remove),
    .driver = { .name = "mk500-touch", .owner = THIS_MODULE },
};
static int __init mk500ts_init(void) { return platform_driver_register(&mk500ts_driver); }
module_init(mk500ts_init);
MODULE_LICENSE("GPL");
