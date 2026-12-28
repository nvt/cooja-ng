/*
 * The memory protection unit (MPU) of ARMv7-M (Cortex-M3, M4) and ARMv8-M
 * (Cortex-M33), which has one for each security state.
 *
 * This file holds the registers and the region rules. Who asks, and what a
 * refusal does, is in arm_cpu.c: the data accesses (arm_access_blocks) and
 * the instruction fetch. See docs/design/mpu-plan.md.
 */
#ifndef ARM_MPU_H
#define ARM_MPU_H

#include <stdint.h>
#include <stdbool.h>
#include "arm_cpu.h"

/* Register offsets in the system control space (0xE000E000). */
#define ARM_MPU_FIRST   0xD90
#define ARM_MPU_TYPE    0xD90
#define ARM_MPU_CTRL    0xD94
#define ARM_MPU_RNR     0xD98
#define ARM_MPU_RBAR    0xD9C   /* and three aliases of RBAR and RASR */
#define ARM_MPU_RASR    0xDA0   /* RLAR on ARMv8-M */
#define ARM_MPU_MAIR0   0xDC0   /* ARMv8-M */
#define ARM_MPU_MAIR1   0xDC4
#define ARM_MPU_LAST    0xDC7

#define ARM_MPU_CTRL_ENABLE     (1u << 0)
#define ARM_MPU_CTRL_HFNMIENA   (1u << 1)
#define ARM_MPU_CTRL_PRIVDEFENA (1u << 2)

typedef enum { ARM_MPU_READ, ARM_MPU_WRITE, ARM_MPU_EXEC } arm_mpu_access_t;

/* The addresses around the one asked for where the answer is the same. */
typedef struct {
    uint32_t base;
    uint32_t len;       /* 0 = empty; 0xFFFFFFFF also stands for all of memory */
} arm_mpu_window_t;

void arm_mpu_reset(arm_cpu_t *cpu);
/* bank: that of the Secure state? False without the security extension. */
uint32_t arm_mpu_reg_read(arm_cpu_t *cpu, uint32_t offset, bool bank);
/* width: 1, 2 or 4 bytes. */
void arm_mpu_reg_write(arm_cpu_t *cpu, uint32_t offset, uint32_t value, int width, bool bank);

/* Does the MPU apply to the core as it is now? It is off in HardFault and NMI
 * and while FAULTMASK is set, unless CTRL.HFNMIENA. */
bool arm_mpu_applies(const arm_cpu_t *cpu, bool secure);
/* Does this security state run at the priority of HardFault or NMI, or with
 * FAULTMASK set? */
bool arm_negative_priority(const arm_cpu_t *cpu, bool secure);
/* What TT reports: may the byte be read and written, and the number of the
 * region that decided, or a negative value. */
void arm_mpu_test(const arm_cpu_t *cpu, bool secure, uint32_t addr, bool privileged,
                  bool *read, bool *write, int *region);

/* May the byte at addr be accessed? Asks the MPU of the current security
 * state, and assumes that it applies. */
bool arm_mpu_permits(const arm_cpu_t *cpu, uint32_t addr,
                     arm_mpu_access_t access, bool privileged,
                     arm_mpu_window_t *window);

#endif /* ARM_MPU_H */
