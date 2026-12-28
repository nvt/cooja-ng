# An MPU for the Cortex-M cores

**Status: all five steps are done, 2026-12-28. The CC2538, nRF52840, CC13x2 and nRF54L15 have an MPU, and the nRF54L15 its stack limits. Nothing has been compared with a real board yet.**

**Goal:** firmware that uses the memory protection unit (MPU) should fault in
Cooja-NG where it would fault on the chip. Today the MPU registers read as
zero and writes to them are ignored, so protected firmware runs, but nothing
is protected.

Two things need it now, both in Contiki-NG:

- a stack guard and non-executable RAM, which so far run only in QEMU, without
  a radio or a network;
- a sandbox that runs compiled code unprivileged, with the MPU around it.

Zephyr and RIOT gain as well. Their bundled images already program the MPU.

## What must not change

- **Firmware that leaves the MPU off runs at the same speed**, within the
  noise of `arm-bench`, and gives byte-identical output
  (`tools/check-baseline.sh`).
- **The JIT and the interpreter give the same result**, with the MPU on or off.

## What was there before

| Part | State |
|---|---|
| Precise faults | Done for BusFault and SecureFault: the instruction is undone and the frame names it (`arm_insn_undo`) |
| One check per data access | Done for TrustZone: `arm_tz_blocks()` starts every `mem_*` helper |
| Check of instruction fetches | Done for Non-secure code, with a cached address window (`fetch_ok_base`) |
| MemManage, UsageFault | Never raised |
| `SVC` | Does nothing |
| `CONTROL.nPRIV` | Stored only with TrustZone, and has no effect |
| `MSPLIM`, `PSPLIM` | Stored, not enforced |
| Stacking on exception entry | Never refused |
| JIT | Accesses SRAM directly, without a check. It is not used for Non-secure code |

Most of the work is therefore in the faults and privileges around the MPU, not
in the region check itself.

## Design

### One flag for all checks

`arm_tz_blocks()` costs one predicted branch today, on
`!tz_enabled || secure`. Replace that condition with one field:

```c
access_checked = (tz_enabled && !secure) || unprivileged || mpu_on || sp_limited;
```

This is `arm_access_blocks()` and `arm_update_access_checks()`.

The helper then calls the TrustZone check, the MPU check or both. Four places
use the flag:

1. the data accesses, in the `mem_*` helpers;
2. the instruction fetch;
3. `arm_step()`, which uses the JIT only while the flag is clear;
4. the snapshot for precise faults, which also stays on for a bus-side check.

With the MPU off, no branch is added. The flag changes only in the
interpreter: a compiled block leaves on any store outside SRAM, and has no
`MSR`, exception entry or exception return. So the flag cannot change inside a
block.

Idle skipping is refused while the flag is set, as it is with TrustZone.

### The region check

A new file, `src/arm/arm_mpu.c`, answers one question: may this address be
read, written or executed, at this privilege? It handles both versions:

| | ARMv7-M (M3, M4) | ARMv8-M (M33) |
|---|---|---|
| Regions | power-of-two size, subregions | start and end, in steps of 32 bytes |
| Two regions match | the highest number decides | fault |
| No region matches | privileged code gets the default map if `PRIVDEFENA` is set, otherwise fault | the same |

The rest is common to both:

- The MPU does not apply in HardFault and NMI, or with `FAULTMASK` set, unless
  `HFNMIENA` is set.
- The system registers at `0xE0000000` are never refused by the MPU, and never
  executable.
- The default map is not executable for peripherals.
- The MPU applies to the core's own accesses only: not to DMA, the FLPR, the
  GDB stub or the fetch of an exception vector. These already use
  `arm_read32()` instead of the `mem_*` helpers.

To avoid looking through all regions for every access, the answer is cached as
an address window where it cannot change: one for fetches, one for reads and
one for writes. A window is dropped when the regions, the privilege, the
security state or the execution priority changes.

The CC2538, nRF52840 and CC13x2 get 8 regions. The number on the nRF54L15 must
be read from `MPU_TYPE` on a board. Until then, use 8.

With TrustZone there are two MPUs, one for each security state. Both are
stored and checked from the start, since a split image programs its own.

### Faults

- **MemManage** for a refused access: `DACCVIOL` with the address in `MMFAR`,
  or `IACCVIOL` for a fetch.
- **Stacking:** if the frame cannot be written on exception entry, set
  `MSTKERR` and take MemManage. If it cannot be read on return, set
  `MUNSTKERR`. This is how a stack guard is usually hit in an interrupt.
  The fault does not replace the exception being entered: both are pending,
  and the one with the higher priority runs, on the same frame.
- **Stack limit** (ARMv8-M): an instruction that moves the stack pointer below
  the limit gives a UsageFault with `STKOF`. If exception entry would do so,
  no frame is written there.
- **Escalation** to HardFault follows the rule already written for BusFault,
  moved to a shared function.
- **Reset** turns the MPU off and clears the limits.

### Privilege

`CONTROL.nPRIV` gets its meaning on all cores: in Thread mode, unprivileged
code is checked as such by the MPU, cannot change `CONTROL` or the interrupt
masks, and gets a BusFault for the system registers. `SVC` raises SVCall.

## Performance with the MPU on

The first version runs in the interpreter whenever the MPU is on. Measured
with JIT off and on (Apple silicon, clang; other work was running, so read it
as approximate):

| Workload | JIT off | JIT on |
|---|---:|---:|
| 3-node RPL-UDP, CC2538 | 222x real time | 235x |
| 3-node RPL-UDP, nRF52840 | 421x | 403x |
| 3-node RPL-UDP, nRF54L15 | 653x | 616x |
| `zephyr-echo` | 61x | 57x |
| `arm-bench` `fw-zephyr-sync` | 169 MIPS | 840 MIPS |

Network simulations hardly gain from the JIT, so they lose little. Firmware
that computes all the time does: the Zephyr benchmark would run at a fifth of
the speed. That matters because Zephyr turns the MPU on by itself.

These numbers do not include the cost of the MPU check, which does not exist
yet.

If this turns out to be a problem, the JIT could compare against the cached
read and write windows instead of the whole SRAM. That adds a load to every
compiled access, so it is left out until a real workload needs it.

## Not included

- BusFaults for addresses where there is no memory; they read as zero today.
- Memory attributes (cacheable, shareable). They are stored and read back.
  Wrong ones can break firmware on the chip and will not here.
- `LDRT` and `STRT` as unprivileged accesses from privileged code.
- UsageFaults other than `STKOF`, such as undefined instructions.
- `MSR SP_NS` with a value below the Non-secure limit, which faults on the
  chip.
- Priorities of MemManage and UsageFault for each security state: `SHPR` is
  one copy, as before.
- The cost in cycles of a fault, beyond a normal exception entry.
- The reads of the CC2538's `Crc32` and `ProgramFlash` ROM routines, which run
  natively. `memcpy`, `memset`, `memmove` and `memcmp` in ROM are checked.

## Steps

Each step is a change of its own, with tests, and passes the baseline check.

1. **Faults and privilege.** `SVC`, `CONTROL.nPRIV`, and the shared code for
   taking a fault. Useful without the MPU. **Done**, with `CPSID f`, which
   changed the wrong mask. See *Results of step 1*.
2. **MPU for ARMv7-M.** The flag, the registers, data and fetch checks. Gate:
   `arm-bench` against main, one benchmark at a time, with clang and gcc.
   **Done.** See *Results of step 2*.
3. **Faults while stacking.** **Done.** See *Results of step 3*.
4. **ARMv8-M.** Its region rules, the two MPUs, and the stack limits.
   **Done.** See *Results of step 4*.
5. **Contiki-NG firmware as a test. Done.** Three RPL networks, on a CC2538,
   an nRF52840 and an nRF54L15. The relay of each overflows its stack, reboots,
   reports the fault to the root and joins the network again
   (`configs/test-stack-overflow-network.yaml`); and the same images without an
   overflow (`configs/test-stack-overflow-control.yaml`). The CC2538 needed
   its watchdog for that, and the nRF52840 a fix for console input. The boards
   are not mixed: Contiki-NG's `nrf` platform acknowledges about 80 us after a
   frame on the nRF52840, before a CC2538 listens again, and the
   acknowledgements of the nRF54L15 model come after 230 us, too late for the
   nRF52840.

## Validation

- **`arm-correctness`:** a table of cases for each version: permissions by
  privilege, overlap, subregions, region edges, unaligned accesses across an
  edge, the default map, and the exceptions listed above. Each test must fail
  when the rule it covers is broken on purpose.
- **QEMU, as a cross-check:** Contiki-NG's `tests/26-cortex-m-faults` passes
  there on M3, M4 and M33. The same cases built for our boards should give the
  same fault, address and PC. QEMU is a model too, so it does not settle a
  disagreement.
- **Hardware decides**, as for TrustZone: capture the fault registers and the
  frame once on an nRF54L15 and an M3 or M4 board, and compare with those.
- **Baseline:** the bundled Zephyr and RIOT images are the main risk. They
  turn the MPU on today without effect. If one of them now faults, find out
  whether the firmware or the model is wrong before changing either.

## Results of step 1

- The output is identical to main: `check-baseline.sh`, and ten more runs with
  Zephyr, RIOT, OpenThread and Contiki-NG images.
- Contiki-NG firmware that becomes unprivileged and then reads a system
  register faults at that instruction, reboots and reports it (CC2538 and
  nRF52840).
- `arm-bench` against main, best of six (Apple silicon):

  | | clang | gcc 16 |
  |---|---:|---:|
  | firmware benchmarks | -0.4 % | +1 % to +3 % |
  | synthetic benchmarks | -4 % to +1 % | 0 % to +7 % (`thumb2-dp`) |

  With the JIT off, `branch` is 5 % slower with clang; the firmware benchmarks
  are not.
- Two details in the interpreter loop decided the speed, and step 2 must keep
  them. Testing one combined flag at the start of every instruction instead of
  the separate fields cost up to 5 %, and calling a function from the
  `SVC` case slowed the conditional branches next to it. The shared check of the data accesses
  cost nothing that could be measured.
- Not modelled: lockup. A fault inside HardFault enters HardFault again.

## Results of step 2

- Contiki-NG firmware with the stack guard and non-executable RAM, on the
  CC2538 and nRF52840: a stack overflow by recursion, one by a large `memset`
  (CC2538), and a call to code in RAM each fault at the access, reboot and are
  reported. The same images without faults print what they print on main.
- `check-baseline.sh` is identical to main, and so are the RIOT, OpenThread
  and Contiki-NG examples. Two Zephyr examples (nRF52840) differ, by about
  30 us in the firmware's own time from the first line: Zephyr now finds an
  MPU and sets it up. With `CSIM_ARM_MPU=0` they are identical. With registers
  that respond and nothing enforced, the output equals that with the MPU, so
  no access is refused and the model adds no cycles.
- The region rules agree with a second, simple version of them for 120,000
  random addresses.
- Speed against main, wall time of a run, best of four:

  | | MPU not used | protections on |
  |---|---:|---:|
  | 3-node RPL-UDP, CC2538 | 0 % | +28 % |
  | 3-node RPL-UDP, nRF52840 | 0 % | +18 % |
  | TSCH, Firefly | +2 % | +15 % |
  | OpenThread, nRF52840 | +2 % | |

  `arm-bench` `fw-cc2538-udp`: -0.4 % with clang, +5 % with gcc 16. The
  synthetic benchmarks are where step 1 left them (gcc `it-block`: +6 %).
  `fw-zephyr-sync`: 5.6 times slower with clang and 6.4 with gcc, almost all
  of it because the JIT is off; with the JIT off on both sides, the checks
  cost 10 %.

## Results of step 3

- A bare-metal program with 6,000 random cases gives the same result here
  (nRF52840) and in QEMU's `mps2-an385`: which handlers run, in which order,
  with which `EXC_RETURN`, stack pointer, `CFSR`, `HFSR` and `MMFAR`. The
  cases vary the stack, the priorities, the permissions, the privilege and
  what the handlers do. `tools/check-mpu-qemu.sh` repeats this.
- That comparison found one error in the first version: a frame that can be
  read but not written, with an interrupt waiting. The chip tail-chains and
  touches no frame; the model unstacked and stacked again, and faulted. It
  now tail-chains when the MPU refuses the frame. Elsewhere it still unstacks
  and stacks, as before, so the timing of other firmware does not change.
- Contiki-NG firmware (CC2538 and nRF52840) whose stack is too full for an
  interrupt reports a stack overflow. The overflow by recursion of step 2 is
  now reported as one as well, not as a bad address with an empty frame.
- Everything compared in step 2 prints the same as after step 2, and the
  speed is the same within the noise. `fw-cc2538-udp` with gcc went from +5 %
  to +3 %, so that difference depends on code placement.
- Not modelled: what a chip does to the part of the frame that is permitted
  (it is written here), and `ICSR.VECTPENDING` for external interrupts.

## Results of step 4

- `tools/check-mpu-qemu.sh` runs its program on the Cortex-M33 too, in Secure
  state: 20,000 random cases give the same result here (nRF54L15) and in
  QEMU's `mps2-an505`. They include regions that overlap, and twelve
  instructions that move the stack pointer, with a limit close to it. A
  quarter of the cases meet a stack limit fault.
- QEMU's program does not enter Non-secure state. The two MPUs, their fault
  registers, `TT` and the gateway instruction are checked by `arm-correctness`
  only, against the architecture as we read it.
- Contiki-NG firmware for the nRF54L15 with the protections on reports a stack
  overflow by recursion, a stack too full for an interrupt, and a call to code
  in RAM, and reboots after each. With `CSIM_ARM_MPU=0` none of them is found.
- `check-baseline.sh` is identical to main, and so are the four TrustZone
  images, the shell and an RPL-UDP network with the protections on and off.
- `arm-bench` against main, best of six: -5 % to +1 % with clang for code that
  uses neither, 0 % to +8 % with gcc 16 (`fw-cc2538-udp`: -2 % and +4 %).
  `fw-zephyr-sync`, which turns the MPU on, is 5.5 and 6 times slower.
- `CCR.STKOFHFNMIGN` is followed, so HardFault can run below the limit.
- Not checked on a board: the number of regions, and what the chip does where
  the architecture leaves a choice. An instruction that raises the stack
  pointer from below the limit to above it faults here, as in QEMU, if it
  loads or stores; `ADD` does not.

## Decisions

All three were accepted as recommended.

1. **On by default?** Yes, since the chip has it. Add
   `CSIM_ARM_MPU=0` to turn it off, as `CSIM_ARM_JIT=0` does for the JIT, to
   find out quickly whether the MPU causes a difference.
2. **Interpreter only while the MPU is on?** Yes, for the first
   version, given the numbers above.
3. **CC2538 watchdog in this work?** Yes, as a separate change
   before step 5.
