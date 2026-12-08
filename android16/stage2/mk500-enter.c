/* One physical Enter key, using the hardware-confirmed CE6 direct-key setup.
 * SPDX-License-Identifier: GPL-2.0 */
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/input.h>
#include <linux/interrupt.h>
#include <linux/workqueue.h>
#include <linux/gpio.h>
#include <linux/io.h>
#include <linux/slab.h>

#define MK500_ENTER_READ(base, offset) readl((void __iomem *)((char *)(base) + (offset)))
#define MK500_ENTER_WRITE(base, offset, value) writel((value), (void __iomem *)((char *)(base) + (offset)))
#include "mk500-enter.h"

struct mk500_enter {
    struct input_dev *input;
    struct delayed_work work;
    void __iomem *keypad, *gpio, *clocks;
    struct mk500_enter_state state;
    bool stopping;
    unsigned int presses, releases;
};

static void mk500_enter_poll(struct work_struct *work)
{
    struct mk500_enter *p = container_of(work, struct mk500_enter, work.work);
    int edge;
    if (p->stopping) return;
    edge = mk500_enter_step(&p->state, readl(p->keypad + 8), jiffies_to_msecs(jiffies));
    if (edge >= 0) {
        input_report_key(p->input, KEY_ENTER, edge);
        input_sync(p->input);
        if (edge) p->presses++; else p->releases++;
        if (p->presses <= 16)
            dev_info(p->input->dev.parent, "Enter %s; presses=%u releases=%u\n",
                     edge ? "DOWN" : "UP", p->presses, p->releases);
    }
    if (!p->stopping) schedule_delayed_work(&p->work, msecs_to_jiffies(10));
}

static int __devinit mk500_enter_probe(struct platform_device *pdev)
{
    struct mk500_enter *p;
    int rc;
    unsigned long flags;
    p = kzalloc(sizeof(*p), GFP_KERNEL);
    if (!p) return -ENOMEM;
    rc = gpio_request(99, "mk500-enter");
    if (rc) { kfree(p); return rc; }
    p->keypad = ioremap(0x41500000, 4096);
    p->gpio = ioremap(0x40e00000, 4096);
    p->clocks = ioremap(0x41300000, 4096);
    if (!p->keypad || !p->gpio || !p->clocks) { rc = -ENOMEM; goto fail; }
    /* This PXA270 is uniprocessor. Match PXA clock RMW serialization so
     * an MMC/AC97 interrupt cannot lose another CKEN bit during setup. */
    local_irq_save(flags);
    mk500_enter_configure(p->keypad, p->gpio, p->clocks);
    local_irq_restore(flags);
    p->input = input_allocate_device();
    if (!p->input) { rc = -ENOMEM; goto fail; }
    p->input->name = MK500_ENTER_INPUT_NAME;
    p->input->phys = "mk500/keypad/input0";
    p->input->id.bustype = BUS_HOST;
    p->input->dev.parent = &pdev->dev;
    __set_bit(EV_KEY, p->input->evbit);
    __set_bit(KEY_ENTER, p->input->keybit);
    rc = input_register_device(p->input);
    if (rc) { input_free_device(p->input); goto fail; }
    platform_set_drvdata(pdev, p);
    INIT_DELAYED_WORK(&p->work, mk500_enter_poll);
    schedule_delayed_work(&p->work, msecs_to_jiffies(10));
    dev_info(&pdev->dev, "GPIO99 DKIN7 -> KEY_ENTER; poll 10ms, both edges debounce 20ms; direct IRQ disabled\n");
    return 0;
fail:
    if (p->keypad) { writel(0, p->keypad); iounmap(p->keypad); }
    if (p->gpio) iounmap(p->gpio);
    if (p->clocks) iounmap(p->clocks);
    gpio_free(99); kfree(p);
    return rc;
}

static int __devexit mk500_enter_remove(struct platform_device *pdev)
{
    struct mk500_enter *p = platform_get_drvdata(pdev);
    p->stopping = true;
    cancel_delayed_work_sync(&p->work);
    if (p->state.down) { input_report_key(p->input, KEY_ENTER, 0); input_sync(p->input); }
    input_unregister_device(p->input);
    writel(0, p->keypad);
    iounmap(p->keypad); iounmap(p->gpio); iounmap(p->clocks);
    gpio_free(99); kfree(p);
    return 0;
}

static struct platform_driver mk500_enter_driver = {
    .probe = mk500_enter_probe, .remove = __devexit_p(mk500_enter_remove),
    .driver = { .name = "mk500-enter", .owner = THIS_MODULE },
};
static int __init mk500_enter_init(void) { return platform_driver_register(&mk500_enter_driver); }
module_init(mk500_enter_init);
MODULE_LICENSE("GPL");
