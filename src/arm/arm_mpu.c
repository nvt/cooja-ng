/*
 * The memory protection unit (MPU) of ARMv7-M: registers and region rules.
 */
#include "arm_mpu.h"
#include "arm_nvic.h"

#define RASR_ENABLE     (1u << 0)
#define RASR_XN         (1u << 28)
#define RASR_IMPLEMENTED 0x173FFF3Fu   /* XN, AP, TEX/S/C/B, SRD, SIZE, ENABLE */
#define RBAR_VALID      (1u << 4)

void arm_mpu_reset(arm_cpu_t *cpu) {
    cpu->mpu_ctrl = 0;
    cpu->mpu_rnr = 0;
    for (int i = 0; i < ARM_MPU_MAX_REGIONS; i++)
        cpu->mpu_rbar[i] = cpu->mpu_rasr[i] = 0;
    arm_drop_access_windows(cpu);
}

/* log2 of the region's size, 5 (32 bytes) to 32. A smaller SIZE is
 * unpredictable; such a region matches nothing (0). */
static int region_shift(uint32_t rasr) {
    int size = (int)((rasr >> 1) & 0x1Fu);
    return size >= 4 ? size + 1 : 0;
}

uint32_t arm_mpu_reg_read(arm_cpu_t *cpu, uint32_t offset) {
    uint32_t n = cpu->mpu_rnr;
    if (cpu->mpu_regions == 0) return 0;
    offset &= ~3u;
    if (offset > ARM_MPU_RASR) offset = ARM_MPU_RBAR + ((offset - ARM_MPU_RBAR) & 4u);
    switch (offset) {
        case ARM_MPU_TYPE: return (uint32_t)cpu->mpu_regions << 8;
        case ARM_MPU_CTRL: return cpu->mpu_ctrl;
        case ARM_MPU_RNR:  return n;
        case ARM_MPU_RBAR: return n < cpu->mpu_regions ? cpu->mpu_rbar[n] | (n & 0xFu) : 0;
        case ARM_MPU_RASR: return n < cpu->mpu_regions ? cpu->mpu_rasr[n] : 0;
    }
    return 0;
}

void arm_mpu_reg_write(arm_cpu_t *cpu, uint32_t offset, uint32_t value, int width) {
    if (cpu->mpu_regions == 0) return;
    if (width < 4) {
        /* A part of the register: RASR is made for halfword writes. */
        uint32_t shift = 8 * (offset & 3u);
        uint32_t mask = (width == 1 ? 0xFFu : 0xFFFFu) << shift;
        uint32_t old = arm_mpu_reg_read(cpu, offset);
        value = (old & ~mask) | ((value << shift) & mask);
    }
    offset &= ~3u;
    if (offset > ARM_MPU_RASR) offset = ARM_MPU_RBAR + ((offset - ARM_MPU_RBAR) & 4u);
    switch (offset) {
        case ARM_MPU_CTRL:
            cpu->mpu_ctrl = value & 7u;
            break;
        case ARM_MPU_RNR:
            cpu->mpu_rnr = value & 0xFFu;
            break;
        case ARM_MPU_RBAR:
            if (value & RBAR_VALID) cpu->mpu_rnr = value & 0xFu;
            if (cpu->mpu_rnr < cpu->mpu_regions)
                cpu->mpu_rbar[cpu->mpu_rnr] = value & ~0x1Fu;
            break;
        case ARM_MPU_RASR:
            if (cpu->mpu_rnr < cpu->mpu_regions)
                cpu->mpu_rasr[cpu->mpu_rnr] = value & RASR_IMPLEMENTED;
            break;
    }
    arm_drop_access_windows(cpu);
    arm_update_access_checks(cpu);
}

bool arm_mpu_applies(const arm_cpu_t *cpu) {
    uint32_t ipsr = cpu->xpsr & 0x1FFu;
    if (!(cpu->mpu_ctrl & ARM_MPU_CTRL_ENABLE)) return false;
    if (cpu->mpu_ctrl & ARM_MPU_CTRL_HFNMIENA) return true;
    return ipsr != EXC_HARDFAULT && ipsr != EXC_NMI && !(cpu->faultmask & 1u);
}

/* AP field: 1 = read, 2 = write. The reserved value 4 allows nothing. */
static const uint8_t ap_privileged[8]   = { 0, 3, 3, 3, 0, 1, 1, 1 };
static const uint8_t ap_unprivileged[8] = { 0, 0, 1, 3, 0, 0, 1, 1 };

/* Narrow [*lo, *hi) to the part around addr on its side of [from, to), or
 * inside of it. */
static bool clip(uint64_t *lo, uint64_t *hi, uint32_t addr, uint64_t from, uint64_t to) {
    if (addr < from) { if (from < *hi) *hi = from; return false; }
    if (addr >= to)  { if (to > *lo) *lo = to; return false; }
    if (from > *lo) *lo = from;
    if (to < *hi) *hi = to;
    return true;
}

bool arm_mpu_permits(const arm_cpu_t *cpu, uint32_t addr,
                     arm_mpu_access_t access, bool privileged,
                     arm_mpu_window_t *window) {
    uint64_t lo = 0, hi = 1ull << 32;
    bool permitted;
    int n;

    if (clip(&lo, &hi, addr, 0xE0000000u, 0xE0100000u)) {
        /* The system registers (Private Peripheral Bus): the MPU does not
         * apply, and they are never executable. */
        permitted = access != ARM_MPU_EXEC;
        goto out;
    }

    /* The highest region that holds the address decides. */
    for (n = cpu->mpu_regions - 1; n >= 0; n--) {
        uint32_t rasr = cpu->mpu_rasr[n];
        int shift = region_shift(rasr);
        if (!(rasr & RASR_ENABLE) || shift == 0) continue;
        uint64_t size = 1ull << shift;
        uint64_t base = cpu->mpu_rbar[n] & ~(size - 1);
        if (!clip(&lo, &hi, addr, base, base + size)) continue;
        if (shift >= 8 && (rasr & 0xFF00u)) {
            /* Eight subregions, each of which can be left out. */
            uint64_t sub = size >> 3;
            uint32_t i = (uint32_t)((addr - base) / sub);
            clip(&lo, &hi, addr, base + i * sub, base + (i + 1) * sub);
            if (rasr & (0x100u << i)) continue;
        }
        break;
    }

    if (n >= 0) {
        uint32_t rasr = cpu->mpu_rasr[n];
        uint8_t ap = (privileged ? ap_privileged : ap_unprivileged)[(rasr >> 24) & 7u];
        permitted = access == ARM_MPU_WRITE ? (ap & 2u) != 0 : (ap & 1u) != 0;
        if (access == ARM_MPU_EXEC && (rasr & RASR_XN)) permitted = false;
        if (access == ARM_MPU_EXEC) {
            /* The system region above is never executable. */
            if (clip(&lo, &hi, addr, 0xE0000000u, 1ull << 32)) permitted = false;
        }
    } else if (!privileged || !(cpu->mpu_ctrl & ARM_MPU_CTRL_PRIVDEFENA)) {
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
    window->base = (uint32_t)lo;
    window->len = hi - lo > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)(hi - lo);
    return permitted;
}
