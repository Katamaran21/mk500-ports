#include <bsp.h>

static volatile BULVERDE_GPIO_REG *penGpio;
#define MK500_PEN_BIT (1u << 5)

BOOL BSPIntrInit(void)
{
    volatile BULVERDE_INTR_REG *irq;
    irq = (volatile BULVERDE_INTR_REG *)OALPAtoUA(BULVERDE_BASE_REG_PA_INTC);
    irq->icmr = 0;
    irq->icmr2 = 0;
    irq->iclr = 0;
    irq->iclr2 = 0;
    penGpio = (volatile BULVERDE_GPIO_REG *)OALPAtoUA(BULVERDE_BASE_REG_PA_GPIO);
    /* Drop CE5 edge sources before exposing the shared GPIO interrupt. */
    penGpio->GRER0 = penGpio->GRER1 = penGpio->GRER2 = penGpio->GRER3 = 0;
    penGpio->GFER0 = penGpio->GFER1 = penGpio->GFER2 = penGpio->GFER3 = 0;
    penGpio->GEDR0 = penGpio->GEDR1 = penGpio->GEDR2 = 0xFFFFFFFF;
    penGpio->GEDR3 = GPIO_GEDR3_VLD_MSK;
    OALIntrStaticTranslate(MK500_SYSINTR_TOUCH, IRQ_GPIOXX_2_GPIO101);
    return TRUE;
}

BOOL BSPIntrRequestIrqs(DEVICE_LOCATION *location, UINT32 *count, UINT32 *irqs)
{
    if (!location || !count || !irqs || *count < 1 || location->IfcType != Internal)
        return FALSE;
    switch ((UINT32)location->LogicalLoc) {
    case BULVERDE_BASE_REG_PA_STUART: irqs[0] = IRQ_STUART; break;
    case BULVERDE_BASE_REG_PA_FFUART: irqs[0] = IRQ_FFUART; break;
    case BULVERDE_BASE_REG_PA_BTUART: irqs[0] = IRQ_BTUART; break;
    default: return FALSE;
    }
    *count = 1;
    return TRUE;
}

UINT32 BSPIntrEnableIrq(UINT32 irq)
{
    if (irq == IRQ_GPIOXX_2_GPIO101) {
        penGpio->GRER3 &= ~MK500_PEN_BIT;
        penGpio->GFER3 |= MK500_PEN_BIT;
    }
    return irq;
}
UINT32 BSPIntrDisableIrq(UINT32 irq)
{
    if (irq == IRQ_GPIOXX_2_GPIO101 && penGpio) {
        penGpio->GRER3 &= ~MK500_PEN_BIT;
        penGpio->GFER3 &= ~MK500_PEN_BIT;
        penGpio->GEDR3 = MK500_PEN_BIT;
    }
    return irq;
}
UINT32 BSPIntrDoneIrq(UINT32 irq) { return BSPIntrEnableIrq(irq); }
UINT32 BSPIntrActiveIrq(UINT32 irq)
{
    if (irq == IRQ_GPIOXX_2 && penGpio &&
        (penGpio->GEDR3 & MK500_PEN_BIT)) {
        /* The common GPIO demultiplexer only acknowledges the edge and
         * immediately unmasks the shared IRQ. Own this pen source here:
         * mask it until the touch IST has completed InterruptDone.
         * Other GPIO sources keep their common demultiplexing path.
         */
        BSPIntrDisableIrq(IRQ_GPIOXX_2_GPIO101);
        return IRQ_GPIOXX_2_GPIO101;
    }
    return irq;
}
