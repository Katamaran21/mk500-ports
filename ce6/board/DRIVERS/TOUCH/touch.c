/* MK500 WM9713/14 PDD, linked to the Windows CE 6 touch MDD.
 * Register sequence checked against the supplied MK500 CE5 touch.dll.
 * All accesses are to PXA270 MMIO; this driver has no Flash/storage accesses.
 */
#include <windows.h>
#include <ceddk.h>
#include <nkintr.h>
#include <tchddsi.h>
#include <bulverde.h>
#include <mk500_handoff.h>
#include <mk500_ac97.h>

#define AC97_PA          0x40500000u
#define AC97_GCR         (0x00Cu / 4)
#define AC97_GSR         (0x01Cu / 4)
#define AC97_CAR         (0x020u / 4)
#define AC97_SDONE       (1u << 18)
#define AC97_CDONE       (1u << 19)
#define AC97_RDCS        (1u << 15)
#define PEN_GPIO_BIT     (1u << 5) /* GPIO101: GPLR3[5], active low. */
#define DIG1             0x74u
#define DIG2             0x76u
#define DIG3             0x78u
#define DIG_READ         0x7Au
#define DIG_POLL         0x0200u
#define SAMPLE_PEN       0x8000u
#define SAMPLE_TAG       0x7000u
#define ADC_MASK         0x0FFFu
#define MMIO_BYTES       0x1000u
#define TIMER_COUNTS_MS  3250u

DWORD gIntrTouch = MK500_SYSINTR_TOUCH;
DWORD gIntrTouchChanged = SYSINTR_NOP;
int MIN_CAL_COUNT = 15;
extern DWORD gdwTouchIstTimeout; /* Accessed under the touch MDD's csMutex. */

static volatile DWORD *ac97;
static volatile BULVERDE_GPIO_REG *gpio;
static volatile BULVERDE_OST_REG *timer;
static volatile BULVERDE_CLKMGR_REG *clocks;
static BOOL enabled, wasDown;
static volatile BOOL powerOff;
static INT lastX, lastY;
static DWORD sampleMs = 20, readErrors;
static WORD dig1Base, dig2Base;

static void *MapRegisters(DWORD address)
{
    PHYSICAL_ADDRESS physical;
    physical.QuadPart = address;
    return MmMapIoSpace(physical, MMIO_BYTES, FALSE);
}

static BOOL MapHardware(void)
{
    if (!ac97) ac97 = (volatile DWORD *)MapRegisters(AC97_PA);
    if (!gpio) gpio = (volatile BULVERDE_GPIO_REG *)MapRegisters(BULVERDE_BASE_REG_PA_GPIO);
    if (!timer) timer = (volatile BULVERDE_OST_REG *)MapRegisters(BULVERDE_BASE_REG_PA_OST);
    if (!clocks) clocks = (volatile BULVERDE_CLKMGR_REG *)MapRegisters(BULVERDE_BASE_REG_PA_CLKMGR);
    return ac97 && gpio && timer && clocks;
}

static BOOL WaitStatus(DWORD mask)
{
    DWORD start = timer->oscr0;
    /* Bound every AC-link wait, including a stopped timer / broken codec. */
    DWORD budget = 200000;
    while (!(ac97[AC97_GSR] & mask)) {
        if (!--budget || (DWORD)(timer->oscr0 - start) >= 5 * TIMER_COUNTS_MS)
            return FALSE;
    }
    return TRUE;
}

static BOOL CodecRead(UINT reg, WORD *value)
{
    return MK500CodecRead(ac97, &timer->oscr0, reg, value);
}

static BOOL CodecWrite(UINT reg, WORD value)
{
    return MK500CodecWrite(ac97, &timer->oscr0, reg, value);
}

static BOOL CodecUpdate(UINT reg, WORD mask, WORD value)
{
    return MK500CodecUpdate(ac97, &timer->oscr0, reg, mask, value);
}

static BOOL Convert(UINT select, UINT tag, WORD *sample)
{
    WORD state;
    DWORD start, budget = 4000;
    BOOL result = FALSE;
    if (!MK500CodecBegin()) return FALSE;
    /* Native MK500 driver uses delay 2 for X and delay 0 for Y. */
    if (!CodecWrite(DIG2, (WORD)(dig2Base | (select == 2 ? 0x20 : 0))) ||
        !CodecWrite(DIG1, (WORD)(dig1Base | DIG_POLL | select))) goto finished;
    start = timer->oscr0;
    do {
        if (!CodecRead(DIG1, &state)) goto finished;
        if (!(state & DIG_POLL)) {
            if (!CodecRead(DIG_READ, sample)) goto finished;
            result = (*sample & SAMPLE_TAG) == tag;
            goto finished;
        }
    } while (--budget && (DWORD)(timer->oscr0 - start) < 5 * TIMER_COUNTS_MS);
finished:
    MK500CodecEnd();
    return result;
}

static INT Median3(INT a, INT b, INT c)
{
    INT swap;
    if (a > b) { swap = a; a = b; b = swap; }
    if (b > c) { swap = b; b = c; c = swap; }
    return a > b ? a : b;
}

BOOL DdsiTouchPanelEnable(void)
{
    WORD vendor1, vendor2, revision, control;
    BOOL codecLocked = FALSE;
    enabled = wasDown = FALSE;
    powerOff = FALSE;
    readErrors = 0;
    if (!MapHardware()) goto failure;
    if (!MK500CodecBegin()) goto failure;
    codecLocked = TRUE;
    /* Retain the stock AC-link pins and clock dividers; enable CKEN[2]. */
    clocks->cken |= 1u << 2;
    ac97[AC97_GCR] = (ac97[AC97_GCR] | 2u) & ~8u;
    ac97[AC97_CAR] = 0;
    if (!WaitStatus(1u << 8) ||
        !CodecRead(0x7C, &vendor1) || !CodecRead(0x7E, &vendor2) ||
        vendor1 != 0x574D || vendor2 != 0x4C13 ||
        !CodecRead(0x5A, &revision)) goto failure;
    if ((revision & 0x1C) == 0 &&
        (!CodecUpdate(0x5C, 0x0080, 0) || !CodecUpdate(0x68, 0x0004, 0x0004)))
        goto failure;
    if (!CodecRead(DIG1, &dig1Base) || !CodecRead(DIG2, &dig2Base) ||
        !CodecRead(DIG3, &control)) goto failure;
    dig1Base &= (WORD)~0x03FFu; /* No CTC, COO or stale channel selection. */
    dig2Base &= (WORD)~0x00F8u; /* Single conversions, no modem FIFO DMA. */
    control = (WORD)((control & ~0x0A00u) | 0xC000u);
    if (!(control & 0x003Fu)) control |= 8u;
    if (!CodecUpdate(0x3C, 0x8000, 0) ||
        !CodecWrite(DIG1, dig1Base) || !CodecWrite(DIG2, dig2Base) ||
        !CodecWrite(DIG3, control)) goto failure;
    MK500CodecEnd();
    codecLocked = FALSE;
    gpio->GPDR3 &= ~PEN_GPIO_BIT;
    gpio->GAFR3_L &= ~(3u << 10);
    gpio->GRER3 &= ~PEN_GPIO_BIT;
    gpio->GFER3 &= ~PEN_GPIO_BIT;
    gpio->GEDR3 = PEN_GPIO_BIT;
    /* BSPIntrEnableIrq arms GFER3 when the MDD binds SYSINTR_TOUCH. */
    enabled = TRUE;
    gdwTouchIstTimeout = 1; /* Also detect a pen already down at startup. */
    RETAILMSG(1, (L"MK500TOUCH: WM9713/14 enabled rev=%u DIG3=%04X GPIO101=%u SYSINTR=%u\r\n",
                  (revision & 0x1C) >> 2, control,
                  (gpio->GPLR3 & PEN_GPIO_BIT) ? 1 : 0, gIntrTouch));
    return TRUE;
failure:
    if (codecLocked) MK500CodecEnd();
    SetLastError(ERROR_NOT_READY);
    RETAILMSG(1, (L"MK500TOUCH: WM9713/14 initialization failed\r\n"));
    return FALSE;
}

void DdsiTouchPanelDisable(void)
{
    enabled = wasDown = FALSE;
    if (gpio) {
        gpio->GRER3 &= ~PEN_GPIO_BIT;
        gpio->GFER3 &= ~PEN_GPIO_BIT;
        gpio->GEDR3 = PEN_GPIO_BIT;
    }
    if (ac97 && timer) CodecWrite(DIG1, dig1Base);
    gdwTouchIstTimeout = INFINITE;
}

void DdsiTouchPanelGetPoint(P_TOUCH_PANEL_SAMPLE_FLAGS flags, INT *x, INT *y)
{
    INT rawX[3], rawY[3], i;
    WORD sampleX, sampleY;
    *x = lastX; *y = lastY;
    *flags = TouchSampleIgnore;
    if (!enabled || powerOff) return;
    if (gpio->GPLR3 & PEN_GPIO_BIT) goto penUp;
    gdwTouchIstTimeout = sampleMs;
    for (i = 0; i < 3; ++i) {
        if (!Convert(2, 0x1000, &sampleX) || !Convert(4, 0x2000, &sampleY)) {
            if (++readErrors <= 3)
                RETAILMSG(1, (L"MK500TOUCH: ADC read/tag timeout count=%u\r\n", readErrors));
            if (gpio->GPLR3 & PEN_GPIO_BIT) goto penUp;
            InterruptDone(gIntrTouch);
            return;
        }
        if (!(sampleX & SAMPLE_PEN) || !(sampleY & SAMPLE_PEN) ||
            (gpio->GPLR3 & PEN_GPIO_BIT)) goto penUp;
        rawX[i] = sampleX & ADC_MASK; rawY[i] = sampleY & ADC_MASK;
    }
    readErrors = 0;
    *x = lastX = Median3(rawX[0], rawX[1], rawX[2]);
    *y = lastY = Median3(rawY[0], rawY[1], rawY[2]);
    *flags = TouchSampleValidFlag | TouchSampleDownFlag;
    if (!wasDown)
        RETAILMSG(1, (L"MK500TOUCH: DOWN raw=%d,%d\r\n", lastX, lastY));
    wasDown = TRUE;
    InterruptDone(gIntrTouch);
    return;
penUp:
    if (wasDown) {
        *flags = TouchSampleValidFlag;
        RETAILMSG(1, (L"MK500TOUCH: UP raw=%d,%d\r\n", lastX, lastY));
    }
    wasDown = FALSE;
    InterruptDone(gIntrTouch);
    /* Re-arm first, then sample GPIO. A pen-down while the source was
     * masked must not leave the MDD waiting forever for a lost edge.
     * An edge after this read is covered by the now-armed interrupt.
     */
    gdwTouchIstTimeout = (gpio->GPLR3 & PEN_GPIO_BIT) ? INFINITE : sampleMs;
}

BOOL DdsiTouchPanelGetDeviceCaps(INT index, LPVOID output)
{
    struct TPDC_CALIBRATION_POINT *point;
    INT marginX, marginY;
    if (!output) goto invalid;
    switch (index) {
    case TPDC_SAMPLE_RATE_ID:
        ((struct TPDC_SAMPLE_RATE *)output)->SamplesPerSecondLow = 50;
        ((struct TPDC_SAMPLE_RATE *)output)->SamplesPerSecondHigh = 100;
        ((struct TPDC_SAMPLE_RATE *)output)->CurrentSampleRateSetting = sampleMs == 10;
        return TRUE;
    case TPDC_CALIBRATION_POINT_COUNT_ID:
        ((struct TPDC_CALIBRATION_POINT_COUNT *)output)->flags = 0;
        ((struct TPDC_CALIBRATION_POINT_COUNT *)output)->cCalibrationPoints = 5;
        return TRUE;
    case TPDC_CALIBRATION_POINT_ID:
        point = (struct TPDC_CALIBRATION_POINT *)output;
        if (point->cDisplayWidth <= 0 || point->cDisplayHeight <= 0) goto invalid;
        marginX = 2 * (point->cDisplayWidth / 10);
        marginY = 2 * (point->cDisplayHeight / 10);
        switch (point->PointNumber) {
        case 0: point->CalibrationX = point->cDisplayWidth / 2;
                point->CalibrationY = point->cDisplayHeight / 2; break;
        case 1: point->CalibrationX = marginX; point->CalibrationY = marginY; break;
        case 2: point->CalibrationX = marginX;
                point->CalibrationY = point->cDisplayHeight - marginY; break;
        case 3: point->CalibrationX = point->cDisplayWidth - marginX;
                point->CalibrationY = point->cDisplayHeight - marginY; break;
        case 4: point->CalibrationX = point->cDisplayWidth - marginX;
                point->CalibrationY = marginY; break;
        default: goto invalid;
        }
        return TRUE;
    }
invalid:
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
}

BOOL DdsiTouchPanelSetMode(INT index, LPVOID input)
{
    if (index != TPSM_SAMPLERATE_LOW_ID && index != TPSM_SAMPLERATE_HIGH_ID) {
        SetLastError(ERROR_INVALID_PARAMETER); return FALSE;
    }
    sampleMs = index == TPSM_SAMPLERATE_HIGH_ID ? 10 : 20;
    if (gdwTouchIstTimeout != INFINITE) gdwTouchIstTimeout = sampleMs;
    return TRUE;
}

LONG DdsiTouchPanelAttach(void) { return 1; }
LONG DdsiTouchPanelDetach(void) { return 0; }

void DdsiTouchPanelPowerHandler(BOOL off)
{
    /* Kernel power callback: no OS calls, allocations or AC-link waits. */
    powerOff = off;
}
