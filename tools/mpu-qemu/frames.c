/*
 * MPU faults around exceptions, in random cases. tools/check-mpu-qemu.sh runs
 * this program in Cooja-NG and in QEMU and compares what it prints.
 *
 * A case runs a thread on the process stack, close to a region it may not
 * use (the guard). The thread triggers an interrupt, an SVC, a refused store
 * or a PUSH. The handlers run on the main stack, which is always usable, and
 * record what they find. Some of them close the thread's stack or make
 * another interrupt pending. A fault handler opens the regions and gives the
 * thread a good frame, so every case ends the same way.
 *
 * One line per case: "case=choices/priorities", and for each handler
 *   exception:EXC_RETURN:stack pointer:CFSR:HFSR[@MMFAR]
 * in hexadecimal, with addresses relative to the guard.
 */
#include <stdint.h>

#define REG(a)      (*(volatile uint32_t *)(a))
#define REG8(a)     (*(volatile uint8_t *)(a))
#define NVIC_ISER   REG(0xE000E100)
#define NVIC_ISPR   REG(0xE000E200)
#define NVIC_ICPR   REG(0xE000E280)
#define NVIC_IPR(n) REG8(0xE000E400 + (n))
#define SHPR(exc)   REG8(0xE000ED14 + (exc))
#define SHCSR       REG(0xE000ED24)
#define CFSR        REG(0xE000ED28)
#define HFSR        REG(0xE000ED2C)
#define MMFAR       REG(0xE000ED34)
#define MPU_CTRL    REG(0xE000ED94)
#define MPU_RNR     REG(0xE000ED98)
#define MPU_RBAR    REG(0xE000ED9C)
#define MPU_RASR    REG(0xE000EDA0)

#define BARRIER()   __asm volatile ("dsb\n\tisb")

/* --- Output: the only part that depends on the board --- */
#if BOARD_NRF52840
static void uart_init(void)
{
    REG(0x4000250C) = 6;                    /* PSEL.TXD */
    REG(0x40002524) = 0x01D7E000;           /* 115200 baud */
    REG(0x40002500) = 4;                    /* enable */
    REG(0x40002008) = 1;                    /* start sending */
}
static void uart_put(char c)
{
    REG(0x4000211C) = 0;
    REG(0x4000251C) = (uint8_t)c;
    while (!REG(0x4000211C)) { }
}
#else                                       /* QEMU's MPS2 */
static void uart_init(void)
{
    REG(0x40004010) = 16;
    REG(0x40004008) = 1;
}
static void uart_put(char c)
{
    while (REG(0x40004004) & 1) { }
    REG(0x40004000) = (uint8_t)c;
}
#endif

/* A line is sent when its case has ended. */
static char line[1200];
static int line_len;
static void put(char c) { if (line_len < (int)sizeof(line) - 2) line[line_len++] = c; }
static void put_hex(uint32_t v)
{
    int shift = 28;
    while (shift > 0 && !(v >> shift)) shift -= 4;
    for (; shift >= 0; shift -= 4) put("0123456789abcdef"[(v >> shift) & 15]);
}
static void send(const char *s) { while (*s) uart_put(*s++); }

/* --- The MPU --- */
#define GUARD       0x20008000u             /* 256 bytes */
#define STACK_LOW   (GUARD + 256)           /* the thread's stack follows it */
#define SIZE(log2)  (1u | ((log2) - 1u) << 1)
#define AP(n)       ((uint32_t)(n) << 24)
#define XN          (1u << 28)
enum { REGION_FLASH = 2, REGION_RAM, REGION_GUARD, REGION_CLOSED };
/* No access, privileged only, read-only, unprivileged read-only. */
static const uint8_t refusing[4] = { 0, 1, 6, 2 };

static void set_region(uint32_t n, uint32_t base, uint32_t rasr)
{
    MPU_RNR = n;
    MPU_RBAR = base;
    MPU_RASR = rasr;
    BARRIER();
}

/* --- A case --- */
enum { TRIGGER_IRQ, TRIGGER_SVC, TRIGGER_STORE, TRIGGER_PUSH };
enum { ACT_CLOSE = 1, ACT_PEND_1 = 2, ACT_PEND_0 = 8 };
static int first_action, second_action, closed_ap, handlers;
static uint32_t safe_stack[64] __attribute__((aligned(8)));

extern void resume(void);

void handler(uint32_t exc_return)
{
    uint32_t ipsr, psp, cfsr = CFSR, hfsr = HFSR;
    __asm volatile ("mrs %0, ipsr" : "=r" (ipsr));
    __asm volatile ("mrs %0, psp" : "=r" (psp));

    if (ipsr == 11 && psp >= (uint32_t)safe_stack && psp < (uint32_t)(safe_stack + 64)) {
        __asm volatile ("msr control, %0\n\tisb" :: "r" (0));   /* the case ended */
        return;
    }
    put(' ');  put_hex(ipsr);
    put(':');  put_hex(exc_return & 0xFF);
    put(':');  put_hex(psp - GUARD);
    put(':');  put_hex(cfsr);
    put(':');  put_hex(hfsr);
    if (cfsr & 0x80) { put('@'); put_hex(MMFAR - GUARD); }
    CFSR = cfsr;
    HFSR = hfsr;

    if (++handlers > 12 || (ipsr >= 3 && ipsr <= 6)) {
        set_region(REGION_GUARD, 0, 0);
        set_region(REGION_CLOSED, 0, 0);
        if (handlers > 12) put('!');        /* should not happen */
        if (ipsr <= 6 && psp >= GUARD - 256 && psp < STACK_LOW + 512) {
            uint32_t *frame = (uint32_t *)psp;
            for (int i = 0; i < 6; i++) frame[i] = 0;
            frame[6] = (uint32_t)resume & ~1u;
            frame[7] = 1u << 24;
        }
        return;
    }
    int act = ipsr == 17 ? second_action : first_action;
    if (act & ACT_CLOSE)
        set_region(REGION_CLOSED, STACK_LOW, SIZE(8) | AP(refusing[closed_ap]) | XN);
    if (act & ACT_PEND_1) NVIC_ISPR = 2;
    if ((act & ACT_PEND_0) && ipsr != 16) NVIC_ISPR = 1;
    first_action = second_action = 0;
}

__attribute__((naked)) void vector(void)
{
    __asm volatile ("mov r0, lr\n\tpush {r4, lr}\n\tbl handler\n\tpop {r4, pc}");
}

/* Run the thread; returns when the case has ended. */
__attribute__((naked, noinline))
static void run_thread(uint32_t psp, uint32_t control, uint32_t trigger, uint32_t address)
{
    __asm volatile (
        "push {r4-r11, lr}\n"
        "msr psp, r0\n"
        "msr control, r1\n"
        "isb\n"
        "cmp r2, #0\n beq 1f\n"
        "cmp r2, #1\n beq 2f\n"
        "cmp r2, #2\n beq 3f\n"
        "push {r0-r7}\n"
        "b resume\n"
        "1: ldr r5, =0xE000E200\n movs r6, #1\n str r6, [r5]\n dsb\n isb\n b resume\n"
        "2: svc #0\n b resume\n"
        "3: str r2, [r3]\n b resume\n"
        ".global resume\n"
        ".thumb_func\n"
        "resume:\n"
        "ldr r0, =%c0\n"
        "mov sp, r0\n"
        "svc #1\n"                          /* privileged again */
        "movs r0, #0\n"
        "msr control, r0\n"
        "isb\n"
        "pop {r4-r11, pc}\n"
        ".ltorg\n"
        :: "i" (&safe_stack[48]));
}

static uint32_t seed;
static uint32_t random_bits(void)
{
    seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5;
    return seed;
}

void start(void);
extern uint32_t stack_top[];
__attribute__((section(".vectors"), used))
void (*const vectors[64])(void) = {
    (void (*)(void))stack_top, start, [2 ... 63] = vector
};

void start(void)
{
    extern uint32_t bss_start[], bss_end[];
    for (uint32_t *p = bss_start; p < bss_end; ) *p++ = 0;
    seed = 0x2545F491;
    uart_init();
    NVIC_ISER = 3;
    set_region(REGION_FLASH, 0, SIZE(18) | AP(6));
    set_region(REGION_RAM, 0x20000000, SIZE(16) | AP(3) | XN);
    MPU_CTRL = 5;                           /* default map for privileged code */
    BARRIER();

    for (uint32_t n = 0; n < CASES; n++) {
        uint32_t r = random_bits(), p = random_bits();
        uint32_t unprivileged = (r & 3) == 0;
        uint32_t trigger = (r >> 2) & 3;
        if (unprivileged && trigger == TRIGGER_IRQ) trigger = TRIGGER_SVC;
        first_action = (r >> 4) & (ACT_CLOSE | ACT_PEND_1 | ACT_PEND_0);
        second_action = (r >> 8) & (ACT_CLOSE | ACT_PEND_0);
        closed_ap = (r >> 14) & 3;
        uint32_t psp = STACK_LOW - 64 + ((r >> 16) & 31) * 8 + ((r >> 21) & 1) * 4;
        if ((r >> 22) & 1) psp = STACK_LOW + 128 + ((r >> 16) & 15) * 4;

        NVIC_IPR(0) = (p & 3) << 5;
        NVIC_IPR(1) = ((p >> 2) & 3) << 5;
        SHPR(4)     = ((p >> 4) & 3) << 5;
        SHPR(11)    = ((p >> 6) & 3) << 5;
        SHCSR       = (p >> 8) & 3 ? 1u << 16 : 0;      /* MemManage */

        line_len = handlers = 0;
        put_hex(n); put('='); put_hex(r & 0x7FFFFF); put('/'); put_hex(p & 0x3FF);
        set_region(REGION_CLOSED, 0, 0);
        set_region(REGION_GUARD, GUARD, SIZE(8) | AP(refusing[(r >> 12) & 3]) | XN);
        run_thread(psp, 2 | unprivileged, trigger, GUARD + ((r >> 24) & 63) * 4);
        set_region(REGION_GUARD, 0, 0);
        set_region(REGION_CLOSED, 0, 0);
        NVIC_ICPR = 3;
        put('\n');
        line[line_len] = 0;
        send(line);
    }
    send("END\n");
#if !BOARD_NRF52840
    /* Semihosting: end QEMU. */
    __asm volatile ("movs r0, #0x18\n\tldr r1, =0x20026\n\tbkpt 0xab" ::: "r0", "r1");
#endif
    for (;;) __asm volatile ("wfi");
}
