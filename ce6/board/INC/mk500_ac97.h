#ifndef MK500_AC97_H
#define MK500_AC97_H
#include <windows.h>

/* Shared named mutex protects the complete pipelined codec transaction.
 * Callers map their own MMIO. Begin/End also protect multi-register operations;
 * the mutex is recursive for Read/Write/Update inside such an operation.
 */
BOOL MK500CodecBegin(void);
void MK500CodecEnd(void);
BOOL MK500CodecRead(volatile DWORD *ac97, volatile DWORD *counter, UINT reg, WORD *value);
BOOL MK500CodecWrite(volatile DWORD *ac97, volatile DWORD *counter, UINT reg, WORD value);
BOOL MK500CodecUpdate(volatile DWORD *ac97, volatile DWORD *counter, UINT reg, WORD mask, WORD value);
DWORD MK500CodecErrors(void);
#endif
