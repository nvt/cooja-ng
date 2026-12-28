/*
 * MPU faults around exceptions, in random cases. tools/check-mpu-qemu.sh runs
 * this program in Cooja-NG and in QEMU and compares what it prints.
 *
 * A case runs a thread on the process stack, close to a region it may not
 * use (the guard). The thread triggers an interrupt, an SVC, a refused store
 * or a PUSH; on ARMv8-M, where the stack also has a random limit, also other
 * instructions that move SP. The handlers run on the main stack, which is always usable, and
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

#ifdef __ARM_ARCH_8M_MAIN__
#define V8M         1
#else
#define V8M         0
#endif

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
#elif BOARD_NRF54L15
/* UARTE20, which reads the characters from memory. */
#define UARTE(o)    REG(0x500C6000 + (o))
static volatile uint32_t uart_buffer;
static void uart_init(void)
{
    UARTE(0x604) = 2u << 5 | 4;             /* PSEL.TXD = P2.04 */
    UARTE(0x524) = 0x01D7E000;              /* 115200 baud */
    UARTE(0x500) = 8;                       /* enable */
    UARTE(0x73C) = (uint32_t)&uart_buffer;
    UARTE(0x740) = 1;
}
static void uart_put(char c)
{
    uart_buffer = (uint8_t)c;
    UARTE(0x168) = 0;                       /* EVENTS_DMA.TX.END */
    UARTE(0x050) = 1;                       /* TASKS_DMA.TX.START */
    while (!UARTE(0x168)) { }
}
#else                                       /* QEMU's MPS2 */
#if V8M
#define CMSDK(o)    REG(0x40200000 + (o))
#else
#define CMSDK(o)    REG(0x40004000 + (o))
#endif
static void uart_init(void)
{
    CMSDK(0x10) = 16;
    CMSDK(0x08) = 1;
}
static void uart_put(char c)
{
    while (CMSDK(0x04) & 1) { }
    CMSDK(0x00) = (uint8_t)c;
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
#ifndef RAM_BASE
#define RAM_BASE    0x20000000u
#define FLASH_BASE  0x00000000u
#endif
#define GUARD       (RAM_BASE + 0x8000u)            /* 256 bytes */
#define STACK_LOW   (GUARD + 256)           /* the thread's stack follows it */
#define SAFE_STACK  (GUARD + 0x800)         /* where a case ends */
enum { REGION_FLASH = 2, REGION_RAM, REGION_GUARD, REGION_CLOSED, REGION_RAM_2, REGION_TWICE };

static void set_region(uint32_t n, uint32_t base, uint32_t attributes)
{
    MPU_RNR = n;
    MPU_RASR = 0;                           /* no region in between */
    MPU_RBAR = base;
    MPU_RASR = attributes;                  /* RLAR on ARMv8-M */
    BARRIER();
}

/* Two blocks of 256 bytes can be closed, the guard and the lowest part of the
 * stack, in four ways. */
#if V8M
/* Regions must not overlap: that closes a block completely. */
#define ANY_RW      1u
static void block(uint32_t n, uint32_t base, uint32_t ap)
{
    set_region(n, base | ap << 1 | 1, (base + 0xE0) | 1);
}
static void open_block(uint32_t n)
{
    if (n == REGION_GUARD) set_region(REGION_TWICE, 0, 0);
    block(n, n == REGION_GUARD ? GUARD : STACK_LOW, ANY_RW);
}
static void close_block(uint32_t n, int how)
{
    /* Two regions, privileged only, read-only, privileged read-only. */
    static const uint8_t refusing[4] = { ANY_RW, 0, 3, 2 };
    uint32_t base = n == REGION_GUARD ? GUARD : STACK_LOW;
    block(n, base, refusing[how]);
    if (how == 0 && n == REGION_GUARD)
        set_region(REGION_TWICE, base | ANY_RW << 1 | 1, (base + 0xE0) | 1);
}
static void init_regions(void)
{
    set_region(REGION_FLASH, FLASH_BASE | 3 << 1, (FLASH_BASE + 0x3FFE0) | 1);
    set_region(REGION_RAM, RAM_BASE | ANY_RW << 1 | 1, (GUARD - 32) | 1);
    set_region(REGION_RAM_2, (STACK_LOW + 256) | ANY_RW << 1 | 1, (RAM_BASE + 0xFFE0) | 1);
}
#else
#define SIZE(log2)  (1u | ((log2) - 1u) << 1)
#define AP(n)       ((uint32_t)(n) << 24)
#define XN          (1u << 28)
static void open_block(uint32_t n)
{
    set_region(n, 0, 0);
}
static void close_block(uint32_t n, int how)
{
    /* No access, privileged only, read-only, unprivileged read-only. */
    static const uint8_t refusing[4] = { 0, 1, 6, 2 };
    set_region(n, n == REGION_GUARD ? GUARD : STACK_LOW, SIZE(8) | AP(refusing[how]) | XN);
}
static void init_regions(void)
{
    set_region(REGION_FLASH, FLASH_BASE, SIZE(18) | AP(6));
    set_region(REGION_RAM, RAM_BASE, SIZE(16) | AP(3) | XN);
}
#endif

/* --- A case --- */
enum { TRIGGER_IRQ, TRIGGER_SVC, TRIGGER_STORE, TRIGGER_PUSH };
enum { ACT_CLOSE = 1, ACT_PEND_1 = 2, ACT_PEND_0 = 8 };
static int first_action, second_action, closed_ap, handlers;

extern void resume(void);

void handler(uint32_t exc_return)
{
    uint32_t ipsr, psp, cfsr = CFSR, hfsr = HFSR;
    __asm volatile ("mrs %0, ipsr" : "=r" (ipsr));
    __asm volatile ("mrs %0, psp" : "=r" (psp));

    if (ipsr == 11 && psp >= SAFE_STACK - 64) {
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
        open_block(REGION_GUARD);
        open_block(REGION_CLOSED);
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
        close_block(REGION_CLOSED, closed_ap);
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
#if V8M
        "cmp r2, #3\n beq 4f\n"
        "subs r2, #4\n"
        "tbb [pc, r2]\n"
        "5: .byte (10f-5b)/2, (11f-5b)/2, (12f-5b)/2, (13f-5b)/2\n"
        ".byte (14f-5b)/2, (15f-5b)/2, (16f-5b)/2, (17f-5b)/2\n"
        ".byte (18f-5b)/2, (19f-5b)/2, (20f-5b)/2, (21f-5b)/2\n"
        "10: sub sp, #72\n b resume\n"
        "11: stmdb sp!, {r0-r9}\n b resume\n"
        "12: str r2, [sp, #-68]!\n b resume\n"
        "13: strd r2, r3, [sp, #-72]!\n b resume\n"
        "14: mov sp, r3\n b resume\n"
        "15: movs r2, #72\n sub.w sp, sp, r2\n b resume\n"
        "16: add sp, #72\n b resume\n"
        "17: pop {r0-r2}\n b resume\n"
        "18: ldr r2, [sp], #64\n b resume\n"
        "19: subw sp, sp, #76\n b resume\n"
        "20: cmp r2, #0\n it eq\n subeq sp, #72\n b resume\n"    /* not executed */
        "21: mvn r2, #71\n add sp, r2\n b resume\n"
        "4:\n"
#endif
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
        :: "i" (SAFE_STACK));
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
    init_regions();
    open_block(REGION_GUARD);
    open_block(REGION_CLOSED);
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
#if V8M
        SHPR(6)     = ((p >> 10) & 3) << 5;
        SHCSR      |= (p >> 12) & 3 ? 1u << 18 : 0;     /* UsageFault */
        if ((p >> 14) & 1) trigger = 4 + ((p >> 15) & 15) % 12;
        /* Half of the cases have a limit, close to the stack pointer. */
        uint32_t limit = (p >> 19) & 1 ? (psp & ~7u) - 128 + ((p >> 20) & 31) * 8 : 0;
        REG(0xE000ED14) = (REG(0xE000ED14) & ~(1u << 10)) | ((p >> 25) & 1) << 10;
        __asm volatile ("msr psplim, %0" :: "r" (limit));
#endif

        line_len = handlers = 0;
        put_hex(n); put('='); put_hex(r & 0x7FFFFF); put('/'); put_hex(p & (V8M ? 0x3FFFFFF : 0x3FF));
        open_block(REGION_CLOSED);
        close_block(REGION_GUARD, (r >> 12) & 3);
        run_thread(psp, 2 | unprivileged, trigger, GUARD + ((r >> 24) & 63) * 4);
        open_block(REGION_GUARD);
        open_block(REGION_CLOSED);
        NVIC_ICPR = 3;
        put('\n');
        line[line_len] = 0;
        send(line);
    }
    send("END\n");
#if !BOARD_NRF52840 && !BOARD_NRF54L15
    /* Semihosting: end QEMU. */
    __asm volatile ("movs r0, #0x18\n\tldr r1, =0x20026\n\tbkpt 0xab" ::: "r0", "r1");
#endif
    for (;;) __asm volatile ("wfi");
}
