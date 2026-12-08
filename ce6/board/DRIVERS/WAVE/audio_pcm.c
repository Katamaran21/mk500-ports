/* PCM conversion and queue accounting, separate from MMIO and AC-link policy. */
#include "audio_pcm.h"

BOOL MK500AudioFormat(const WAVEFORMATEX *format)
{
    DWORD block;
    if (!format || format->wFormatTag != WAVE_FORMAT_PCM ||
        (format->nChannels != 1 && format->nChannels != 2) ||
        (format->wBitsPerSample != 8 && format->wBitsPerSample != 16)) return FALSE;
    switch (format->nSamplesPerSec) {
    case 8000: case 11025: case 16000: case 22050: case 32000: case 44100: case 48000: break;
    default: return FALSE;
    }
    block = format->nChannels * (format->wBitsPerSample / 8);
    return format->nBlockAlign == block && format->nAvgBytesPerSec == format->nSamplesPerSec * block;
}

void MK500PcmConvert(short *destination, const BYTE *source, DWORD frames, DWORD channels, DWORD bits)
{
    DWORD i, advance = channels * (bits / 8);
    short left, right;
    for (i = 0; i < frames; ++i) {
        if (bits == 8) {
            left = (short)(((int)source[0] - 128) * 256);
            right = channels == 1 ? left : (short)(((int)source[1] - 128) * 256);
        } else {
            /* Byte loads also handle unaligned application PCM buffers. */
            left = (short)((WORD)source[0] | ((WORD)source[1] << 8));
            right = channels == 1 ? left : (short)((WORD)source[2] | ((WORD)source[3] << 8));
        }
        destination[0] = left; destination[1] = right;
        destination += 2; source += advance;
    }
}

DWORD MK500AudioFill(PWAVEHDR header, DWORD *destination, DWORD capacity, DWORD channels, DWORD bits, DWORD *sourceBytes)
{
    DWORD frameBytes = channels * (bits / 8), used = 0, frames, available, count;
    *sourceBytes = 0;
    while (header && used < capacity) {
        if (header->reserved >= header->dwBufferLength) { header = header->lpNext; continue; }
        available = header->dwBufferLength - header->reserved;
        frames = available / frameBytes;
        if (!frames) {
            /* A short final frame is consumed as silence, never read past its buffer. */
            destination[used++] = 0;
            header->reserved += available;
            *sourceBytes += available;
            continue;
        }
        count = min(frames, capacity - used);
        MK500PcmConvert((short *)(destination + used), (const BYTE *)header->lpData + header->reserved,
                        count, channels, bits);
        used += count;
        count *= frameBytes;
        header->reserved += count;
        *sourceBytes += count;
    }
    return used;
}

PWAVEHDR MK500AudioComplete(PWAVEHDR header, DWORD sourceBytes)
{
    DWORD available, count;
    while (header) {
        if (header->dwBytesRecorded >= header->reserved) { header = header->lpNext; continue; }
        if (!sourceBytes) break;
        available = header->reserved - header->dwBytesRecorded;
        count = min(available, sourceBytes);
        header->dwBytesRecorded += count;
        sourceBytes -= count;
        if (header->dwBytesRecorded >= header->reserved) header = header->lpNext;
    }
    return header;
}
