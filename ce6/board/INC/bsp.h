#ifndef MK500_RAM_BSP_H
#define MK500_RAM_BSP_H
#include <windows.h>
#include <ceddk.h>
#include <nkintr.h>
#include <oal.h>
#include <bulverde.h>
#include <mk500_handoff.h>
#define MK500_RAM_VA 0x8C000000u
#define MK500_TIMER_HZ 3250000u
#define MK500_TIMER_COUNTS_MS 3250u
BOOL MK500DisplayInit(void);
void MK500DisplayWrite(WCHAR character);
BOOL MK500DisplayIoctl(UINT32, VOID *, UINT32, VOID *, UINT32, UINT32 *);
#endif
