#include <bsp.h>

static volatile BULVERDE_UART_REG *debugUart;

VOID OEMInitDebugSerial(void)
{
    volatile BULVERDE_CLKMGR_REG *clocks;
    clocks = (volatile BULVERDE_CLKMGR_REG *)OALPAtoUA(BULVERDE_BASE_REG_PA_CLKMGR);
    clocks->cken |= XLLP_CLKEN_STUART;
    debugUart = (volatile BULVERDE_UART_REG *)OALPAtoUA(BULVERDE_BASE_REG_PA_STUART);
    debugUart->lcr = 0;
    debugUart->ier_dlh = 0;
    debugUart->lcr = 0x80;
    debugUart->thr_rbr_dll = 8; /* 115200 baud, 14.7456 MHz UART clock. */
    debugUart->ier_dlh = 0;
    debugUart->lcr = 3;
    debugUart->iir_fcr = 7;
    debugUart->mcr = 0;
    debugUart->ier_dlh = 0x40;
    OEMWriteDebugString(L"MK500: CE6 debug serial ready (STUART 115200)\r\n");
}

VOID OEMWriteDebugByte(UINT8 value)
{
    UINT32 remaining = 1000000;
    if (!debugUart) return;
    while (!(debugUart->lsr & 0x20) && --remaining) {}
    if (remaining) debugUart->thr_rbr_dll = value;
}

int OEMReadDebugByte(void)
{
    if (!debugUart || !(debugUart->lsr & 1)) return OEM_DEBUG_READ_NODATA;
    if (debugUart->lsr & 0x1E) {
        (void)debugUart->thr_rbr_dll;
        return OEM_DEBUG_COM_ERROR;
    }
    return debugUart->thr_rbr_dll & 0xFF;
}

VOID OEMWriteDebugString(LPWSTR text)
{
    if (!text) return;
    while (*text) {
        MK500DisplayWrite(*text);
        OEMWriteDebugByte((UINT8)*text++);
    }
}

VOID OEMWriteDebugLED(WORD index, DWORD value) {}
