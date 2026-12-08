/* MK500 direct keys, recovered from factory keybddr.dll:
 * DKIN2 = GPIO13 AF2 (left), DKIN7 = GPIO99 AF1 (centre),
 * DKIN6 = GPIO95 AF1 (right). Polling owns no shared GPIO interrupt.
 */
#include <windows.h>
#include <ceddk.h>
#include <bulverde.h>
#include <mk500_devices.h>
#include "key_logic.h"

#define KEYPAD_PA 0x41500000u
#define MMIO_BYTES 0x1000u
#define KPC_POLL 0x200001C2u /* Factory 200001C3 with direct IRQ enable bit 0 cleared. */

static volatile DWORD *keypad;
static volatile BULVERDE_GPIO_REG *gpio;
static volatile BULVERDE_CLKMGR_REG *clocks;
static HANDLE stopEvent, thread;
static CRITICAL_SECTION stateLock;
static MK500_KEY_STATE keyState;
static MK500_KEYS_STATUS status;
static volatile BOOL powerOff;
static BOOL lockReady;

static void *MapRegisters(DWORD pa)
{
    PHYSICAL_ADDRESS physical;
    physical.QuadPart = pa;
    return MmMapIoSpace(physical, MMIO_BYTES, FALSE);
}

static void ConfigureKeys(void)
{
    clocks->cken |= 1u << 19;
    keypad[0] = 0;
    gpio->GAFR0_L = (gpio->GAFR0_L & ~(3u << 26)) | (2u << 26);
    gpio->GAFR2_U = (gpio->GAFR2_U & ~(3u << 30)) | (1u << 30);
    gpio->GAFR3_L = (gpio->GAFR3_L & ~(3u << 6)) | (1u << 6);
    gpio->GPDR0 &= ~(1u << 13);
    gpio->GPDR2 &= ~(1u << 31);
    gpio->GPDR3 &= ~(1u << 3);
    keypad[0x48 / 4] = 0x10; /* Factory value; both edges also debounce in software. */
    keypad[0] = KPC_POLL;
}

static DWORD WINAPI KeyThread(void *unused)
{
    MK500_KEY_EVENT events[3];
    DWORD kpdk, raw, before, count, i, bit;
    (void)unused;
    while (WaitForSingleObject(stopEvent, 10) == WAIT_TIMEOUT) {
        if (powerOff) continue;
        kpdk = keypad[2]; /* KPDK; reading also acknowledges the direct-key latch. */
        raw = ((kpdk >> 2) & 1u) | (((kpdk >> 7) & 1u) << 1) | (((kpdk >> 6) & 1u) << 2);
        EnterCriticalSection(&stateLock);
        before = keyState.down;
        count = MK500KeysStep(&keyState, raw, GetTickCount(), events);
        status.raw = raw;
        status.down = keyState.down;
        status.kpc = keypad[0];
        status.kpdk = kpdk;
        for (i = 0; i < count; ++i) {
            bit = 1u << events[i].index;
            if (events[i].flags & KEYEVENTF_KEYUP) ++status.releases[events[i].index];
            else if (before & bit) ++status.repeats[events[i].index];
            else ++status.presses[events[i].index];
        }
        LeaveCriticalSection(&stateLock);
        for (i = 0; i < count; ++i) {
            keybd_event((BYTE)events[i].vkey, (BYTE)events[i].scan, events[i].flags, 0);
            if (!(events[i].flags & KEYEVENTF_KEYUP) && !(before & (1u << events[i].index)))
                RETAILMSG(1, (L"MK500KEYS: DOWN key=%u VK=%02X\r\n", events[i].index, events[i].vkey));
        }
    }
    for (i = 0; i < 3; ++i) {
        if (keyState.down & (1u << i)) {
            static const BYTE vk[3] = {VK_UP, VK_RETURN, VK_DOWN};
            static const BYTE sc[3] = {0x48, 0x1C, 0x50};
            keybd_event(vk[i], sc[i], KEYEVENTF_KEYUP | (i == 1 ? 0 : KEYEVENTF_EXTENDEDKEY), 0);
        }
    }
    return 0;
}

BOOL KYS_Deinit(DWORD context)
{
    (void)context;
    if (stopEvent) SetEvent(stopEvent);
    if (thread) {
        /* Do not unmap MMIO while the polling thread can still use it. */
        if (WaitForSingleObject(thread, 2000) != WAIT_OBJECT_0) return FALSE;
        CloseHandle(thread); thread = NULL;
    }
    if (keypad) { keypad[0] = 0; MmUnmapIoSpace((void *)keypad, MMIO_BYTES); keypad = NULL; }
    if (gpio) { MmUnmapIoSpace((void *)gpio, MMIO_BYTES); gpio = NULL; }
    if (clocks) { MmUnmapIoSpace((void *)clocks, MMIO_BYTES); clocks = NULL; }
    if (stopEvent) { CloseHandle(stopEvent); stopEvent = NULL; }
    if (lockReady) { DeleteCriticalSection(&stateLock); lockReady = FALSE; }
    return TRUE;
}

DWORD KYS_Init(DWORD context)
{
    (void)context;
    if (thread) return 1;
    memset(&keyState, 0, sizeof(keyState));
    memset(&status, 0, sizeof(status));
    status.version = 1;
    powerOff = FALSE;
    InitializeCriticalSection(&stateLock); lockReady = TRUE;
    keypad = (volatile DWORD *)MapRegisters(KEYPAD_PA);
    gpio = (volatile BULVERDE_GPIO_REG *)MapRegisters(BULVERDE_BASE_REG_PA_GPIO);
    clocks = (volatile BULVERDE_CLKMGR_REG *)MapRegisters(BULVERDE_BASE_REG_PA_CLKMGR);
    stopEvent = CreateEvent(NULL, TRUE, FALSE, NULL);
    if (!keypad || !gpio || !clocks || !stopEvent) goto failure;
    ConfigureKeys();
    thread = CreateThread(NULL, 0, KeyThread, NULL, CREATE_SUSPENDED, NULL);
    if (!thread) goto failure;
    CeSetThreadPriority(thread, 150);
    ResumeThread(thread);
    RETAILMSG(1, (L"MK500KEYS: GPIO13/99/95; Up/Enter/Down; poll=10ms debounce=20ms\r\n"));
    return 1;
failure:
    RETAILMSG(1, (L"MK500KEYS: initialization failed error=%u\r\n", GetLastError()));
    KYS_Deinit(0);
    return 0;
}

DWORD KYS_Open(DWORD context, DWORD access, DWORD share)
{ (void)access; (void)share; return context; }
BOOL KYS_Close(DWORD context) { (void)context; return TRUE; }
void KYS_PowerDown(DWORD context) { (void)context; powerOff = TRUE; }
void KYS_PowerUp(DWORD context) { (void)context; powerOff = FALSE; }

BOOL KYS_IOControl(DWORD context, DWORD code, BYTE *input, DWORD inputBytes,
                   BYTE *output, DWORD outputBytes, DWORD *actual)
{
    MK500_KEYS_STATUS snapshot;
    (void)context; (void)input; (void)inputBytes;
    if (actual) *actual = 0;
    if (code != IOCTL_MK500_KEYS_STATUS) { SetLastError(ERROR_NOT_SUPPORTED); return FALSE; }
    if (!output || outputBytes < sizeof(snapshot)) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return FALSE; }
    EnterCriticalSection(&stateLock);
    snapshot = status;
    LeaveCriticalSection(&stateLock);
    if (!CeSafeCopyMemory(output, &snapshot, sizeof(snapshot))) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    if (actual) *actual = sizeof(snapshot);
    return TRUE;
}

BOOL WINAPI DllMain(HANDLE instance, DWORD reason, void *reserved)
{ (void)reserved; if (reason == DLL_PROCESS_ATTACH) DisableThreadLibraryCalls(instance); return TRUE; }
