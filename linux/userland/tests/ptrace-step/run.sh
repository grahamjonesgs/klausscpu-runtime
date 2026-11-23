#!/usr/bin/env bash
# linux/userland/tests/ptrace-step/run.sh [outdir] — build ptrace-step, the
# test of ptrace's hardware single step and watchpoints (arch/klausscpu/
# kernel/ptrace.c, klaussCPU MMU_PLAN.md §13), for the board:
# <outdir>/ptrace-step (default linux-ws/ptrace-step), static, so it runs on
# the SD system and in the busybox initramfs alike.
#
# Board: scp it over and run it (any user); it ends with "ptrace-step: PASS".
# On a bitstream without the feature it says "single step not supported" /
# "watchpoints not supported", skips those cases and still passes.
# Emulator: tools/validate/linux.sh <out> busybox builds and runs it
# (LINUX_USTEP=0: klausscc --no-ustep).
#
#   KLAUSSCPU_LLVM_BIN  toolchain (default ../klausscpu-llvm/build/bin)
#   KLAUSSCPU_SYSROOT   musl sysroot (default linux-ws/dyn/sysroot)
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
RT=$(cd "$HERE/../../../.." && pwd)
OUT=${1:-$RT/linux-ws/ptrace-step}
mkdir -p "$OUT"
# -idirafter: <asm/klausscpu-debug.h> from the kernel tree when the
# sysroot's kernel headers predate it, without letting the arch's other
# uapi headers shadow the sysroot's.
"$RT/linux/rustc/klausscpu-clang" -O2 -Wall -Werror -static \
  -idirafter "$RT/linux/arch/klausscpu/include/uapi" \
  "$HERE/ptrace-step.c" -o "$OUT/ptrace-step"
echo "built $OUT/ptrace-step"
