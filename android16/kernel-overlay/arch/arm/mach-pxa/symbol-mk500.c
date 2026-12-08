/* Symbol MK500 / PXA270, booted from the factory CE5 session.
 * SPDX-License-Identifier: GPL-2.0
 * Never register internal Flash, NAND, MTD, or a factory firmware partition.
 */
#include <linux/init.h>
#include <linux/platform_device.h>
#include <linux/gpio.h>
#include <linux/interrupt.h>
#include <linux/delay.h>
#include <linux/mk500_linux.h>
#include <asm/mach/arch.h>
#include <asm/mach-types.h>
#include <mach/mfp-pxa27x.h>
#include <mach/mmc.h>
#include "generic.h"

static unsigned long mk500_sd_pins[] __initdata = {
    GPIO32_MMC_CLK, GPIO112_MMC_CMD, GPIO92_MMC_DAT_0,
    GPIO109_MMC_DAT_1, GPIO110_MMC_DAT_2, GPIO111_MMC_DAT_3,
    MFP_CFG_IN(GPIO37, AF0),
    MFP_CFG_OUT(GPIO23, AF0, DRIVE_HIGH),
    MFP_CFG_OUT(GPIO24, AF0, DRIVE_HIGH),
    MFP_CFG_OUT(GPIO25, AF0, DRIVE_HIGH),
    MFP_CFG_IN(GPIO101, AF0),
};

static int mk500_mci_init(struct device *dev, irq_handler_t handler, void *data)
{
    int rc;
    rc = gpio_request(37, "mk500-sd-present");
    if (rc) return rc;
    rc = gpio_direction_input(37);
    if (!rc)
        rc = request_irq(gpio_to_irq(37), handler,
                         IRQF_TRIGGER_RISING | IRQF_TRIGGER_FALLING,
                         "mk500-sd-present", data);
    if (rc) gpio_free(37);
    return rc;
}

static void mk500_mci_exit(struct device *dev, void *data)
{
    free_irq(gpio_to_irq(37), data);
    gpio_free(37);
}

static void mk500_mci_power(struct device *dev, unsigned int vdd)
{
    gpio_set_value(25, 1); /* Select physical socket 1, never the WLAN socket. */
    gpio_set_value(23, !!vdd);
    gpio_set_value(24, !!vdd);
    if (vdd) mdelay(20);
}

static int mk500_mci_readonly(struct device *dev) { return 0; }

static struct pxamci_platform_data mk500_mci_data = {
    .ocr_mask = MMC_VDD_32_33 | MMC_VDD_33_34,
    .detect_delay = 40 * HZ / 1000,
    .init = mk500_mci_init,
    .exit = mk500_mci_exit,
    .setpower = mk500_mci_power,
    .get_ro = mk500_mci_readonly,
};

static struct platform_device mk500_fb = { .name = "mk500-fb", .id = -1 };
static struct platform_device mk500_touch = { .name = "mk500-touch", .id = -1 };

static void __init mk500_init(void)
{
    int rc;
    pxa2xx_mfp_config(mk500_sd_pins, ARRAY_SIZE(mk500_sd_pins));
    rc = gpio_request(23, "mk500-sd-power-a");
    if (!rc) rc = gpio_direction_output(23, 1);
    if (!rc) rc = gpio_request(24, "mk500-sd-power-b");
    if (!rc) rc = gpio_direction_output(24, 1);
    if (!rc) rc = gpio_request(25, "mk500-sd-socket-select");
    if (!rc) rc = gpio_direction_output(25, 1);
    if (!rc) pxa_set_mci_info(&mk500_mci_data);
    else pr_err("MK500: SD GPIO initialization failed: %d\n", rc);
    platform_device_register(&mk500_fb);
    platform_device_register(&mk500_touch);
    pr_info("MK500: CE5 handoff, touchscreen and removable SD only; internal Flash absent\n");
}

MACHINE_START(SYMBOL_MK500, "Symbol MK500 (CE5 SD launch)")
    .phys_io = 0x40000000,
    .io_pg_offst = (0xf2000000 >> 18) & 0xfffc,
    .boot_params = MK500_ATAGS_PA,
    .map_io = pxa_map_io,
    .init_irq = pxa27x_init_irq,
    .timer = &pxa_timer,
    .init_machine = mk500_init,
MACHINE_END
