/* Regression checks for the actual Enter register setup and edge state.
 * Test register arrays are ordinary RAM; no hardware MMIO is executed. */
static unsigned int keypad[1024], gpio[1024], clocks[1024];
static unsigned int before_keypad[1024], before_gpio[1024], before_clocks[1024];
static struct { void *base; unsigned int offset, value; } writes[8];
static unsigned int write_count;
static unsigned int register_read(void *base, unsigned int offset)
{ return *(unsigned int *)((unsigned char *)base + offset); }
static void register_write(void *base, unsigned int offset, unsigned int value)
{
    if (write_count < 8) {
        writes[write_count].base = base;
        writes[write_count].offset = offset;
        writes[write_count].value = value;
    }
    write_count++;
    *(unsigned int *)((unsigned char *)base + offset) = value;
}
#define MK500_ENTER_READ(base, offset) register_read(base, offset)
#define MK500_ENTER_WRITE(base, offset, value) register_write(base, offset, value)
#include "mk500-enter.h"
#define CHECK(condition) do { if (!(condition)) return __LINE__; } while (0)

static int check_register_preservation(void)
{
    unsigned int i;
    for (i = 0; i < 1024; i++) {
        keypad[i] = 0x8a7513c9u ^ (i * 0x10204081u);
        gpio[i] = 0x6714e3bdu ^ (i * 0x40810201u);
        clocks[i] = 0xabc567d8u ^ (i * 0x81020401u);
    }
    gpio[0x6c / 4] |= 3u << 6;
    gpio[0x10c / 4] |= 1u << 3;
    clocks[1] &= ~(1u << 19);
    for (i = 0; i < 1024; i++) {
        before_keypad[i] = keypad[i];
        before_gpio[i] = gpio[i];
        before_clocks[i] = clocks[i];
    }
    mk500_enter_configure(keypad, gpio, clocks);
    for (i = 0; i < 1024; i++) {
        unsigned int expected_keypad = before_keypad[i];
        unsigned int expected_gpio = before_gpio[i];
        unsigned int expected_clocks = before_clocks[i];
        if (i == 0) expected_keypad = 0x200001c2u;
        if (i == 0x48 / 4) expected_keypad = 0x10;
        if (i == 0x6c / 4) expected_gpio = (expected_gpio & ~(3u << 6)) | (1u << 6);
        if (i == 0x10c / 4) expected_gpio &= ~(1u << 3);
        if (i == 1) expected_clocks |= 1u << 19;
        CHECK(keypad[i] == expected_keypad);
        CHECK(gpio[i] == expected_gpio);
        CHECK(clocks[i] == expected_clocks);
    }
    CHECK(!(keypad[0] & 1u)); /* No direct-key IRQ. */
    return 0;
}

static int check_register_order(void)
{
    CHECK(write_count == 6);
    CHECK(writes[0].base == clocks && writes[0].offset == 4);
    CHECK(writes[1].base == keypad && writes[1].offset == 0 && writes[1].value == 0);
    CHECK(writes[2].base == gpio && writes[2].offset == 0x6c);
    CHECK(writes[3].base == gpio && writes[3].offset == 0x10c);
    CHECK(writes[4].base == keypad && writes[4].offset == 0x48 && writes[4].value == 0x10);
    CHECK(writes[5].base == keypad && writes[5].offset == 0 && writes[5].value == 0x200001c2u);
    return 0;
}

static int check_bounce(void)
{
    struct mk500_enter_state state = {0, 0, 0};
    CHECK(mk500_enter_step(&state, 0, 100) == -1);
    CHECK(mk500_enter_step(&state, 128, 110) == -1);
    CHECK(mk500_enter_step(&state, 0, 120) == -1);
    CHECK(mk500_enter_step(&state, 128, 130) == -1);
    CHECK(mk500_enter_step(&state, 128, 140) == -1);
    CHECK(mk500_enter_step(&state, 128, 150) == 1);
    CHECK(mk500_enter_step(&state, 128, 160) == -1);
    CHECK(mk500_enter_step(&state, 0, 210) == -1);
    CHECK(mk500_enter_step(&state, 128, 220) == -1);
    CHECK(mk500_enter_step(&state, 0, 230) == -1);
    CHECK(mk500_enter_step(&state, 0, 240) == -1);
    CHECK(mk500_enter_step(&state, 0, 250) == 0);
    CHECK(mk500_enter_step(&state, 0, 260) == -1);
    CHECK(state.down == 0);
    return 0;
}

static int check_hold(void)
{
    struct mk500_enter_state state = {0, 0, 0};
    unsigned int now;
    CHECK(mk500_enter_step(&state, 128, 0) == -1);
    CHECK(mk500_enter_step(&state, 128, 20) == 1);
    for (now = 30; now < 60000; now += 10)
        CHECK(mk500_enter_step(&state, 128, now) == -1);
    CHECK(mk500_enter_step(&state, 0, 60000) == -1);
    CHECK(mk500_enter_step(&state, 0, 60020) == 0);
    CHECK(mk500_enter_step(&state, 0, 60030) == -1);
    return 0;
}

static int check_other_keys(void)
{
    struct mk500_enter_state state = {0, 0, 0};
    unsigned int i;
    for (i = 0; i < 256; i++) {
        unsigned int raw = i & ~128u;
        CHECK(mk500_enter_step(&state, raw, i * 30) == -1);
    }
    CHECK(mk500_enter_step(&state, 0xc4, 8000) == -1);
    CHECK(mk500_enter_step(&state, 0xc4, 8020) == 1);
    CHECK(mk500_enter_step(&state, 0x84, 8040) == -1);
    CHECK(mk500_enter_step(&state, 0x44, 8060) == -1);
    CHECK(mk500_enter_step(&state, 0x04, 8080) == 0);
    return 0;
}

static int check_press_wrap(void)
{
    struct mk500_enter_state state = {0, 0, 0};
    unsigned int now = 0xfffffff0u;
    CHECK(mk500_enter_step(&state, 128, now) == -1);
    CHECK(mk500_enter_step(&state, 128, now + 19) == -1);
    CHECK(mk500_enter_step(&state, 128, now + 20) == 1);
    CHECK(mk500_enter_step(&state, 128, now + 30) == -1);
    return 0;
}

static int check_release_wrap(void)
{
    struct mk500_enter_state state = {1, 1, 0};
    unsigned int now = 0xfffffff8u;
    CHECK(mk500_enter_step(&state, 0, now) == -1);
    CHECK(mk500_enter_step(&state, 0, now + 19) == -1);
    CHECK(mk500_enter_step(&state, 0, now + 20) == 0);
    CHECK(mk500_enter_step(&state, 0, now + 30) == -1);
    return 0;
}

static int run_tests(void)
{
    int result;
    result = check_register_preservation(); if (result) return result;
    result = check_register_order(); if (result) return result;
    result = check_bounce(); if (result) return result;
    result = check_hold(); if (result) return result;
    result = check_other_keys(); if (result) return result;
    result = check_press_wrap(); if (result) return result;
    return check_release_wrap();
}

#ifdef TEST_NATIVE
#include <stdio.h>
int main(void)
{
    int result = run_tests();
    if (result) { printf("FAIL: Enter self-test line %d\n", result); return 1; }
    puts("Native Enter self-test passed (7 cases)"); return 0;
}
#else
static long syscall3(long nr, long a, long b, long c)
{
    register long r0 asm("r0") = a, r1 asm("r1") = b, r2 asm("r2") = c, r7 asm("r7") = nr;
    asm volatile("swi 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r7) : "memory", "cc");
    return r0;
}
__attribute__((noreturn)) void _start(void)
{
    int result = run_tests();
    const char *message = result ? "FAIL: ARMv5 Enter self-test\n" : "ARMv5 Enter self-test passed (7 cases)\n";
    int n = 0; while (message[n]) n++;
    syscall3(4, 1, (long)message, n);
    syscall3(1, result ? 1 : 0, 0, 0); for (;;) {}
}
#endif
