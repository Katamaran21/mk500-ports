#ifndef MK500_KEY_LOGIC_H
#define MK500_KEY_LOGIC_H
#include <windows.h>

typedef struct {
    DWORD raw, down;
    DWORD changedAt[3], repeatAt[3];
} MK500_KEY_STATE;

typedef struct {
    DWORD index, vkey, scan, flags;
} MK500_KEY_EVENT;

DWORD MK500KeysStep(MK500_KEY_STATE *state, DWORD raw, DWORD now, MK500_KEY_EVENT *events);
#endif
