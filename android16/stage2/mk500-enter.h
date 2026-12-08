/* MK500 centre key (GPIO99 / DKIN7), recovered from working CE6 B4.
 * SPDX-License-Identifier: GPL-2.0 */
#ifndef MK500_ENTER_H
#define MK500_ENTER_H

#ifndef MK500_ENTER_READ
#define MK500_ENTER_READ(base, offset) (*(volatile unsigned int *)((unsigned char *)(base) + (offset)))
#define MK500_ENTER_WRITE(base, offset, value) (MK500_ENTER_READ(base, offset) = (value))
#endif

#define MK500_ENTER_KPC_POLL 0x200001c2u
#define MK500_ENTER_INPUT_NAME "MK500 PXA270 Enter"

static inline void mk500_enter_configure(void *keypad, void *gpio, void *clocks)
{
    MK500_ENTER_WRITE(clocks, 4, MK500_ENTER_READ(clocks, 4) | (1u << 19));
    MK500_ENTER_WRITE(keypad, 0, 0);
    /* Own GPIO99 only: preserve other direct keys, touch GPIO101 and SD. */
    MK500_ENTER_WRITE(gpio, 0x6c, (MK500_ENTER_READ(gpio, 0x6c) & ~(3u << 6)) | (1u << 6));
    MK500_ENTER_WRITE(gpio, 0x10c, MK500_ENTER_READ(gpio, 0x10c) & ~(1u << 3));
    MK500_ENTER_WRITE(keypad, 0x48, 0x10);
    MK500_ENTER_WRITE(keypad, 0, MK500_ENTER_KPC_POLL);
}

struct mk500_enter_state { unsigned int raw, down, changed_at; };

/* -1 = no edge; 1 = down; 0 = up. A held Enter does not repeat. */
static inline int mk500_enter_step(struct mk500_enter_state *state,
                                  unsigned int kpdk, unsigned int now)
{
    unsigned int raw = (kpdk >> 7) & 1u;
    if (raw != state->raw) state->changed_at = now;
    state->raw = raw;
    if (raw != state->down && (unsigned int)(now - state->changed_at) >= 20u) {
        state->down = raw;
        return raw;
    }
    return -1;
}

#endif
