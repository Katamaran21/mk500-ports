/* Three independent keys: debounce both edges, repeat arrows, never repeat Enter. */
#include "key_logic.h"

DWORD MK500KeysStep(MK500_KEY_STATE *state, DWORD raw, DWORD now, MK500_KEY_EVENT *events)
{
    static const DWORD vkeys[3] = {VK_UP, VK_RETURN, VK_DOWN};
    static const DWORD scans[3] = {0x48, 0x1C, 0x50};
    DWORD i, bit, count = 0, flags;
    raw &= 7u;
    for (i = 0; i < 3; ++i) {
        bit = 1u << i;
        if ((raw ^ state->raw) & bit) state->changedAt[i] = now;
        flags = 0xFFFFFFFFu;
        if (((raw ^ state->down) & bit) && (DWORD)(now - state->changedAt[i]) >= 20) {
            state->down ^= bit;
            if (raw & bit) {
                flags = 0;
                state->repeatAt[i] = now + 500;
            } else flags = KEYEVENTF_KEYUP;
        } else if (i != 1 && (state->down & raw & bit) && (LONG)(now - state->repeatAt[i]) >= 0) {
            flags = 0;
            /* One repeat per observation; never burst after a delayed poll. */
            state->repeatAt[i] = now + 100;
        }
        if (flags != 0xFFFFFFFFu) {
            events[count].index = i;
            events[count].vkey = vkeys[i];
            events[count].scan = scans[i];
            events[count].flags = flags | (i == 1 ? 0 : KEYEVENTF_EXTENDEDKEY);
            ++count;
        }
    }
    state->raw = raw;
    return count;
}
