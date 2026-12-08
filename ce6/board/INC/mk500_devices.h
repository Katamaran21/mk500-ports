#ifndef MK500_DEVICES_H
#define MK500_DEVICES_H

#include <windows.h>
#include <winioctl.h>

#define IOCTL_MK500_KEYS_STATUS CTL_CODE(FILE_DEVICE_UNKNOWN, 0x802, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_MK500_AUDIO_STATUS CTL_CODE(FILE_DEVICE_UNKNOWN, 0x803, METHOD_BUFFERED, FILE_ANY_ACCESS)

typedef struct {
    DWORD version, raw, down, kpc, kpdk;
    DWORD presses[3], releases[3], repeats[3];
} MK500_KEYS_STATUS;

typedef struct {
    DWORD version, initialized, playing, sampleRate, volume;
    DWORD dmaChannel, dmaStatus, dmaCompletions, dmaErrors, codecErrors;
    DWORD vendor, power3c, power3e, speaker, pcmRoute, digitizer;
} MK500_AUDIO_STATUS;

#endif
