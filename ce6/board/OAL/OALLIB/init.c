#include <bsp.h>

/* PXA270 cache eviction uses the architectural allocation window, not Flash. */
DWORD CacheBufferFlag;
const LPVOID gpvCacheFlushBaseMemoryAddress = (LPVOID)0x86000000;
const DWORD OEMTimerFreq = MK500_TIMER_HZ;
const int OEMMinTickDistance = 163;

BOOL OEMIsRom(DWORD shiftedPhysicalAddress)
{
    return FALSE;
}

extern void MK500ReadCpuState(DWORD *state);
extern void MK500AbortTrace(void);
extern void MK500ReadFaultOrigin(DWORD *state);
DWORD MK500KernelAbort;

static void TraceHex(const WCHAR *name, DWORD value)
{
    WCHAR digits[11];
    static const WCHAR hex[] = L"0123456789ABCDEF";
    int i;
    for (i = 0; i < 8; ++i) digits[i] = hex[(value >> (28 - i * 4)) & 15];
    digits[8] = L'\r'; digits[9] = L'\n'; digits[10] = 0;
    OEMWriteDebugString((LPWSTR)name);
    OEMWriteDebugString(digits);
}

static void TraceEarlyMappings(void)
{
    DWORD cpu[5], l1entry, vectorPA;
    volatile DWORD *l1, *l2, *vectors;
    int i;
    MK500ReadCpuState(cpu);
    TraceHex(L"MK500: CPUID=", cpu[0]);
    TraceHex(L"MK500: CTRL=", cpu[1]);
    TraceHex(L"MK500: TTBR=", cpu[2]);
    TraceHex(L"MK500: DACR=", cpu[3]);
    TraceHex(L"MK500: FCSE_PID=", cpu[4]);
    l1 = (volatile DWORD *)OALPAtoUA(cpu[2] & ~0x3FFF);
    l1entry = l1[0xFFF];
    TraceHex(L"MK500: L1[FFF]=", l1entry);
    TraceHex(L"MK500: L1[8C2]=", l1[0x8C2]);
    TraceHex(L"MK500: L1[AC2]=", l1[0xAC2]);
    l2 = (volatile DWORD *)OALPAtoUA(l1entry & ~0x3FF);
    TraceHex(L"MK500: L2[F0]=", l2[0xF0]);
    TraceHex(L"MK500: L2[FC]=", l2[0xFC]);
    vectorPA = l2[0xF0] & ~0xFFF;
    vectors = (volatile DWORD *)OALPAtoUA(vectorPA);
    for (i = 0; i < 8; ++i) TraceHex(L"MK500: VECTOR_UC=", vectors[i]);
    for (i = 0; i < 8; ++i) TraceHex(L"MK500: TARGET_UC=", vectors[0xF8 + i]);
    vectors = (volatile DWORD *)0xFFFF0000;
    for (i = 0; i < 8; ++i) TraceHex(L"MK500: VECTOR_HIGH=", vectors[i]);
}

static DWORD TraceFSPages(DWORD pages, DWORD defaultPages)
{
    TraceHex(L"MK500: memory pages=", pages);
    TraceHex(L"MK500: object store pages=", defaultPages);
    return defaultPages;
}

void MK500TraceAbort(DWORD *registers, DWORD fault, DWORD psr)
{
    DWORD origin[2];
    static DWORD count;
    int i;
    if ((fault >= 0x1000 && (fault < 0x14000000 || fault >= 0x15000000 ||
                           (psr & 0x1F) != 0x1F)) || count++ >= 8) return;
    MK500ReadFaultOrigin(origin);
    TraceHex(L"MK500: ABORT address=", fault);
    TraceHex(L"MK500: abort PSR=", psr);
    TraceHex(L"MK500: origin SP=", origin[0]);
    TraceHex(L"MK500: origin LR=", origin[1]);
    for (i = 0; i < 14; ++i) TraceHex(L"MK500: abort register=", registers[i]);
    if (origin[0] >= 0x80000000 && origin[0] < 0xFFFF0000 &&
        (origin[0] & 0xFFF) < 0xFA0)
        for (i = 0; i < 24; ++i) TraceHex(L"MK500: fault stack=", ((DWORD *)origin[0])[i]);
}

void OEMInit(void)
{
    volatile BULVERDE_OST_REG *timer;
    MK500DisplayInit();
    OALLogSetZones(OALMASK(OAL_LOG_ERROR) | OALMASK(OAL_LOG_WARN) | OALMASK(OAL_LOG_INFO));
    OEMWriteDebugString(L"MK500: Windows CE 6 RAM OAL, 64 MiB SDRAM\r\n");
    CEProcessorType = PROCESSOR_STRONGARM;
    g_pOemGlobal->pfnIsRom = OEMIsRom;
    g_pOemGlobal->pfnCalcFSPages = TraceFSPages;
    pOEMIsProcessorFeaturePresent = OALIsProcessorFeaturePresent;
    dwNKDrWatsonSize = 0;

    timer = (volatile BULVERDE_OST_REG *)OALPAtoUA(BULVERDE_BASE_REG_PA_OST);
    timer->oier = 0;
    timer->ossr = 0xFFF;
    if (!OALIntrInit()) {
        OEMWriteDebugString(L"MK500: interrupt initialization failed\r\n");
        for (;;) {}
    }
    if (!OALTimerInit(1, MK500_TIMER_COUNTS_MS, 163)) {
        OEMWriteDebugString(L"MK500: timer initialization failed\r\n");
        for (;;) {}
    }
    /* Clear only the new RAM object store. No Flash driver is in the image. */
    NKForceCleanBoot();
#ifdef MK500_ABORT_TRACE
    MK500KernelAbort = g_pNKGlobal->pdwCurrVectors[4];
    g_pNKGlobal->pdwCurrVectors[4] = (DWORD)MK500AbortTrace;
#endif
    TraceEarlyMappings();
    OEMWriteDebugString(L"MK500: OEMInit complete\r\n");
}

VOID OALStall(UINT32 microSeconds)
{
    volatile BULVERDE_OST_REG *timer;
    UINT32 start, counts;
    timer = (volatile BULVERDE_OST_REG *)OALPAtoUA(BULVERDE_BASE_REG_PA_OST);
    while (microSeconds) {
        UINT32 part = microSeconds > 1000000 ? 1000000 : microSeconds;
        counts = (part * 13u + 3u) / 4u;
        start = timer->oscr0;
        while ((UINT32)(timer->oscr0 - start) < counts) {}
        microSeconds -= part;
    }
}
