/* MK500 WM9713 playback PDD for the CE6 Wave MDD.
 * Factory wavedev.dll confirms PCM-out FIFO 40500040, DMA1 / DRCMR12,
 * WM9713 VRA/rate registers and the speaker amplifier on GPIO52.
 * Two runtime-allocated uncached 4 KiB pages; no factory A0000000 buffers.
 * AC-link transactions share mk500_ac97.dll with touch.dll. Never reset
 * the controller/codec, alter the link clock or write digitizer registers.
 */
#include <windows.h>
#include <ceddk.h>
#include <nkintr.h>
#include <bulverde.h>
#include <waveddsi.h>
#include <mk500_ac97.h>
#include <mk500_devices.h>
#include "audio_pcm.h"

#define MMIO_BYTES 0x1000u
#define AC97_PA 0x40500000u
#define DMA_PA 0x40000000u
#define FIFO_PA 0x40500040u
#define DMA_CHANNEL 1u
#define DMA_REQUEST 12u
#define BUFFER_BYTES 4096u
#define BUFFER_FRAMES (BUFFER_BYTES / 4)
#define DCSR_RUN 0x80000000u
#define DCSR_NOFETCH 0x40000000u
#define DCSR_BUSERR 1u
#define DCSR_END 4u
#define DCSR_STOP 8u
#define DCMD_OUTPUT 0x9023C000u
#define AMPLIFIER (1u << 20) /* GPIO52 = GPDR1[20], active high. */

DWORD gIntrAudio = SYSINTR_UNDEFINED;
static volatile BULVERDE_DMA_REG *dma;
static volatile DWORD *ac97;
static volatile BULVERDE_OST_REG *timer;
static volatile BULVERDE_GPIO_REG *gpio;
static BYTE *buffers;
static DWORD bufferPA, frames[2], sourceBytes[2], active, freePage, resumeOffset;
static PWAVEHDR currentHeader;
static WAVEFORMATEX format;
static CRITICAL_SECTION audioLock;
static BOOL lockReady, initialized, opened, running, paused, stoppedEvent, dmaOwned;
static DWORD pausedInterrupts;
static volatile BOOL powerOff;
static MK500_AUDIO_STATUS status;
static DWORD volume = 0x80008000u;

static void *MapRegisters(DWORD address)
{
    PHYSICAL_ADDRESS physical;
    physical.QuadPart = address;
    return MmMapIoSpace(physical, MMIO_BYTES, FALSE);
}

static BOOL CodecRead(UINT reg, WORD *value)
{ return MK500CodecRead(ac97, &timer->oscr0, reg, value); }
static BOOL CodecWrite(UINT reg, WORD value)
{ return MK500CodecWrite(ac97, &timer->oscr0, reg, value); }
static BOOL CodecUpdate(UINT reg, WORD mask, WORD value)
{ return MK500CodecUpdate(ac97, &timer->oscr0, reg, mask, value); }

static BOOL SpeakerVolume(BOOL mute)
{
    WORD left = (WORD)volume, right = (WORD)(volume >> 16);
    WORD value = (WORD)(((31u - (left >> 11)) << 8) | (31u - (right >> 11)));
    if (mute || !left) value |= 0x8000;
    if (mute || !right) value |= 0x0080;
    return CodecUpdate(0x02, 0x9F9F, value);
}

static BOOL ConfigurePlayback(void)
{
    WORD digitizerBefore, digitizerAfter;
    if (!CodecRead(0x78, &digitizerBefore)) return FALSE;
    /* WM9713 master bias, thermal protection, VMID, stereo DAC and speaker mixer.
     * Mask excludes the touch ADC power bit (8000), PLL and other converters.
     */
    if (!SpeakerVolume(TRUE) || !CodecUpdate(0x26, 0x2E00, 0) ||
        !CodecUpdate(0x3C, 0x64C2, 0) || !CodecUpdate(0x3E, 0x0180, 0) ||
        !CodecUpdate(0x1C, 0x3F00, 0x1B00) || /* L/R speaker inputs = Speaker Mixer. */
        !CodecUpdate(0x0C, 0xFF1F, 0xA000) || /* PCM to speaker, HP/mono paths muted. */
        !CodecUpdate(0x06, 0x4000, 0x4000) || !CodecUpdate(0x08, 0x4000, 0x4000) ||
        !CodecUpdate(0x0A, 0x0800, 0x0800) || !CodecUpdate(0x18, 0x0800, 0x0800) ||
        !CodecUpdate(0x1A, 0x0800, 0x0800) || !CodecUpdate(0x2A, 1, 1) ||
        !CodecWrite(0x2C, (WORD)format.nSamplesPerSec) ||
        !CodecRead(0x78, &digitizerAfter)) return FALSE;
    if (digitizerBefore != digitizerAfter) {
        RETAILMSG(1, (L"MK500AUDIO: digitizer config changed unexpectedly %04X -> %04X\r\n", digitizerBefore, digitizerAfter));
        return FALSE;
    }
    gpio->GAFR1_U &= ~(3u << 8);
    gpio->GPDR1 |= AMPLIFIER;
    gpio->GPCR1 = AMPLIFIER;
    ac97[0] &= ~8u; /* Keep FIFO error IRQ disabled; DMA completion drives the MDD. */
    ac97[0x10 / 4] = 0x10; /* Acknowledge only PCM-out FIFO error, write-one-to-clear. */
    return TRUE;
}

static BOOL StopDMA(void)
{
    DWORD start, budget = 200000;
    if (!dma || !timer) return TRUE;
    dma->dcsr[DMA_CHANNEL] = DCSR_NOFETCH; /* Clear RUN without clearing pending status. */
    start = timer->oscr0;
    while (!(dma->dcsr[DMA_CHANNEL] & DCSR_STOP)) {
        if (!--budget || (DWORD)(timer->oscr0 - start) >= 5 * 3250u) {
            ++status.dmaErrors;
            RETAILMSG(1, (L"MK500AUDIO: DMA1 stop timeout DCSR=%08X\r\n", dma->dcsr[DMA_CHANNEL]));
            return FALSE;
        }
    }
    return TRUE;
}

static void StartDMA(DWORD page, DWORD offset)
{
    DWORD bytes = frames[page] * 4 - offset;
    active = page; resumeOffset = offset;
    dma->dcsr[DMA_CHANNEL] = DCSR_NOFETCH | 7u;
    dma->ddg[DMA_CHANNEL].dsadr = bufferPA + page * BUFFER_BYTES + offset;
    dma->ddg[DMA_CHANNEL].dtadr = FIFO_PA;
    dma->ddg[DMA_CHANNEL].dcmd = DCMD_OUTPUT | bytes;
    dma->drcmr[DMA_REQUEST] = 0x80u | DMA_CHANNEL;
    running = TRUE;
    dma->dcsr[DMA_CHANNEL] = DCSR_RUN | DCSR_NOFETCH;
}

static void FillPage(PWAVEHDR header, DWORD page)
{
    frames[page] = MK500AudioFill(header, (DWORD *)(buffers + page * BUFFER_BYTES), BUFFER_FRAMES,
                                 format.nChannels, format.wBitsPerSample, &sourceBytes[page]);
}

static void ClearPlayback(void)
{
    running = paused = stoppedEvent = FALSE;
    currentHeader = NULL;
    frames[0] = frames[1] = sourceBytes[0] = sourceBytes[1] = resumeOffset = 0;
    pausedInterrupts = 0;
    if (dma) dma->dcsr[DMA_CHANNEL] = DCSR_NOFETCH | 7u;
}

AUDIO_STATE PDD_AudioGetInterruptType(void)
{
    DWORD flags, next;
    AUDIO_STATE result = AUDIO_STATE_IGNORE;
    PWAVEHDR header;
    EnterCriticalSection(&audioLock);
    flags = dma->dcsr[DMA_CHANNEL];
    status.dmaStatus = flags;
    if (paused) {
        pausedInterrupts |= flags & (DCSR_END | DCSR_BUSERR);
        dma->dcsr[DMA_CHANNEL] = DCSR_NOFETCH | 7u;
    } else if (stoppedEvent) {
        stoppedEvent = FALSE;
        result = AUDIO_STATE_OUT_STOPPED;
    } else if (initialized && !powerOff && !paused && running) {
        flags |= pausedInterrupts;
        pausedInterrupts = 0;
        if (flags & DCSR_BUSERR) {
            ++status.dmaErrors;
            StopDMA();
            RETAILMSG(1, (L"MK500AUDIO: DMA1 bus error DCSR=%08X\r\n", flags));
            /* Cancel the queued sound and return its buffers; report the hardware error. */
            for (header = currentHeader; header; header = header->lpNext) header->dwBytesRecorded = header->dwBufferLength;
            ClearPlayback();
            result = AUDIO_STATE_OUT_PLAYING;
        } else if (flags & DCSR_END) {
            dma->dcsr[DMA_CHANNEL] = DCSR_NOFETCH | 7u;
            ++status.dmaCompletions;
            currentHeader = MK500AudioComplete(currentHeader, sourceBytes[active]);
            frames[active] = sourceBytes[active] = 0;
            freePage = active;
            next = active ^ 1u;
            running = FALSE;
            if (frames[next]) StartDMA(next, 0);
            /* Buffer completion is reported only after its DMA transfer. */
            result = AUDIO_STATE_OUT_PLAYING;
        }
    }
    LeaveCriticalSection(&audioLock);
    return result;
}

static MMRESULT GetCaps(void *output, DWORD bytes)
{
    WAVEOUTCAPS caps;
    if (!output && !bytes) return MMSYSERR_NOERROR; /* Device-count query. */
    if (!output) return MMSYSERR_INVALPARAM;
    memset(&caps, 0, sizeof(caps));
    caps.wMid = 1; caps.wPid = 1; caps.vDriverVersion = 0x0100;
    lstrcpy(caps.szPname, L"MK500 WM9713 speaker");
    caps.dwFormats = WAVE_FORMAT_1M08 | WAVE_FORMAT_1S08 | WAVE_FORMAT_1M16 | WAVE_FORMAT_1S16 |
                     WAVE_FORMAT_2M08 | WAVE_FORMAT_2S08 | WAVE_FORMAT_2M16 | WAVE_FORMAT_2S16 |
                     WAVE_FORMAT_4M08 | WAVE_FORMAT_4S08 | WAVE_FORMAT_4M16 | WAVE_FORMAT_4S16;
    caps.wChannels = 2;
    caps.dwSupport = WAVECAPS_VOLUME | WAVECAPS_LRVOLUME;
    memcpy(output, &caps, min(bytes, sizeof(caps)));
    return MMSYSERR_NOERROR;
}

MMRESULT PDD_WaveProc(WAPI_INOUT direction, DWORD code, DWORD param1, DWORD param2)
{
    MMRESULT result = MMSYSERR_NOERROR;
    PWAVEHDR header = (PWAVEHDR)param1;
    DWORD offset;
    if (direction != WAPI_OUT) return MMSYSERR_NOTSUPPORTED; /* This board test supplies playback only. */
    EnterCriticalSection(&audioLock);
    switch (code) {
    case WPDM_GETDEVCAPS: result = GetCaps((void *)param1, param2); break;
    case WPDM_OPEN:
        if (!MK500AudioFormat((const WAVEFORMATEX *)param1)) result = WAVERR_BADFORMAT;
        else if (!param2) {
            if (opened) result = MMSYSERR_ALLOCATED;
            else {
                format = *(const WAVEFORMATEX *)param1;
                if (!ConfigurePlayback()) result = MMSYSERR_ERROR;
                else opened = TRUE;
            }
        }
        break;
    case WPDM_START:
        if (!opened || powerOff || !header) { result = MMSYSERR_NOTENABLED; break; }
        if (!StopDMA()) { result = MMSYSERR_ERROR; break; }
        ClearPlayback();
        currentHeader = header;
        FillPage(header, 0); FillPage(header, 1);
        if (!SpeakerVolume(FALSE)) { result = MMSYSERR_ERROR; break; }
        gpio->GPSR1 = AMPLIFIER;
        if (frames[0]) StartDMA(0, 0);
        else { stoppedEvent = TRUE; SetInterruptEvent(gIntrAudio); }
        break;
    case WPDM_CONTINUE:
        currentHeader = header;
        if (!paused) {
            FillPage(header, freePage);
            if (!running && frames[freePage]) StartDMA(freePage, 0);
        }
        break;
    case WPDM_ENDOFDATA:
        /* Completion accounting ensures both pages have played before this message. */
        if (!running) { stoppedEvent = TRUE; SetInterruptEvent(gIntrAudio); }
        break;
    case WPDM_STANDBY:
        if (!running) {
            Sleep(3); /* Drain at most 16 stereo frames at the lowest supported rate. */
            SpeakerVolume(TRUE);
            gpio->GPCR1 = AMPLIFIER;
            ClearPlayback();
        }
        break;
    case WPDM_STOP: case WPDM_CLOSE:
        if (!StopDMA()) result = MMSYSERR_ERROR;
        else {
            ClearPlayback();
            SpeakerVolume(TRUE);
            gpio->GPCR1 = AMPLIFIER;
            if (code == WPDM_CLOSE) opened = FALSE;
        }
        break;
    case WPDM_PAUSE:
        if (running && !paused) {
            if (!StopDMA()) { result = MMSYSERR_ERROR; break; }
            offset = dma->ddg[DMA_CHANNEL].dsadr - (bufferPA + active * BUFFER_BYTES);
            if (offset > frames[active] * 4) { result = MMSYSERR_ERROR; break; }
            resumeOffset = offset & ~3u;
            pausedInterrupts |= dma->dcsr[DMA_CHANNEL] & (DCSR_END | DCSR_BUSERR);
            dma->dcsr[DMA_CHANNEL] = DCSR_NOFETCH | 7u;
        }
        paused = TRUE;
        break;
    case WPDM_RESTART:
        currentHeader = header;
        paused = FALSE;
        if (running) {
            if (pausedInterrupts || resumeOffset >= frames[active] * 4) {
                if (resumeOffset >= frames[active] * 4) pausedInterrupts |= DCSR_END;
                SetInterruptEvent(gIntrAudio);
            }
            else StartDMA(active, resumeOffset);
        } else if (header) {
            FillPage(header, 0); FillPage(header, 1);
            if (frames[0]) StartDMA(0, 0);
        }
        break;
    case WPDM_GETVOLUME:
        if (!param1) result = MMSYSERR_INVALPARAM;
        else *(DWORD *)param1 = volume;
        break;
    case WPDM_SETVOLUME:
        volume = param1;
        if (!SpeakerVolume(!running)) result = MMSYSERR_ERROR;
        break;
    default: result = MMSYSERR_NOTSUPPORTED; break;
    }
    status.playing = running && !paused;
    status.sampleRate = format.nSamplesPerSec;
    status.volume = volume;
    LeaveCriticalSection(&audioLock);
    return result;
}

DWORD PDD_AudioMessage(UINT message, DWORD param1, DWORD param2)
{ (void)message; (void)param1; (void)param2; return MMSYSERR_NOTSUPPORTED; }

BOOL PDD_IoControl(PDWORD openData, DWORD code, BYTE *input, DWORD inputBytes,
                    BYTE *output, DWORD outputBytes, DWORD *actual)
{
    MK500_AUDIO_STATUS snapshot;
    WORD value;
    (void)openData; (void)input; (void)inputBytes;
    if (actual) *actual = 0;
    if (code != IOCTL_MK500_AUDIO_STATUS) { SetLastError(ERROR_NOT_SUPPORTED); return FALSE; }
    if (!output || outputBytes < sizeof(snapshot)) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return FALSE; }
    EnterCriticalSection(&audioLock);
    snapshot = status;
    snapshot.playing = running && !paused;
    snapshot.dmaStatus = dma->dcsr[DMA_CHANNEL];
    if (CodecRead(0x3C, &value)) snapshot.power3c = value;
    if (CodecRead(0x3E, &value)) snapshot.power3e = value;
    if (CodecRead(0x02, &value)) snapshot.speaker = value;
    if (CodecRead(0x0C, &value)) snapshot.pcmRoute = value;
    if (CodecRead(0x78, &value)) snapshot.digitizer = value;
    snapshot.codecErrors = MK500CodecErrors();
    LeaveCriticalSection(&audioLock);
    if (!CeSafeCopyMemory(output, &snapshot, sizeof(snapshot))) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    if (actual) *actual = sizeof(snapshot);
    return TRUE;
}

BOOL PDD_AudioInitialize(DWORD index)
{
    DWORD irq = IRQ_DMAC, bytes;
    WORD vendor1, vendor2;
    (void)index;
    if (initialized) return TRUE;
    memset(&status, 0, sizeof(status)); status.version = 1;
    InitializeCriticalSection(&audioLock); lockReady = TRUE;
    dma = (volatile BULVERDE_DMA_REG *)MapRegisters(DMA_PA);
    ac97 = (volatile DWORD *)MapRegisters(AC97_PA);
    timer = (volatile BULVERDE_OST_REG *)MapRegisters(BULVERDE_BASE_REG_PA_OST);
    gpio = (volatile BULVERDE_GPIO_REG *)MapRegisters(BULVERDE_BASE_REG_PA_GPIO);
    if (!dma || !ac97 || !timer || !gpio) goto failure;
    if ((dma->dcsr[DMA_CHANNEL] & DCSR_RUN) || !(ac97[0x1C / 4] & 0x100)) goto failure;
    if (!CodecRead(0x7C, &vendor1) || !CodecRead(0x7E, &vendor2) ||
        vendor1 != 0x574D || vendor2 != 0x4C13) goto failure;
    status.vendor = ((DWORD)vendor1 << 16) | vendor2;
    buffers = (BYTE *)AllocPhysMem(BUFFER_BYTES * 2, PAGE_READWRITE | PAGE_NOCACHE, 0, 0, &bufferPA);
    if (!buffers || bufferPA < 0xA0000000u || bufferPA > 0xA4000000u - BUFFER_BYTES * 2) goto failure;
    if (!KernelIoControl(IOCTL_HAL_REQUEST_SYSINTR, &irq, sizeof(irq), &gIntrAudio, sizeof(gIntrAudio), &bytes) ||
        bytes != sizeof(gIntrAudio) || gIntrAudio == SYSINTR_UNDEFINED) goto failure;
    dmaOwned = TRUE;
    format.wFormatTag = WAVE_FORMAT_PCM; format.nChannels = 2;
    format.nSamplesPerSec = 48000; format.wBitsPerSample = 16;
    format.nBlockAlign = 4; format.nAvgBytesPerSec = 192000;
    if (!ConfigurePlayback()) goto failure;
    ClearPlayback();
    dma->drcmr[DMA_REQUEST] = 0x80u | DMA_CHANNEL;
    status.initialized = initialized = TRUE;
    status.dmaChannel = DMA_CHANNEL; status.sampleRate = format.nSamplesPerSec; status.volume = volume;
    powerOff = FALSE;
    pfn_PDD_IoControl = PDD_IoControl;
    RETAILMSG(1, (L"MK500AUDIO: WM9713 playback; DMA1/DRCMR12 SYSINTR=%u buffers=%08X+8192\r\n", gIntrAudio, bufferPA));
    return TRUE;
failure:
    RETAILMSG(1, (L"MK500AUDIO: initialization failed; codec/DMA unavailable error=%u\r\n", GetLastError()));
    PDD_AudioDeinitialize();
    return FALSE;
}

void PDD_AudioDeinitialize(void)
{
    BOOL safe = !dmaOwned || StopDMA();
    initialized = opened = running = FALSE;
    if (gpio && dmaOwned) gpio->GPCR1 = AMPLIFIER;
    if (safe) {
        if (dma && dmaOwned && dma->drcmr[DMA_REQUEST] == (0x80u | DMA_CHANNEL)) dma->drcmr[DMA_REQUEST] = 0;
        if (buffers) { FreePhysMem(buffers); buffers = NULL; }
        if (gIntrAudio != SYSINTR_UNDEFINED) {
            KernelIoControl(IOCTL_HAL_RELEASE_SYSINTR, &gIntrAudio, sizeof(gIntrAudio), NULL, 0, NULL);
            gIntrAudio = SYSINTR_UNDEFINED;
        }
        if (dma) { MmUnmapIoSpace((void *)dma, MMIO_BYTES); dma = NULL; }
        if (ac97) { MmUnmapIoSpace((void *)ac97, MMIO_BYTES); ac97 = NULL; }
        if (timer) { MmUnmapIoSpace((void *)timer, MMIO_BYTES); timer = NULL; }
        if (gpio) { MmUnmapIoSpace((void *)gpio, MMIO_BYTES); gpio = NULL; }
    }
    dmaOwned = FALSE;
    if (lockReady) { DeleteCriticalSection(&audioLock); lockReady = FALSE; }
}

void PDD_AudioPowerHandler(BOOL off)
{
    /* Kernel power callback: no OS calls, mutex acquisition or codec waits. */
    powerOff = off;
    if (off) {
        if (dma) dma->dcsr[DMA_CHANNEL] = DCSR_NOFETCH;
        if (gpio) gpio->GPCR1 = AMPLIFIER;
    }
}
