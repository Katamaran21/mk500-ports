#include <bsp.h>
#include <pkfuncs.h>

extern void MK500CpuIdle(void);

VOID OALCPUIdle(void)
{
    /* Leave inherited SDRAM timing and power configuration alone. */
    MK500CpuIdle();
    INTERRUPTS_OFF();
}

VOID OEMPowerOff(void)
{
    OEMWriteDebugString(L"MK500: suspend is not implemented in the RAM test\r\n");
}
