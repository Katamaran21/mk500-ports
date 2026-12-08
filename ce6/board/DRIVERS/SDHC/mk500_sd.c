/* Board glue for the CE6 PXA27x SD host controller.
 * CE5 sdhc_pxa27x_b2.dll: 022783f8/022785ec/02278698/022786d8.
 * Physical slot 0 is the internal WLAN interface (factory WLANSlot=0).
 * Physical slot 1 is removable storage: GPIO37 CD, GPIO23/24 power,
 * GPIO25 selects the socket. No internal WLAN reset/power pins are changed.
 */
#include <windows.h>
#include <ceddk.h>
#include <bulverde.h>
#include "SDCardDDK.h"
#include "SDHCD.h"
#include "sd.h"

#define SOCKET_CD       (1u << 5)  /* GPIO37, GPLR1, active low */
#define SOCKET_POWER    ((1u << 23) | (1u << 24))
#define SOCKET_SELECT   (1u << 25)

static volatile BULVERDE_GPIO_REG *boardGpio;
static HANDLE cardEvent, cardThread;
static DWORD cardPriority = 101;
static volatile BOOL stopping, reprobe;

BOOL LoadPlatformRegistrySettings(HKEY key)
{
    DWORD type, bytes = sizeof(DWORD), slot = 1;
    RegQueryValueEx(key, L"PhysicalSlot", NULL, &type, (BYTE *)&slot, &bytes);
    if (slot != 1) {
        RETAILMSG(1, (L"MK500SD: this driver requires removable physical slot 1\r\n"));
        return FALSE;
    }
    bytes = sizeof(DWORD);
    RegQueryValueEx(key, L"CardDetectISTPriority", NULL, &type,
                    (BYTE *)&cardPriority, &bytes);
    if (cardPriority > 255) cardPriority = 101;
    return TRUE;
}

BOOL InitializeHardware(HANDLE unusedBus)
{
    PHYSICAL_ADDRESS pa;
    pa.QuadPart = BULVERDE_BASE_REG_PA_GPIO;
    boardGpio = (volatile BULVERDE_GPIO_REG *)MmMapIoSpace(pa, sizeof(*boardGpio), FALSE);
    if (!boardGpio) return FALSE;
    /* GPIO23/24 power controls and GPIO25 mux, as in the stock board init. */
    boardGpio->GAFR0_U &= ~((3u << 14) | (3u << 16) | (3u << 18));
    boardGpio->GPDR0 |= SOCKET_POWER | SOCKET_SELECT;
    boardGpio->GPSR0 = SOCKET_SELECT;
    boardGpio->GPCR0 = SOCKET_POWER;
    boardGpio->GAFR1_L &= ~(3u << 10);
    boardGpio->GPDR1 &= ~SOCKET_CD;
    RETAILMSG(1, (L"MK500SD: PXA270 socket 1, mux=GPIO25, CD=GPIO37 level=%u, PIO\r\n",
                  (boardGpio->GPLR1 & SOCKET_CD) ? 1 : 0));
    return TRUE;
}

void UnInitializeHardware(void)
{
    if (boardGpio) {
        MmUnmapIoSpace((void *)boardGpio, sizeof(*boardGpio));
        boardGpio = NULL;
    }
}

BOOL IsCardPresent(void)
{
    return boardGpio && !(boardGpio->GPLR1 & SOCKET_CD);
}

BOOL IsCardWriteProtected(void)
{
    /* The factory driver also reports no mechanical write-protect sensor. */
    return FALSE;
}

void MMCPowerControl(BOOL on)
{
    if (!boardGpio) return;
    boardGpio->GPSR0 = SOCKET_SELECT;
    if (on) {
        boardGpio->GPSR0 = SOCKET_POWER;
        Sleep(20);
    } else {
        boardGpio->GPCR0 = SOCKET_POWER;
    }
}

static DWORD CardThread(void *context)
{
    BOOL previous = FALSE, present;
    DWORD result;
    CeSetThreadPriority(GetCurrentThread(), cardPriority);
    while (!stopping) {
        result = WaitForSingleObject(cardEvent, 200);
        if (result == WAIT_FAILED || stopping || DriverShutdown(context)) break;
        present = IsCardPresent();
        if (present != previous) {
            Sleep(40);
            if (present != IsCardPresent()) continue;
        }
        if (reprobe) {
            reprobe = FALSE;
            ProcessCardRemoval(context);
            previous = FALSE;
        }
        if (present != previous) {
            RETAILMSG(1, (L"MK500SD: socket 1 card %s\r\n", present ? L"inserted" : L"removed"));
            if (present) ProcessCardInsertion(context);
            else ProcessCardRemoval(context);
            previous = present;
        }
    }
    return 0;
}

BOOL SetupCardDetectIST(void *context)
{
    stopping = reprobe = FALSE;
    /* Polling avoids relying on the CE5 BSP's proprietary CD IRQ numbers.
     * MMC transfer completion still uses the native PXA IRQ23 interrupt. */
    cardEvent = CreateEvent(NULL, FALSE, TRUE, NULL);
    if (!cardEvent) return FALSE;
    cardThread = CreateThread(NULL, 0, CardThread, context, 0, NULL);
    if (!cardThread) {
        CloseHandle(cardEvent);
        cardEvent = NULL;
        return FALSE;
    }
    return TRUE;
}

void SimulateCardInsertion(void)
{
    reprobe = TRUE;
    if (cardEvent) SetEvent(cardEvent);
}

void CleanupCardDetectIST(void)
{
    stopping = TRUE;
    if (cardEvent) SetEvent(cardEvent);
    if (cardThread) {
        WaitForSingleObject(cardThread, INFINITE);
        CloseHandle(cardThread);
        cardThread = NULL;
    }
    if (cardEvent) {
        CloseHandle(cardEvent);
        cardEvent = NULL;
    }
}
