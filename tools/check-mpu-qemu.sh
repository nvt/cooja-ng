#!/usr/bin/env bash
# check-mpu-qemu.sh — do MPU faults around exceptions behave as in QEMU?
#
# Runs the same bare-metal program (tools/mpu-qemu/frames.c) here and in
# QEMU, and compares the output: thousands of random cases in which the MPU
# refuses an access or an exception frame, with which handlers ran, in which
# order, and what the fault registers held.
#
# Optional, and not part of CI: it needs qemu-system-arm and
# arm-none-eabi-gcc. Without them it says so and succeeds.
#
# Usage: tools/check-mpu-qemu.sh [number of cases, default 6000]
#   KEEP=1   keep the directory with the binaries and the output
# Exit 0 = same output or skipped, 1 = different, 2 = usage or build error.

set -u
cd "$(dirname "$0")/.."

CNGSIM=${CNGSIM:-./build/cngsim}
QEMU=${QEMU:-qemu-system-arm}
CC=${ARM_CC:-arm-none-eabi-gcc}
CASES=${1:-6000}

for tool in "$QEMU" "$CC"; do
    command -v "$tool" >/dev/null || { echo "SKIP: $tool not found"; exit 0; }
done
[ -x "$CNGSIM" ] || { echo "FAIL: $CNGSIM not built (run make)"; exit 2; }

TMP=$(mktemp -d)
if [ -n "${KEEP:-}" ]; then echo "keeping $TMP"; else trap 'rm -rf "$TMP"' EXIT; fi

build() {   # $1 = output, rest = extra flags
    local out=$1; shift
    "$CC" -mthumb -Os -Wall -Werror -ffreestanding -nostdlib -fno-builtin \
        -DCASES="$CASES" "$@" tools/mpu-qemu/frames.c -lgcc -o "$out" || exit 2
}

# Compare one core. $1 = name, $2 = our board, $3 = QEMU's machine
compare() {
    local name=$1 board=$2 machine=$3
    "$QEMU" -M "$machine" -display none -monitor none -serial stdio -semihosting \
        -kernel "$TMP/$name-qemu.elf" >"$TMP/$name-qemu.txt" 2>"$TMP/$name-qemu.err" &
    local qemu=$! waited=0
    "$CNGSIM" run "$TMP/$name-csim.elf" --board "$board" -t 600s --wall-timeout 60s 2>&1 |
        sed -n "s/.*$board[^]]*\] //p" | tr -d '\r' >"$TMP/$name-csim.txt"
    while kill -0 $qemu 2>/dev/null && [ $waited -lt 60 ]; do sleep 1; waited=$((waited + 1)); done
    kill $qemu 2>/dev/null && echo "$name: QEMU did not finish"
    wait $qemu 2>/dev/null
    tr -d '\r' <"$TMP/$name-qemu.txt" >"$TMP/$name-qemu.out"

    if [ "$(tail -1 "$TMP/$name-qemu.out")" != END ]; then
        echo "FAIL: $name: incomplete output from QEMU"; head -3 "$TMP/$name-qemu.err"; return 1
    fi
    if cmp -s "$TMP/$name-qemu.out" "$TMP/$name-csim.txt"; then
        echo "ok: $name: $CASES cases, same as $machine"
        return 0
    fi
    echo "FAIL: $name: different from $machine (< QEMU, > Cooja-NG)"
    diff "$TMP/$name-qemu.out" "$TMP/$name-csim.txt" | head -12
    return 1
}

V7="-mcpu=cortex-m3 -T tools/mpu-qemu/frames.ld"
build "$TMP/armv7m-qemu.elf" $V7
build "$TMP/armv7m-csim.elf" $V7 -DBOARD_NRF52840=1

failed=0
compare armv7m nrf52840-dk mps2-an385 || failed=1
exit $failed
