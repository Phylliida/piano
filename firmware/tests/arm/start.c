/* What synthbench needs to run as the only program in one of QEMU's
 * imitations of ARM's MPS2 board (mps2-an386 is a Cortex-M4 with its
 * floating point, mps2-an500 a Cortex-M7): where to begin, and a count of
 * the instructions done since.
 *
 * It prints and ends through the debugger's calls ("semihosting"), which
 * QEMU answers itself. The count is the board's SysTick timer: QEMU with
 * `-icount shift=0` lets a nanosecond pass for every instruction, and the
 * timer runs at 25 MHz, so one tick of it is 40 instructions.
 *
 * An instruction is not a cycle. The Makefile says how the one is made
 * into a guess at the other. Nothing here is for a real chip. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#define SYST_CSR    (*(volatile uint32_t *)0xE000E010u)
#define SYST_RVR    (*(volatile uint32_t *)0xE000E014u)
#define SYST_CVR    (*(volatile uint32_t *)0xE000E018u)
#define CPACR       (*(volatile uint32_t *)0xE000ED88u)

#define TICK_WRAP           0x1000000u
#define INSTRUCTIONS_A_TICK 40u

extern uint32_t __bss_start__[], __bss_end__[], __stack[];
extern void initialise_monitor_handles(void);
int main(int argc, char **argv);
void reset(void);
void _init(void);
void _fini(void);

static volatile uint32_t wraps;

static void systick(void)
{
    wraps++;
}

unsigned long long bench_instructions(void)
{
    uint32_t w, t;

    do {
        w = wraps;
        t = SYST_CVR;
    } while (w != wraps);
    return ((unsigned long long)w * TICK_WRAP + (TICK_WRAP - 1u - t)) * INSTRUCTIONS_A_TICK;
}

/* Two instructions a turn, and two more to come here and go back. */
__attribute__((naked, noinline)) static void turns(uint32_t n)
{
    (void)n;
    __asm__ ("1: subs r0, r0, #1\n bne 1b\n bx lr");
}

static void stuck(void)
{
    for (;;)
        ;
}

/* exit() looks for these two; there is nothing for them to do */
void _init(void)
{
}

void _fini(void)
{
}

void reset(void)
{
    static char *args[] = {"synthbench", "1", NULL};

    CPACR |= 0xFu << 20;                /* the floating point unit, on */
    __asm__ volatile ("dsb\n isb");
    for (uint32_t *p = __bss_start__; p < __bss_end__; p++)
        *p = 0;
    SYST_RVR = TICK_WRAP - 1u;
    SYST_CVR = 0;
    SYST_CSR = 7;                       /* on, with its interrupt, at the processor's clock */
    initialise_monitor_handles();
    {
        /* the count, tried on something whose length is known */
        unsigned long long t0 = bench_instructions(), t1;

        turns(1000000);
        t1 = bench_instructions();
        printf("the count's check: 2000000 instructions were counted as %llu\n", t1 - t0);
    }
    exit(main(2, args));
}

__attribute__((section(".vectors"), used))
static void (*const vectors[16])(void) = {
    (void (*)(void))__stack, reset,
    stuck, stuck, stuck, stuck, stuck, 0, 0, 0, 0, stuck, stuck, 0, stuck, systick,
};
