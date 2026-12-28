/*
 * The memory protection unit (MPU) of ARMv7-M and ARMv8-M: registers and
 * region rules.
 */
#include "arm_mpu.h"
#include "arm_nvic.h"
#include <string.h>

#define RASR_ENABLE     (1u << 0)
#define RASR_XN         (1u << 28)
#define RASR_IMPLEMENTED 0x173FFF3Fu   /* XN, AP, TEX/S/C/B, SRD, SIZE, ENABLE */
#define RBAR_VALID      (1u << 4)
/* ARMv8-M */
#define RLAR_IMPLEMENTED 0xFFFFFFEFu   /* LIMIT, AttrIndx, EN */
#define RLAR_ENABLE     (1u << 0)
#define RBAR_XN         (1u << 0)

void arm_mpu_reset(arm_cpu_t *cpu) {
    memset(cpu->mpu_ctrl, 0, sizeof(cpu->mpu_ctrl));
    memset(cpu->mpu_rnr, 0, sizeof(cpu->mpu_rnr));
    memset(cpu->mpu_rbar, 0, sizeof(cpu->mpu_rbar));
    memset(cpu->mpu_rasr, 0, sizeof(cpu->mpu_rasr));
    memset(cpu->mpu_mair, 0, sizeof(cpu->mpu_mair));
    arm_drop_access_windows(cpu);
}

/* log2 of the region's size, 5 (32 bytes) to 32. A smaller SIZE is
 * unpredictable; such a region matches nothing (0). */
static int region_shift(uint32_t rasr) {
    int size = (int)((rasr >> 1) & 0x1Fu);
    return size >= 4 ? size + 1 : 0;
}

/* The region that RBAR, RASR/RLAR or one of their aliases is about, and the
 * offset without the alias. The aliases go through RNR on ARMv7-M; on ARMv8-M
 * they are regions 1 to 3 of RNR's group of four. */
static uint32_t region_of(const arm_cpu_t *cpu, uint32_t *offset, bool bank) {
    uint32_t n = cpu->mpu_rnr[bank];
    if (*offset > ARM_MPU_RASR && *offset < ARM_MPU_MAIR0) {
        uint32_t alias = (*offset - ARM_MPU_RBAR) / 8;
        *offset = ARM_MPU_RBAR + ((*offset - ARM_MPU_RBAR) & 4u);
        if (cpu->mpu_v8) n = (n & ~3u) + alias;
    }
    return n;
}

uint32_t arm_mpu_reg_read(arm_cpu_t *cpu, uint32_t offset, bool bank) {
    if (cpu->mpu_regions == 0) return 0;
    offset &= ~3u;
    uint32_t n = region_of(cpu, &offset, bank);
    switch (offset) {
        case ARM_MPU_TYPE: return (uint32_t)cpu->mpu_regions << 8;
        case ARM_MPU_CTRL: return cpu->mpu_ctrl[bank];
        case ARM_MPU_RNR:  return n;
        case ARM_MPU_RBAR:
            if (n >= cpu->mpu_regions) return 0;
            return cpu->mpu_rbar[bank][n] | (cpu->mpu_v8 ? 0 : n & 0xFu);
        case ARM_MPU_RASR: return n < cpu->mpu_regions ? cpu->mpu_rasr[bank][n] : 0;
        case ARM_MPU_MAIR0:
        case ARM_MPU_MAIR1:
            return cpu->mpu_v8 ? cpu->mpu_mair[bank][offset == ARM_MPU_MAIR1] : 0;
    }
    return 0;
}

void arm_mpu_reg_write(arm_cpu_t *cpu, uint32_t offset, uint32_t value, int width, bool bank) {
    if (cpu->mpu_regions == 0) return;
    if (width < 4) {
        /* A part of the register: RASR is made for halfword writes. */
        uint32_t shift = 8 * (offset & 3u);
        uint32_t mask = (width == 1 ? 0xFFu : 0xFFFFu) << shift;
        uint32_t old = arm_mpu_reg_read(cpu, offset, bank);
        value = (old & ~mask) | ((value << shift) & mask);
    }
    offset &= ~3u;
    uint32_t n = region_of(cpu, &offset, bank);
    switch (offset) {
        case ARM_MPU_CTRL:
            cpu->mpu_ctrl[bank] = value & 7u;
            break;
        case ARM_MPU_RNR:
            cpu->mpu_rnr[bank] = value & 0xFFu;
            break;
        case ARM_MPU_RBAR:
            if (!cpu->mpu_v8) {
                if (value & RBAR_VALID) n = cpu->mpu_rnr[bank] = value & 0xFu;
                value &= ~0x1Fu;
            }
            if (n < cpu->mpu_regions)
                cpu->mpu_rbar[bank][n] = value;
            break;
        case ARM_MPU_RASR:
            if (n < cpu->mpu_regions)
                cpu->mpu_rasr[bank][n] = value & (cpu->mpu_v8 ? RLAR_IMPLEMENTED
                                                              : RASR_IMPLEMENTED);
            break;
        case ARM_MPU_MAIR0:
        case ARM_MPU_MAIR1:
            if (cpu->mpu_v8) cpu->mpu_mair[bank][offset == ARM_MPU_MAIR1] = value;
            break;
    }
    arm_drop_access_windows(cpu);
    arm_update_access_checks(cpu);
}

bool arm_negative_priority(const arm_cpu_t *cpu, bool secure) {
    uint32_t ipsr = cpu->xpsr & 0x1FFu;
    if ((cpu->faultmask & 1u) && secure == cpu->secure) return true;
    if (ipsr != EXC_HARDFAULT && ipsr != EXC_NMI) return false;
    return !cpu->tz_enabled || !cpu->nvic ||
           arm_nvic_bfhfnmi_secure((const arm_nvic_t *)cpu->nvic) == secure;
}

bool arm_mpu_applies(const arm_cpu_t *cpu, bool secure) {
    uint32_t ctrl = cpu->mpu_ctrl[secure];
    if (!(ctrl & ARM_MPU_CTRL_ENABLE)) return false;
    return (ctrl & ARM_MPU_CTRL_HFNMIENA) || !arm_negative_priority(cpu, secure);
}

/* AP field: 1 = read, 2 = write. The reserved value 4 allows nothing. */
static const uint8_t ap_privileged[8]   = { 0, 3, 3, 3, 0, 1, 1, 1 };
static const uint8_t ap_unprivileged[8] = { 0, 0, 1, 3, 0, 0, 1, 1 };
static const uint8_t ap_v8_privileged[4]   = { 3, 3, 1, 1 };
static const uint8_t ap_v8_unprivileged[4] = { 0, 3, 0, 1 };

/* Narrow [*lo, *hi) to the part around addr on its side of [from, to), or
 * inside of it. */
static bool clip(uint64_t *lo, uint64_t *hi, uint32_t addr, uint64_t from, uint64_t to) {
    if (addr < from) { if (from < *hi) *hi = from; return false; }
    if (addr >= to)  { if (to > *lo) *lo = to; return false; }
    if (from > *lo) *lo = from;
    if (to < *hi) *hi = to;
    return true;
}

/* The regions of ARMv7-M: the highest that holds the address decides. Returns
 * its number, or -1. [*lo, *hi) shrinks to where the answer is the same. */
static int find_region_v7(const arm_cpu_t *cpu, bool bank, uint32_t addr,
                          uint64_t *lo, uint64_t *hi) {
    for (int n = cpu->mpu_regions - 1; n >= 0; n--) {
        uint32_t rasr = cpu->mpu_rasr[bank][n];
        int shift = region_shift(rasr);
        if (!(rasr & RASR_ENABLE) || shift == 0) continue;
        uint64_t size = 1ull << shift;
        uint64_t base = cpu->mpu_rbar[bank][n] & ~(size - 1);
        if (!clip(lo, hi, addr, base, base + size)) continue;
        if (shift >= 8 && (rasr & 0xFF00u)) {
            /* Eight subregions, each of which can be left out. */
            uint64_t sub = size >> 3;
            uint32_t i = (uint32_t)((addr - base) / sub);
            clip(lo, hi, addr, base + i * sub, base + (i + 1) * sub);
            if (rasr & (0x100u << i)) continue;
        }
        return n;
    }
    return -1;
}

#define TWO_REGIONS (-2)

/* Those of ARMv8-M: nothing is permitted where two of them overlap. */
static int find_region_v8(const arm_cpu_t *cpu, bool bank, uint32_t addr,
                          uint64_t *lo, uint64_t *hi) {
    int found = -1;
    for (int n = 0; n < cpu->mpu_regions; n++) {
        uint32_t rlar = cpu->mpu_rasr[bank][n];
        uint32_t base = cpu->mpu_rbar[bank][n] & ~0x1Fu;
        uint32_t last = rlar | 0x1Fu;
        if (!(rlar & RLAR_ENABLE) || last < base) continue;
        if (clip(lo, hi, addr, base, (uint64_t)last + 1))
            found = found == -1 ? n : TWO_REGIONS;
    }
    return found;
}

/* arm_mpu_permits() for the MPU of one security state. *region is the one that
 * decided, or negative. */
static bool permits(const arm_cpu_t *cpu, bool bank, uint32_t addr,
                    arm_mpu_access_t access, bool privileged,
                    arm_mpu_window_t *window, int *region) {
    uint64_t lo = 0, hi = 1ull << 32;
    bool permitted;
    int n = -1;

    if (clip(&lo, &hi, addr, 0xE0000000u, 0xE0100000u)) {
        /* The system registers (Private Peripheral Bus): the MPU does not
         * apply, and they are never executable. */
        permitted = access != ARM_MPU_EXEC;
        goto out;
    }

    n = cpu->mpu_v8 ? find_region_v8(cpu, bank, addr, &lo, &hi)
                    : find_region_v7(cpu, bank, addr, &lo, &hi);
    if (n >= 0) {
        uint32_t rbar = cpu->mpu_rbar[bank][n], rasr = cpu->mpu_rasr[bank][n];
        uint8_t ap = cpu->mpu_v8
            ? (privileged ? ap_v8_privileged : ap_v8_unprivileged)[(rbar >> 1) & 3u]
            : (privileged ? ap_privileged : ap_unprivileged)[(rasr >> 24) & 7u];
        bool xn = cpu->mpu_v8 ? (rbar & RBAR_XN) != 0 : (rasr & RASR_XN) != 0;
        permitted = access == ARM_MPU_WRITE ? (ap & 2u) != 0 : (ap & 1u) != 0;
        if (access == ARM_MPU_EXEC && xn) permitted = false;
        if (access == ARM_MPU_EXEC) {
            /* The system region above is never executable. */
            if (clip(&lo, &hi, addr, 0xE0000000u, 1ull << 32)) permitted = false;
        }
    } else if (n == TWO_REGIONS || !privileged ||
               !(cpu->mpu_ctrl[bank] & ARM_MPU_CTRL_PRIVDEFENA)) {
        permitted = false;
    } else {
        /* The default memory map. Code, SRAM and external RAM can be
         * executed; peripherals, devices and the system region cannot. */
        permitted = true;
        if (access == ARM_MPU_EXEC) {
            bool peripheral = clip(&lo, &hi, addr, 0x40000000u, 0x60000000u);
            bool device = clip(&lo, &hi, addr, 0xA0000000u, 1ull << 32);
            permitted = !peripheral && !device;
        }
    }

out:
    *region = n;
    window->base = (uint32_t)lo;
    window->len = hi - lo > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)(hi - lo);
    return permitted;
}

bool arm_mpu_permits(const arm_cpu_t *cpu, uint32_t addr,
                     arm_mpu_access_t access, bool privileged,
                     arm_mpu_window_t *window) {
    int region;
    return permits(cpu, cpu->secure, addr, access, privileged, window, &region);
}

void arm_mpu_test(const arm_cpu_t *cpu, bool secure, uint32_t addr, bool privileged,
                  bool *read, bool *write, int *region) {
    arm_mpu_window_t w;
    *read = *write = true;
    *region = -1;
    if (!arm_mpu_applies(cpu, secure)) return;
    *read = permits(cpu, secure, addr, ARM_MPU_READ, privileged, &w, region);
    *write = permits(cpu, secure, addr, ARM_MPU_WRITE, privileged, &w, region);
}
