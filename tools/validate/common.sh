# shellcheck shell=bash
# common.sh -- sourced by every script in tools/validate/.
#
# Resolves the tools and trees the harness needs, from the environment first
# and then from the usual sibling-checkout layout:
#
#   KLAUSSCPU_LLVM_BIN  toolchain bin dir      (default <runtime>/../klausscpu-llvm/build/bin)
#   KLAUSSCPU_LLVM_SRC  klausscpu-llvm source  (default $KLAUSSCPU_LLVM_BIN/../..)
#   KLAUSSCC            klausscc binary        (default <runtime>/../klausscc/target/release/klausscc,
#                                               then klausscc on PATH)
#   KLAUSSCPU_RUNTIME   runtime checkout       (default: the one holding this script)
#   BOARD_LOCK          lock file every board command runs under (flock)
#                                              (default ${XDG_RUNTIME_DIR:-/tmp}/klausscpu-board.lock)
#   JOBS                parallel jobs          (default: nproc)
#
# Nothing here writes into the runtime checkout: the bare-metal builds run in
# a staged copy under the output directory (stage_baremetal).

VALIDATE_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
RT=$(cd "${KLAUSSCPU_RUNTIME:-$VALIDATE_DIR/../..}" && pwd)

die() { echo "validate: $*" >&2; exit 2; }
note() { echo "validate: $*" >&2; }

# The scripts use GNU coreutils (realpath -m, nproc, timeout), GNU sed
# (sed -i) and GNU grep (grep -P).  On macOS, put Homebrew's GNU coreutils,
# sed and grep first on PATH when they are installed; without them, stop
# instead of running the checks with BSD tools.  Each of these has turned a
# check into a silent PASS: an empty output directory from a failed
# 'realpath -m'; BSD 'sed -i' skipping selftest's injections; and BSD grep
# rejecting -P, so "! grep -qP '\t(DIFF|...)\t' results.tsv" in
# g_invariance.sh and cfi_run.sh was true whatever the results were.
if [ "$(uname -s)" = Darwin ]; then
  for pkg in coreutils gnu-sed grep; do
    for g in "/opt/homebrew/opt/$pkg/libexec/gnubin" "/usr/local/opt/$pkg/libexec/gnubin"; do
      [ -d "$g" ] || continue
      case ":$PATH:" in *":$g:"*) ;; *) PATH=$g:$PATH; export PATH ;; esac
      break
    done
  done
fi
if [ -z "${VALIDATE_TEXT_ONLY:-}" ]; then
  realpath -m / >/dev/null 2>&1 && command -v nproc >/dev/null 2>&1 &&
    command -v timeout >/dev/null 2>&1 ||
    die "needs GNU coreutils (realpath -m, nproc, timeout); on macOS: brew install coreutils gnu-sed grep"
  sed --version 2>/dev/null | grep -q 'GNU sed' ||
    die "needs GNU sed (sed -i); on macOS: brew install gnu-sed"
  printf 'a\tb\n' | grep -qP '\tb$' 2>/dev/null ||
    die "needs GNU grep (grep -P); on macOS: brew install grep"
fi

# A script that only compares text (compare.sh) sets VALIDATE_TEXT_ONLY=1
# before sourcing this file and needs no toolchain.
if [ -z "${VALIDATE_TEXT_ONLY:-}" ]; then
  if [ -z "${KLAUSSCPU_LLVM_BIN:-}" ]; then
    if [ -x "$RT/../klausscpu-llvm/build/bin/clang" ]; then
      KLAUSSCPU_LLVM_BIN=$(cd "$RT/../klausscpu-llvm/build/bin" && pwd)
    else
      die "KLAUSSCPU_LLVM_BIN is not set and $RT/../klausscpu-llvm/build/bin has no clang"
    fi
  fi
  export KLAUSSCPU_LLVM_BIN
  LLVM_BIN=$KLAUSSCPU_LLVM_BIN
  [ -x "$LLVM_BIN/clang" ] || die "no clang in KLAUSSCPU_LLVM_BIN=$LLVM_BIN"
  LLVM_SRC=${KLAUSSCPU_LLVM_SRC:-$(cd "$LLVM_BIN/../.." && pwd)}

  if [ -z "${KLAUSSCC:-}" ]; then
    if [ -x "$RT/../klausscc/target/release/klausscc" ]; then
      KLAUSSCC=$(cd "$RT/../klausscc/target/release" && pwd)/klausscc
    elif command -v klausscc >/dev/null 2>&1; then
      KLAUSSCC=$(command -v klausscc)
    else
      die "KLAUSSCC is not set, ../klausscc is not built and klausscc is not on PATH"
    fi
  fi
  export KLAUSSCC
fi

BOARD_LOCK=${BOARD_LOCK:-${XDG_RUNTIME_DIR:-/tmp}/klausscpu-board.lock}
export BOARD_LOCK
JOBS=${JOBS:-$(nproc)}

# board <timeout-seconds> <elf> <out-file>
# Load <elf> over the UART and capture the board's output until the CPU halts
# or the timeout expires, holding $BOARD_LOCK for the whole run.  Returns
# klausscc's status (124 on timeout).
board() {
  flock "$BOARD_LOCK" timeout "$1" "$KLAUSSCC" -i "$2" -s -m </dev/null >"$3" 2>&1
}

# board_idle_state <outdir> -- put the board's peripherals back to their reset
# state before a measurement: the VGA controller keeps scanning DRAM out after
# a GUI program (programs/vga_off.c), which doubles the CPU's cache-miss
# penalty.  Builds vga_off in a staged copy and runs it under the board lock.
board_idle_state() {
  local d=$1/idle
  rm -rf "$d"; mkdir -p "$d"
  stage_baremetal "$d"
  make -C "$STAGED_BM" vga_off.elf OPT=-O1 >"$d/build.log" 2>&1 || { note "vga_off did not build (see $d/build.log)"; return 1; }
  board 30 "$STAGED_BM/vga_off.elf" "$d/out.txt"
  grep -aq 'CTRL now 0x8' "$d/out.txt" || { note "vga_off did not reset the VGA controller (see $d/out.txt)"; return 1; }
  rm -rf "$d/tree"
  echo "board idle state: VGA scan-out off ($(grep -a 'CTRL was' "$d/out.txt" | tr -d '\r'))"
}

# emu <max-instructions> <elf> <out-file> [timeout]
emu() {
  timeout "${4:-600}" "$KLAUSSCC" -i "$2" --emulate --max-instructions "$1" </dev/null >"$3" 2>&1
}

# uart_filter <capture> -- the program's UART text with the lines that change
# legitimately with code generation or timing removed (cycle counts, timers,
# addresses, the loader's progress lines, interrupt-count races; Zephyr log
# timestamps and colour codes are stripped).  Everything else (self-check
# results, computed values) must not change.  A line that starts with PASS or
# FAIL is a self-check result and is always kept, whatever else it mentions
# (e.g. crypto_selftest's "PASS  SHA256 ... (55 bytes)").
# test_big lists the SD card's root directory ("    NAME  SIZE B", one line
# per file) and prints the card's free space ("  free: N KB"); both follow
# whatever is on the card, so they are dropped (UART_DROP4).  Its PASS/FAIL
# lines for f_readdir, f_getfree, f_mkdir, ... stay and check the card works.
UART_DROP1='^[0-9]{2}:[0-9]{2}:[0-9]{2}|DMIPS|tick count|Sent |bytes|baud'
UART_DROP2='time=|cycles|CPI|instr=|Calibrated|iterations|Dhrystones|DMIPS|us/run|ms/run|FASTPATH|^mix|^cyc:|^cache:|^branch:|^CSV|^HAZ,|^haz:|Microseconds|per Second|Emulator finished|Arr_2_Glob|^Cycles|^Instructions +:|/Dhrystone|time +:|CLOCK_MS|addr +=|INT_VEC|Runs +:|0x0000[0-9a-f]{4}$'
UART_DROP3='Sending to board|Completed with|heap_start|^ +sample: |^ +(wbacks|stalls|rd|wr|hits|miss|evict|total)[a-z_]* *:|bigdir|entries|ISR increments; plain counter lost'
UART_DROP4='^    [^ ].* [0-9]+ B$|^  free: [0-9]+ KB$'
export UART_DROP1 UART_DROP2 UART_DROP3 UART_DROP4
uart_filter() {
  local f=$1
  {
    if grep -aq -- '--- Captured UART output ---' "$f"; then
      sed -n '/--- Captured UART output ---/,$p' "$f"
    elif grep -aq 'Load Complete OK' "$f"; then
      sed -n '/Load Complete OK/,$p' "$f"
    else
      cat "$f"
    fi
  } | tr -d '\r' | sed -E 's/\x1b\[[0-9;]*m//g; s/^\[[0-9]{2}:[0-9]{2}:[0-9]{2}\.[0-9]{3},[0-9]{3}\] //' \
    | LC_ALL=C awk '/^[ \t]*(PASS|FAIL)/ { print; next }
        $0 !~ ENVIRON["UART_DROP1"] && $0 !~ ENVIRON["UART_DROP2"] && $0 !~ ENVIRON["UART_DROP3"] && $0 !~ ENVIRON["UART_DROP4"]'
}

# stop_of <capture> -- why the run ended: the emulator's stop reason (Halt,
# InstructionCap, Trap, InvalidOpcode, PcOutOfRange, WaitForever), Halt for a
# board run that printed "CPU halted", and "none" otherwise (a board run
# stopped by its timeout, or an emulator run killed by its own timeout).
stop_of() {
  local s
  s=$(grep -ao 'stop = [A-Za-z]*' "$1" | head -1)
  if [ -n "$s" ]; then echo "${s#stop = }"
  elif grep -aq 'CPU halted' "$1"; then echo Halt
  else echo none; fi
}

# verdicts -- filter: the distinct self-check verdict lines of filtered UART
# text on stdin (lines with a PASS or FAIL word, or "Result:"), with every run
# of digits replaced by '#' so that a counter in the line ("pass 17: FAIL
# ...", "consumed total : 820") does not make two verdicts differ.  compare.sh
# checks these for a program the emulator stops at the instruction cap, whose
# later output depends on how fast the code runs.
verdicts() {
  LC_ALL=C grep -aE '(^|[^A-Za-z])(PASS|FAIL)(ED)?([^A-Za-z]|$)|Result:' | sed -E 's/[0-9]+/#/g' | LC_ALL=C sort -u
}

# emu_instructions <capture> -- instructions the emulator executed.
emu_instructions() {
  grep -ao 'finished: [0-9]*' "$1" | grep -o '[0-9]*' | head -1
}

# stage_baremetal <dir>
# Make <dir>/tree a build tree for baremetal/: a copy of baremetal/ (without
# build products) beside symlinks to every other top-level entry of the
# runtime checkout, so the Makefile's ROOT (baremetal/..) resolves to it.
# Builds then never touch the checkout and can run side by side.  The
# benchmark sources (gitignored) are linked from the checkout when present,
# and fetched into the copy otherwise.
stage_baremetal() {
  local T=$1/tree e
  rm -rf "$T"; mkdir -p "$T"
  for e in "$RT"/* "$RT"/.[!.]*; do
    [ -e "$e" ] || continue
    case $(basename "$e") in baremetal|.git) continue ;; esac
    ln -s "$e" "$T/"
  done
  mkdir -p "$T/baremetal"
  (cd "$RT/baremetal" && tar cf - --exclude='*.o' --exclude='*.d' --exclude='*.elf' \
      --exclude='*.llext' --exclude='*.nm' --exclude=bench-build --exclude=bench-results \
      --exclude=benchmarks/coremark --exclude=benchmarks/embench-iot .) | (cd "$T/baremetal" && tar xf -)
  for e in coremark embench-iot; do
    if [ -d "$RT/baremetal/benchmarks/$e" ]; then ln -s "$RT/baremetal/benchmarks/$e" "$T/baremetal/benchmarks/$e"; fi
  done
  [ -e "$RT/picolibc-install/lib/libc.a" ] || [ -n "${PICOLIBC:-}" ] ||
    die "$RT/picolibc-install is missing: run ./build-picolibc.sh, or 'validate.sh deps <checkout>' to link another checkout's"
  STAGED_BM=$T/baremetal
}

# toolchain_id -- the klausscpu-llvm commit clang was built from, plus a note
# when the source tree has uncommitted changes.
toolchain_id() {
  local tc dirty
  tc=$("$LLVM_BIN/clang" --version 2>/dev/null | grep -o 'klausscpu-llvm[^ ]* [0-9a-f]*' | awk '{print substr($2,1,12)}')
  dirty=$(git -C "$LLVM_SRC" status --porcelain --untracked-files=no 2>/dev/null | grep -q . && echo "+dirty")
  echo "${tc:-unknown}${dirty}"
}

# abi_version -- the ABI version (low byte of e_flags) the toolchain emits.
abi_version() {
  local d fl; d=$(mktemp -d)
  echo 'int f(void){return 0;}' > "$d/a.c"
  if "$LLVM_BIN/clang" -target klausscpu-unknown-elf -c "$d/a.c" -o "$d/a.o" 2>/dev/null; then
    fl=$("$LLVM_BIN/llvm-readelf" -h "$d/a.o" | awk '/Flags:/{print $2}')
    echo $(( ${fl:-0} & 0xff ))
  fi
  rm -rf "$d"
}

# picolibc_for_toolchain -- the picolibc install, which must be built with the
# current toolchain (lld refuses to mix ABI versions).  $PICOLIBC overrides.
picolibc_for_toolchain() {
  if [ -n "${PICOLIBC:-}" ]; then echo "$PICOLIBC"; return; fi
  echo "$RT/picolibc-install"
}
