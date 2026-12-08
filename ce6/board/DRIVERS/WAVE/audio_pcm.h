#ifndef MK500_AUDIO_PCM_H
#define MK500_AUDIO_PCM_H
#include <windows.h>
#include <mmsystem.h>

BOOL MK500AudioFormat(const WAVEFORMATEX *format);
void MK500PcmConvert(short *destination, const BYTE *source, DWORD frames, DWORD channels, DWORD bits);
DWORD MK500AudioFill(PWAVEHDR header, DWORD *destination, DWORD capacity, DWORD channels, DWORD bits, DWORD *sourceBytes);
PWAVEHDR MK500AudioComplete(PWAVEHDR header, DWORD sourceBytes);
#endif
