/* PXA270 AC-link access shared by the touch and playback drivers.
 * Preserve the two-read sequence used by the hardware-confirmed touch PDD.
 * No controller reset, GPIO reconfiguration or codec power policy lives here.
 */
#include <windows.h>
#include <mk500_ac97.h>

#define GSR (0x01Cu / 4)
#define CAR (0x020u / 4)
#define SDONE (1u << 18)
#define CDONE (1u << 19)
#define RDCS (1u << 15)
#define COUNTS_MS 3250u

static HANDLE codecMutex;
static volatile LONG errors;

static BOOL Failure(void)
{
    InterlockedIncrement(&errors);
    SetLastError(ERROR_TIMEOUT);
    return FALSE;
}

BOOL MK500CodecBegin(void)
{
    DWORD result;
    if (!codecMutex) return Failure();
    result = WaitForSingleObject(codecMutex, 100);
    if (result == WAIT_OBJECT_0) return TRUE;
    if (result == WAIT_ABANDONED) ReleaseMutex(codecMutex);
    return Failure();
}

void MK500CodecEnd(void) { ReleaseMutex(codecMutex); }
DWORD MK500CodecErrors(void) { return (DWORD)errors; }

static BOOL WaitStatus(volatile DWORD *ac97, volatile DWORD *counter, DWORD mask)
{
    DWORD start = *counter, budget = 200000;
    while (!(ac97[GSR] & mask)) {
        if (!--budget || (DWORD)(*counter - start) >= 5 * COUNTS_MS) return FALSE;
    }
    return TRUE;
}

static BOOL ReserveCodec(volatile DWORD *ac97, volatile DWORD *counter)
{
    DWORD start = *counter, budget = 200000;
    while (ac97[CAR] & 1u) {
        if (!--budget || (DWORD)(*counter - start) >= 5 * COUNTS_MS) return FALSE;
    }
    return TRUE;
}

static BOOL ReadRaw(volatile DWORD *ac97, volatile DWORD *counter, UINT reg, WORD *value)
{
    volatile DWORD *address = ac97 + (0x200u + (reg << 1)) / 4;
    DWORD ignored;
    if (!ReserveCodec(ac97, counter)) return FALSE;
    ac97[GSR] = SDONE | RDCS;
    ignored = *address;
    if (!WaitStatus(ac97, counter, SDONE)) goto failure;
    ac97[GSR] = SDONE;
    *value = (WORD)*address;
    if (!WaitStatus(ac97, counter, SDONE) || (ac97[GSR] & RDCS)) goto failure;
    ac97[GSR] = SDONE | CDONE;
    (void)ignored;
    return TRUE;
failure:
    ac97[CAR] = 0;
    return FALSE;
}

static BOOL WriteRaw(volatile DWORD *ac97, volatile DWORD *counter, UINT reg, WORD value)
{
    if (!ReserveCodec(ac97, counter)) return FALSE;
    ac97[GSR] = CDONE;
    ac97[(0x200u + (reg << 1)) / 4] = value;
    if (!WaitStatus(ac97, counter, CDONE)) {
        ac97[CAR] = 0;
        return FALSE;
    }
    ac97[GSR] = CDONE;
    return TRUE;
}

static BOOL Valid(volatile DWORD *ac97, volatile DWORD *counter, UINT reg)
{ return ac97 && counter && !(reg & 1u) && reg <= 0x7Eu; }

BOOL MK500CodecRead(volatile DWORD *ac97, volatile DWORD *counter, UINT reg, WORD *value)
{
    BOOL result;
    if (!Valid(ac97, counter, reg) || !value) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    if (!MK500CodecBegin()) return FALSE;
    result = ReadRaw(ac97, counter, reg, value);
    MK500CodecEnd();
    return result ? TRUE : Failure();
}

BOOL MK500CodecWrite(volatile DWORD *ac97, volatile DWORD *counter, UINT reg, WORD value)
{
    BOOL result;
    if (!Valid(ac97, counter, reg)) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    if (!MK500CodecBegin()) return FALSE;
    result = WriteRaw(ac97, counter, reg, value);
    MK500CodecEnd();
    return result ? TRUE : Failure();
}

BOOL MK500CodecUpdate(volatile DWORD *ac97, volatile DWORD *counter, UINT reg, WORD mask, WORD value)
{
    WORD current;
    BOOL result;
    if (!Valid(ac97, counter, reg)) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    if (!MK500CodecBegin()) return FALSE;
    result = ReadRaw(ac97, counter, reg, &current) &&
             WriteRaw(ac97, counter, reg, (WORD)((current & ~mask) | (value & mask)));
    MK500CodecEnd();
    return result ? TRUE : Failure();
}

BOOL WINAPI DllMain(HANDLE instance, DWORD reason, void *reserved)
{
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(instance);
        codecMutex = CreateMutex(NULL, FALSE, L"MK500.AC97.Transaction.v1");
        if (!codecMutex) return FALSE;
    } else if (reason == DLL_PROCESS_DETACH && codecMutex) CloseHandle(codecMutex);
    return TRUE;
}
