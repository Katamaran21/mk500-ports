#include <bsp.h>
#include <ddhal.h>
#include <xllp_lcd.h>

static volatile UINT16 *frame;
static volatile LCDRegs *lcd;
static BOOL consoleEnabled;
static UINT32 cursorX, cursorY;

/* A small boot console; GWES takes ownership before drawing its first frame. */
static const BYTE letters[][7] = {
    {14,17,17,31,17,17,17}, {30,17,17,30,17,17,30},
    {14,17,16,16,16,17,14}, {30,17,17,17,17,17,30},
    {31,16,16,30,16,16,31}, {31,16,16,30,16,16,16},
    {14,17,16,23,17,17,15}, {17,17,17,31,17,17,17},
    {14,4,4,4,4,4,14}, {7,2,2,2,18,18,12},
    {17,18,20,24,20,18,17}, {16,16,16,16,16,16,31},
    {17,27,21,21,17,17,17}, {17,25,21,19,17,17,17},
    {14,17,17,17,17,17,14}, {30,17,17,30,16,16,16},
    {14,17,17,17,21,18,13}, {30,17,17,30,20,18,17},
    {15,16,16,14,1,1,30}, {31,4,4,4,4,4,4},
    {17,17,17,17,17,17,14}, {17,17,17,17,17,10,4},
    {17,17,17,21,21,21,10}, {17,17,10,4,10,17,17},
    {17,17,10,4,4,4,4}, {31,1,2,4,8,16,31},
    {14,17,19,21,25,17,14}, {4,12,4,4,4,4,14},
    {14,17,1,2,4,8,31}, {30,1,1,14,1,1,30},
    {2,6,10,18,31,2,2}, {31,16,16,30,1,1,30},
    {14,16,16,30,17,17,14}, {31,1,2,4,8,8,8},
    {14,17,17,14,17,17,14}, {14,17,17,15,1,1,14}
};

static void NewLine(void)
{
    UINT32 x, y;
    cursorX = 0;
    if (++cursorY < 24) return;
    for (y = 0; y < 230; ++y)
        for (x = 0; x < 320; ++x) frame[y * 320 + x] = frame[(y + 10) * 320 + x];
    for (y = 230 * 320; y < 240 * 320; ++y) frame[y] = 0x0841;
    cursorY = 23;
}

void MK500DisplayWrite(WCHAR ch)
{
    BYTE rows[7] = {0};
    UINT32 x, y, bit;
    if (!consoleEnabled || !frame) return;
    if (ch == L'\r') { cursorX = 0; return; }
    if (ch == L'\n') { NewLine(); return; }
    if (ch >= L'a' && ch <= L'z') ch -= L'a' - L'A';
    if (ch >= L'A' && ch <= L'Z') memcpy(rows, letters[ch - L'A'], 7);
    else if (ch >= L'0' && ch <= L'9') memcpy(rows, letters[26 + ch - L'0'], 7);
    else if (ch == L':') rows[2] = rows[5] = 4;
    else if (ch == L'.') rows[6] = 4;
    else if (ch == L'=' ) rows[2] = rows[4] = 31;
    else if (ch == L'-' || ch == L'_') rows[ch == L'-' ? 3 : 6] = 31;
    else if (ch == L'/') for (y = 0; y < 7; ++y) rows[y] = (BYTE)(1 << (y * 4 / 6));
    else if (ch != L' ') rows[0] = rows[6] = 31;
    if (cursorX >= 52) NewLine();
    for (y = 0; y < 10; ++y)
        for (x = 0; x < 6; ++x) {
            bit = (y < 7 && x < 5) ? rows[y] & (16 >> x) : 0;
            frame[(cursorY * 10 + y) * 320 + cursorX * 6 + x] = bit ? 0xFFFF : 0x0841;
        }
    ++cursorX;
}

BOOL MK500DisplayInit(void)
{
    const volatile MK500_HANDOFF *args;
    const volatile UINT32 *words;
    volatile UINT32 *descriptor;
    volatile BULVERDE_CLKMGR_REG *clocks;
    UINT32 checksum = 0, i;
    args = (const volatile MK500_HANDOFF *)OALPAtoUA(MK500_HANDOFF_PA);
    if (args->magic != MK500_HANDOFF_MAGIC || args->version != MK500_HANDOFF_VERSION ||
        args->bytes != sizeof(MK500_HANDOFF)) return FALSE;
    words = (const volatile UINT32 *)args;
    for (i = 0; i < sizeof(MK500_HANDOFF) / 4; ++i) checksum += words[i];
    if (checksum || !(args->flags & MK500_HANDOFF_LCD) ||
        args->width != 320 || args->height != 240 || args->stride != 640 ||
        args->framebufferPA != MK500_FRAMEBUFFER_PA ||
        args->framebufferBytes != MK500_FRAMEBUFFER_BYTES ||
        (args->lccr[1] & 0x3FF) != 319 || (args->lccr[2] & 0x3FF) != 239 ||
        ((args->lccr[3] >> 24) & 7) != 4 || (args->lccr[3] & (1u << 29)) ||
        (args->lccr[0] & ((1u << 2) | (1u << 22)))) return FALSE;
    frame = (volatile UINT16 *)OALPAtoUA(MK500_FRAMEBUFFER_PA);
    lcd = (volatile LCDRegs *)OALPAtoUA(0x44000000);
    descriptor = (volatile UINT32 *)OALPAtoUA(MK500_LCD_DESCRIPTOR_PA);
    for (i = 0; i < 320 * 240; ++i) frame[i] = 0x0841;
    descriptor[0] = MK500_LCD_DESCRIPTOR_PA;
    descriptor[1] = MK500_FRAMEBUFFER_PA;
    descriptor[2] = 0;
    descriptor[3] = MK500_FRAMEBUFFER_BYTES;
    clocks = (volatile BULVERDE_CLKMGR_REG *)OALPAtoUA(BULVERDE_BASE_REG_PA_CLKMGR);
    clocks->cken |= 1u << 16;
    lcd->LCCR0 = args->lccr[0] & ~0x401u;
    lcd->OVL1C1 = 0;
    lcd->OVL2C1 = 0;
    lcd->CCR = 0;
    lcd->LCCR1 = args->lccr[1];
    lcd->LCCR2 = args->lccr[2];
    lcd->LCCR3 = args->lccr[3];
    lcd->LCCR4 = args->lccr[4];
    lcd->LCCR5 = 0x3F3F3F3F;
    lcd->LCSR0 = 0xFFFFFFFF;
    lcd->LCSR1 = 0xFFFFFFFF;
    lcd->FDADR0 = MK500_LCD_DESCRIPTOR_PA;
    lcd->LCCR0 = (args->lccr[0] & ~0x401u) | 0x00200079u;
    consoleEnabled = TRUE;
    cursorX = cursorY = 0;
    OEMWriteDebugString(L"MK500: CE6 kernel boot console\r\n");
    if (args->flags & MK500_HANDOFF_LAB)
        OEMWriteDebugString(L"MK500: panel timing supplied by CERF lab profile\r\n");
    return TRUE;
}

BOOL MK500DisplayIoctl(UINT32 code, VOID *in, UINT32 inSize,
                      VOID *out, UINT32 outSize, UINT32 *written)
{
    struct { DDHAL_MODE_INFO info; UINT32 masks[3]; } mode;
    UINT32 command;
    if (written) *written = 0;
    if (!lcd || !frame || !in || inSize < sizeof(UINT32)) {
        NKSetLastError(ERROR_NOT_READY); return FALSE;
    }
    command = ((UINT32 *)in)[0];
    if (command == DDHAL_COMMAND_GET_NUM_MODES) {
        if (written) *written = sizeof(UINT32);
        if (!out || outSize < sizeof(UINT32)) {
            NKSetLastError(ERROR_INSUFFICIENT_BUFFER); return FALSE;
        }
        *(UINT32 *)out = 1; return TRUE;
    }
    if (command == DDHAL_COMMAND_GET_MODE_INFO) {
        if (inSize < 8 || ((UINT32 *)in)[1] != 0) {
            NKSetLastError(ERROR_INVALID_PARAMETER); return FALSE;
        }
        if (written) *written = sizeof(mode);
        if (!out || outSize < sizeof(mode)) {
            NKSetLastError(ERROR_INSUFFICIENT_BUFFER); return FALSE;
        }
        memset(&mode, 0, sizeof(mode));
        mode.info.width = 320; mode.info.height = 240;
        mode.info.bpp = 16; mode.info.frequency = 60;
        mode.info.format = EGPE_FORMAT_16BPP;
        mode.info.phFrameBase = MK500_FRAMEBUFFER_PA;
        mode.info.frameSize = MK500_FRAMEBUFFER_BYTES;
        mode.info.frameStride = 640;
        mode.info.paletteMode = PAL_BITFIELDS;
        mode.info.entries = 3;
        mode.masks[0] = 0xF800; mode.masks[1] = 0x07E0; mode.masks[2] = 0x001F;
        memcpy(out, &mode, sizeof(mode)); return TRUE;
    }
    if (command == DDHAL_COMMAND_SET_MODE && inSize >= 8 && ((UINT32 *)in)[1] == 0) {
        OEMWriteDebugString(L"MK500: GWES display SET_MODE accepted\r\n");
#ifndef MK500_DISPLAY_DIAGNOSTICS
        consoleEnabled = FALSE;
#endif
        return TRUE;
    }
    if (command == DDHAL_COMMAND_SET_PALETTE || command == DDHAL_COMMAND_POWER) return TRUE;
    NKSetLastError(ERROR_NOT_SUPPORTED); return FALSE;
}
