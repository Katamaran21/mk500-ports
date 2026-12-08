#include <bsp.h>

LPCWSTR g_oalIoCtlPlatformType = L"Symbol MK500 CE6 RAM test";
LPCWSTR g_oalIoCtlPlatformOEM = L"Symbol MK500";
LPCWSTR g_oalIoCtlProcessorVendor = L"Intel";
LPCWSTR g_oalIoCtlProcessorName = L"PXA270";
LPCWSTR g_oalIoCtlProcessorCore = L"XScale";
UINT32 g_oalIoCtlInstructionSet = 0;
UINT32 g_oalIoCtlClockSpeed = 0; /* Preserve, rather than guess, the stock rate. */
extern const CacheInfo ARMCacheInfo;

VOID *OALArgsQuery(UINT32 query)
{
    /* There is no Mainstone boot-argument block in the MK500 RAM handoff. */
    return NULL;
}

static BOOL PostInit(UINT32 code, VOID *in, UINT32 inSize,
                     VOID *out, UINT32 outSize, UINT32 *written)
{
    if (written) *written = 0;
    OEMWriteDebugString(L"MK500: cache and touch IRQ fixes B3\r\n");
    OEMWriteDebugString(L"MK500: CE6 post-initialization complete\r\n");
    return TRUE;
}

static BOOL TraceInitRegistry(UINT32 code, VOID *in, UINT32 inSize,
                              VOID *out, UINT32 outSize, UINT32 *written)
{
    BOOL result;
    OEMWriteDebugString(L"MK500: HAL registry init entered B2\r\n");
    result = OALIoCtlHalInitRegistry(code, in, inSize, out, outSize, written);
    OEMWriteDebugString(result ? L"MK500: HAL registry init complete\r\n"
                              : L"MK500: HAL registry init FAILED\r\n");
    return result;
}

BOOL OALIoCtlHalGetCacheInfo(UINT32 code, VOID *in, UINT32 inSize,
                           VOID *out, UINT32 outSize, UINT32 *written)
{
    if (written) *written = sizeof(CacheInfo);
    if (!out || outSize < sizeof(CacheInfo)) {
        NKSetLastError(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    memcpy(out, &ARMCacheInfo, sizeof(CacheInfo));
    return TRUE;
}

BOOL OALIoCtlHalReboot(UINT32 code, VOID *in, UINT32 inSize,
                      VOID *out, UINT32 outSize, UINT32 *written)
{
    volatile BULVERDE_OST_REG *timer;
    timer = (volatile BULVERDE_OST_REG *)OALPAtoUA(BULVERDE_BASE_REG_PA_OST);
    OEMWriteDebugString(L"MK500: watchdog reset to stock boot loader\r\n");
    timer->osmr3 = timer->oscr0 + MK500_TIMER_HZ;
    timer->ower = 1;
    for (;;) {}
    return TRUE;
}

const OAL_IOCTL_HANDLER g_oalIoCtlTable[] = {
    { IOCTL_HAL_DDI, 0, MK500DisplayIoctl },
    { IOCTL_HAL_POSTINIT, 0, PostInit },
    { IOCTL_HAL_TRANSLATE_IRQ, 0, OALIoCtlHalRequestSysIntr },
    { IOCTL_HAL_REQUEST_SYSINTR, 0, OALIoCtlHalRequestSysIntr },
    { IOCTL_HAL_RELEASE_SYSINTR, 0, OALIoCtlHalReleaseSysIntr },
    { IOCTL_HAL_REQUEST_IRQ, 0, OALIoCtlHalRequestIrq },
    { IOCTL_HAL_INITREGISTRY, 0, TraceInitRegistry },
    { IOCTL_HAL_INIT_RTC, 0, OALIoCtlHalInitRTC },
    { IOCTL_HAL_REBOOT, 0, OALIoCtlHalReboot },
    { IOCTL_HAL_DDK_CALL, 0, OALIoCtlHalDdkCall },
    { IOCTL_HAL_GET_CACHE_INFO, 0, OALIoCtlHalGetCacheInfo },
    { IOCTL_HAL_GET_DEVICE_INFO, 0, OALIoCtlHalGetDeviceInfo },
    { IOCTL_PROCESSOR_INFORMATION, 0, OALIoCtlProcessorInfo },
    { IOCTL_HAL_GETREGSECUREKEYS, 0, OALIoCtlHalGetRegSecureKeys },
    { 0, 0, NULL }
};
