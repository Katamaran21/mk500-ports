/* External power for the stationary MK500; no battery or charger hardware.
 * Only publishes the supply used while this board is powered. No MMIO writes.
 * The Donut SDK reads the legacy /sys/class/power_supply/ac/online path.
 * SPDX-License-Identifier: GPL-2.0
 */
#include <linux/module.h>
#include <linux/power_supply.h>

static enum power_supply_property mk500_ac_properties[]={POWER_SUPPLY_PROP_ONLINE};

static int mk500_ac_get_property(struct power_supply *supply,
                                enum power_supply_property property,
                                union power_supply_propval *value)
{
    if(property!=POWER_SUPPLY_PROP_ONLINE) return -EINVAL;
    value->intval=1;
    return 0;
}

static struct power_supply mk500_ac={
    .name="ac", .type=POWER_SUPPLY_TYPE_MAINS,
    .properties=mk500_ac_properties, .num_properties=ARRAY_SIZE(mk500_ac_properties),
    .get_property=mk500_ac_get_property,
};

static int __init mk500_mains_init(void)
{
    int result=power_supply_register(NULL,&mk500_ac);
    if(!result) pr_info("MK500: external power online; no battery emulated\n");
    return result;
}
static void __exit mk500_mains_exit(void) {power_supply_unregister(&mk500_ac);}
module_init(mk500_mains_init);module_exit(mk500_mains_exit);MODULE_LICENSE("GPL");
