#!/usr/bin/env bash
# validate.sh [-o OUTDIR] MODE [ARGS]  -- the KlaussCPU toolchain validation driver.
#
# Modes (see README.md for what each one checks and how long it takes):
#   quick                 emulator corpus at -O1 and -O2 against the committed
#                         UART baselines, instruction counts and .text sizes,
#                         the misaligned-access trap on the emulator, 4 ABI
#                         conformance seeds, 30 Csmith seeds
#   full                  quick, plus 300 Csmith seeds (-O0 -O1 -O2 -Os -Oz), 150
#                         --float seeds, 30 ABI seeds, 100 g-invariance seeds,
#                         the KlaussCPU lit tests and unit tests, lldb end to
#                         end on the emulator, and an oracle snapshot (diffed
#                         against ORACLE_BASE when set)
#   board                 the misaligned-access trap, the board suite at -O1 (each program twice), CoreMark
#                         and Embench-IoT at -O2 and -Os (BENCH=0 skips them),
#                         compared with baselines/perf.tsv
#   zephyr                Zephyr apps: build, emulator, board (VNC, SSH),
#                         compared with baselines/perf.tsv
#   csmith N [FIRST]      N Csmith seeds on the emulator (-O0 -O1 -O2 -Os -Oz)
#   csmith-board N [FIRST]  N Csmith seeds, one ELF per level (-O1 -O2) run on
#                         the emulator AND the board: board vs emulator vs host
#   abi [N] [FIRST]       N ABI conformance seeds (default 8)
#   g-invariance [N] [FIRST]  N Csmith programs (default 100) compiled with -g
#                         and -g0 at -Oz and -Os -moutline: the .text must be
#                         identical
#   cfi [N] [FIRST]       unwind info against emulator runs (cfi_run.sh): N
#                         Csmith programs (default 100) at -O2 -g, -O3 -g and
#                         -O3 -g without ENTER/LEAVE, and the corpus at
#                         -O3 -g; at every PC the CFI must
#                         recover the caller's CFA, return address, R15, R4-R7
#                         (after a self-test of the checker on faulty CFI)
#   lldb                  lldb end to end on the emulator (lldb_e2e.sh):
#                         dbgtest at -O0/-O1/-O2, Zephyr and FreeRTOS
#   lldb-board            the same on the board (DEBUG_EN=1 bitstream, a
#                         klausscc built with --features board)
#   oracle [BASE]         snapshot the toolchain's output bytes; diff with BASE
#   selftest [EMU_RUN [BOARD_RUN]]  fault injection for the harness itself
#                         (selftest.sh); runs the -O1 corpus first unless an
#                         emu_suite.sh -O1 output dir is given
#   baseline DIR...       rewrite baselines/ from the output dirs of a quick,
#                         board and/or zephyr run (after an intended change)
#   deps CHECKOUT         link the gitignored prerequisites (picolibc-install,
#                         lwip, wolfSSL/wolfSSH sources, the west workspace,
#                         doomgeneric, the benchmark sources) from another
#                         runtime checkout into this one
#
# OUTDIR defaults to $VALIDATE_OUT/<mode>-<time> ($VALIDATE_OUT defaults to
# ${TMPDIR:-/tmp}/klausscpu-validate).  Environment: see common.sh
# (KLAUSSCPU_LLVM_BIN, KLAUSSCC, BOARD_LOCK, JOBS), csmith_lib.sh, and
#   CSMITH_SEED   first Csmith seed for quick/full (default 1)
#   PERF_TOL      override every perf tolerance (percent)
#   STATS_TOL     instruction-count / .text growth that is flagged (default 2%)
# Prints a PASS/FAIL line per check and a summary; exits 1 if anything failed.
set -uo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=
if [ "${1:-}" = -o ]; then OUT=$2; shift 2; fi
MODE=${1:-}; shift || true
[ -n "$MODE" ] || { sed -n '2,/^set -uo/p' "$0" | sed '$d; s/^# \{0,1\}//'; exit 2; }

if [ "$MODE" = deps ]; then
  RT=$(cd "$HERE/../.." && pwd)
  SRC=$(cd "${1:?usage: validate.sh deps <checkout>}" && pwd)
  for p in picolibc-install lwip freertos/FreeRTOS-Kernel \
           freertos/wolfssl/wolfssl-src freertos/wolfssl/wolfssh-src \
           zephyr-ws/zephyr zephyr-ws/modules zephyr-ws/.west zephyr-ws/.venv \
           zephyr-ws/klausscpu-zephyr/apps/doom/doomgeneric-src \
           baremetal/benchmarks/coremark baremetal/benchmarks/embench-iot; do
    if [ -e "$SRC/$p" ] && [ ! -e "$RT/$p" ]; then
      ln -s "$SRC/$p" "$RT/$p" && echo "linked $p"
      # .gitignore names these as directories ("lwip/"), which does not match
      # a symlink: keep the links out of 'git status' and 'git add -A'.
      ex=$(git -C "$RT" rev-parse --path-format=absolute --git-path info/exclude 2>/dev/null) &&
        { mkdir -p "$(dirname "$ex")"; grep -qxF "/$p" "$ex" 2>/dev/null || echo "/$p" >>"$ex"; }
    fi
  done
  exit 0
fi

. "$HERE/common.sh"
[ -n "$OUT" ] || OUT=${VALIDATE_OUT:-${TMPDIR:-/tmp}/klausscpu-validate}/$MODE-$(date +%Y%m%d-%H%M%S)
# Every log and the summary go under OUT: if it cannot be resolved or created,
# stop here.  Carrying on with an empty OUT wrote to / and, with no FAIL line
# in an unwritable summary, ended "PASSED".
ABS=$(realpath -m "$OUT") && [ -n "$ABS" ] || die "cannot resolve the output directory '$OUT'"
OUT=$ABS
mkdir -p "$OUT" || die "cannot create the output directory $OUT"
SUM=$OUT/summary.txt
: >"$SUM" || die "cannot write $SUM"
BASE=$HERE/baselines
NFAIL=0   # failures seen by result() in this shell, independent of $SUM
result() {   # result PASS|FAIL <check> <detail>
  [ "$1" = PASS ] || NFAIL=$((NFAIL + 1))
  printf '%-4s %-28s %s\n' "$1" "$2" "$3" | tee -a "$SUM"
}
run() {      # run <check> <logfile> <command...> -- PASS/FAIL on the command's status
  local name=$1 log=$2; shift 2
  if "$@" >"$log" 2>&1; then result PASS "$name" "$(grep -v '^ *$' "$log" | tail -n 1)"
  else result FAIL "$name" "see $log"; fi
}
echo "validate $MODE: toolchain $(toolchain_id) (KLAUSSCPU_LLVM_BIN=$LLVM_BIN), klausscc $KLAUSSCC, output $OUT"
case $MODE in board|zephyr|csmith-board|lldb-board) echo "validate $MODE: board lock $BOARD_LOCK (every session sharing the board must use the same file)" ;; esac

emu_corpus() {
  local O
  for O in -O1 -O2; do
    "$HERE/emu_suite.sh" "$OUT/emu$O" "$O"
    if "$HERE/compare.sh" "$BASE/emu$O" "$OUT/emu$O" >"$OUT/emu$O.cmp" 2>&1; then
      result PASS "emulator corpus $O" "$(grep '^uart:' "$OUT/emu$O.cmp")"
    else
      result FAIL "emulator corpus $O" "$(grep -E '^uart:|^build errors' "$OUT/emu$O.cmp" | tr '\n' ' ') -- see $OUT/emu$O.cmp"
    fi
    grep -E '^(STOP|MISSING|NOT IN BASE|=== DIFF|VERDICT|ORDER)|WARN|^instructions|^\.text' "$OUT/emu$O.cmp" | sed 's/^/     /'
  done
}
abi() {   # abi <count> [first]
  run "ABI conformance x$1" "$OUT/abi.log" env OUT="$OUT/abi" PICOLIBC="$(picolibc_for_toolchain)" \
    "$RT/abi-test/run_abi_test.sh" "${2:-1}" "$1"
  rm -rf "$OUT/abi"
}
csmith() {   # csmith <name> <first> <count> [CSMITH_OPTS, default: $CSMITH_OPTS]
  local d=$OUT/$1 o=${4-${CSMITH_OPTS:-}}
  if CSMITH_OPTS=$o "$HERE/csmith_run.sh" "$2" "$3" "$d" >"$d.log" 2>&1; then
    result PASS "$1 ($3 seeds from $2${o:+ $o})" "$(tr '\n' ' ' <"$d.log")"
  else
    result FAIL "$1 ($3 seeds from $2${o:+ $o})" "$(tr '\n' ' ' <"$d.log") -- see $d/fail"
  fi
  rm -rf "$d/work"
}
g_invariance() {   # g_invariance <count> <first>
  if "$HERE/g_invariance.sh" "$2" "$1" "$OUT/g-invariance" >"$OUT/g-invariance.log" 2>&1; then
    result PASS "-g/-g0 .text ($1 seeds from $2)" "$(tail -n 1 "$OUT/g-invariance.log")"
  else
    result FAIL "-g/-g0 .text ($1 seeds from $2)" "$(tail -n 1 "$OUT/g-invariance.log") -- see $OUT/g-invariance/fail"
  fi
}
cfi_one() {   # cfi_one <name> <label> <cfi_run.sh mode and args before the outdir...>
  local name=$1 label=$2 mode=$3; shift 3
  if "$HERE/cfi_run.sh" "$mode" "$@" "$OUT/cfi-$name" >"$OUT/cfi-$name.log" 2>&1; then
    result PASS "CFI replay ($label)" "$(tail -n 1 "$OUT/cfi-$name.log")"
  else
    result FAIL "CFI replay ($label)" "$(tail -n 1 "$OUT/cfi-$name.log") -- see $OUT/cfi-$name/results.tsv"
  fi
}
cfi() {   # cfi <count> <first>
  cfi_one selftest "checker self-test" selftest
  cfi_one csmith "$1 seeds from $2, -O2 -O3, -O3 without ENTER/LEAVE" csmith "$2" "$1"
  cfi_one corpus "corpus -O3" corpus
}
lit() {
  local L=$LLVM_SRC
  [ -x "$LLVM_BIN/llvm-lit" ] || { result FAIL "lit" "no llvm-lit in $LLVM_BIN"; return; }
  # lldb's KlaussCPU tests (a KlaussCPU directory or a klausscpu-* file
  # anywhere under lldb/test), when this build has lldb.
  local -a lldb=()
  if [ -x "$LLVM_BIN/lldb" ] && [ -d "$L/lldb/test" ] &&
     [ -f "$LLVM_BIN/../tools/lldb/test/Shell/lit.site.cfg.py" ]; then   # LLDB_INCLUDE_TESTS=ON
    mapfile -t lldb < <(find "$L/lldb/test" -path '*/Inputs' -prune -o \
      \( -type d -name KlaussCPU -print -prune \) -o \( -type f -iname 'klausscpu-*' -print \) 2>/dev/null | sort)
  fi
  run "lit (KlaussCPU)" "$OUT/lit.log" "$LLVM_BIN/llvm-lit" -s \
    "$L/llvm/test/CodeGen/KlaussCPU" "$L/llvm/test/MC/KlaussCPU" "$L/llvm/test/MC/Disassembler/KlaussCPU" \
    "$L/llvm/test/DebugInfo/KlaussCPU" "$L/llvm/test/Transforms/LoopUnroll/KlaussCPU" \
    "$L"/lld/test/ELF/klausscpu-* "$L"/clang/test/CodeGen/klausscpu-*.c \
    "$L"/clang/test/Driver/klausscpu-*.c "$L"/clang/test/Preprocessor/klausscpu-*.c \
    "${lldb[@]}"
  local U=$LLVM_BIN/../unittests/Target/KlaussCPU/KlaussCPUTests
  if [ -x "$U" ]; then run "unit tests (KlaussCPUTests)" "$OUT/unittests.log" "$U"; fi
}
oracle() {   # oracle [BASE] -- snapshot, then diff with BASE when given
  if ! "$HERE/oracle.sh" "$OUT/oracle" >"$OUT/oracle.log" 2>&1; then
    result FAIL "oracle snapshot" "oracle.sh failed: see $OUT/oracle.log"
  elif [ -n "$1" ]; then
    run "oracle vs $1" "$OUT/oracle.diff" "$HERE/oracle_diff.sh" "$1" "$OUT/oracle"
  else
    result PASS "oracle snapshot" "$OUT/oracle (give a base, or ORACLE_BASE in full mode, to diff)"
  fi
}
lldb_e2e() {   # lldb_e2e emu|board
  if [ ! -x "$LLVM_BIN/lldb" ]; then result FAIL "lldb e2e ($1)" "no lldb in $LLVM_BIN"; return; fi
  "$HERE/lldb_e2e.sh" "$OUT/lldb-$1" "$1" >"$OUT/lldb-$1.log" 2>&1
  if grep -q '^FAIL' "$OUT/lldb-$1.log" || ! grep -q '^PASS' "$OUT/lldb-$1.log"; then
    result FAIL "lldb e2e ($1)" "$(tail -n 1 "$OUT/lldb-$1.log") -- see $OUT/lldb-$1.log"
    grep '^FAIL' "$OUT/lldb-$1.log" | sed 's/^/     /'
  else
    result PASS "lldb e2e ($1)" "$(tail -n 1 "$OUT/lldb-$1.log")"
  fi
}
perf_check() {   # perf_check <metrics.tsv> <key-prefix-regex> <label>
  local b=$OUT/perf-baseline-$3.tsv
  grep -E "^(#|$2)" "$BASE/perf.tsv" >"$b"
  # shellcheck disable=SC2086
  run "perf vs baseline ($3)" "$OUT/perf-$3.cmp" \
    python3 -I "$HERE/perf.py" compare "$b" "$1" ${PERF_TOL:+--tol $PERF_TOL}
  grep -E 'REGRESSION|MISSING|improved' "$OUT/perf-$3.cmp" | sed 's/^/     /'
}

case $MODE in
quick)
  emu_corpus
  run "misalign trap (emulator)" "$OUT/misalign-emu.log" "$HERE/misalign.sh" "$OUT/misalign-emu" emu
  abi 4
  csmith csmith "${CSMITH_SEED:-1}" 30 ""
  ;;
full)
  emu_corpus
  abi 30
  csmith csmith "${CSMITH_SEED:-1}" 300 ""
  csmith csmith-float "$(( ${CSMITH_SEED:-1} + 300 ))" 150 --float
  g_invariance 100 "${CSMITH_SEED:-1}"
  lit
  lldb_e2e emu
  oracle "${ORACLE_BASE:-}"
  ;;
board)
  run "board idle state (VGA off)" "$OUT/idle.log" board_idle_state "$OUT"
  run "misalign trap (board)" "$OUT/misalign-board.log" "$HERE/misalign.sh" "$OUT/misalign-board" board
  "$HERE/board_suite.sh" "$OUT/board-O2" -O2
  if "$HERE/compare.sh" "$BASE/board-O2" "$OUT/board-O2" >"$OUT/board-O2.cmp" 2>&1; then
    result PASS "board suite -O2 (UART)" "$(grep '^uart:' "$OUT/board-O2.cmp")"
  else
    result FAIL "board suite -O2 (UART)" "$(grep '^uart:' "$OUT/board-O2.cmp") -- see $OUT/board-O2.cmp"
  fi
  grep -E '^(STOP|MISSING|NOT IN BASE|=== DIFF|VERDICT|ORDER)' "$OUT/board-O2.cmp" | sed 's/^/     /'
  if [ -s "$OUT/board-O2/repeat.txt" ]; then result FAIL "board repeat run" "$(tr '\n' ' ' <"$OUT/board-O2/repeat.txt")"
  else result PASS "board repeat run" "the runs agree"; fi
  if grep -v -E 'halted=1|^test_(rtos|sync) rc=124' "$OUT/board-O2/summary.txt" | grep -q .; then
    result FAIL "board halts" "$(grep -v -E 'halted=1|^test_(rtos|sync) rc=124' "$OUT/board-O2/summary.txt" | tr '\n' ' ')"
  else result PASS "board halts" "every program halted"; fi
  python3 -I "$HERE/perf.py" extract board "$OUT/board-O2" board.O2 >"$OUT/perf.tsv" 2>"$OUT/perf-noise.txt"
  [ -s "$OUT/perf-noise.txt" ] && sed 's/^/     /' "$OUT/perf-noise.txt"
  if [ "${BENCH:-1}" != 0 ]; then
    if "$HERE/bench.sh" "$OUT/bench" -O2 -Os >"$OUT/bench.log" 2>&1; then
      result PASS "CoreMark + Embench" "$(grep -E '^-O' "$OUT/bench.log" | tr '\n' ' ')"
    else
      result FAIL "CoreMark + Embench" "$(grep -E '^-O' "$OUT/bench.log" | tr '\n' ' ') -- see $OUT/bench"
    fi
    for O in O2 Os; do
      python3 -I "$HERE/perf.py" extract bench "$OUT/bench/$O" "bench.$O" >>"$OUT/perf.tsv"
    done
  fi
  perf_check "$OUT/perf.tsv" "board\.|bench\." board
  ;;
zephyr)
  run "board idle state (VGA off)" "$OUT/idle.log" board_idle_state "$OUT"
  "$HERE/zephyr/suite.sh" "$OUT" build emu board >"$OUT/zephyr.log" 2>&1
  grep -E '^(PASS|FAIL)' "$OUT/zephyr.log" | while read -r st rest; do result "$st" "zephyr" "$rest"; done
  perf_check "$OUT/perf.tsv" "zephyr\." zephyr
  ;;
lldb) lldb_e2e emu ;;
lldb-board) lldb_e2e board ;;
csmith)
  csmith csmith "${2:-${CSMITH_SEED:-1}}" "${1:?usage: validate.sh csmith N [FIRST]}"
  ;;
csmith-board)
  N=${1:?usage: validate.sh csmith-board N [FIRST]}; F=${2:-${CSMITH_SEED:-1}}
  if "$HERE/csmith_board.sh" "$F" "$N" "$OUT/csmith-board" >"$OUT/csmith-board.log" 2>&1; then
    result PASS "csmith-board ($N seeds from $F)" "$(tr '\n' ' ' <"$OUT/csmith-board.log")"
  else
    result FAIL "csmith-board ($N seeds from $F)" "$(tr '\n' ' ' <"$OUT/csmith-board.log") -- see $OUT/csmith-board/{board-emu,compiler}"
  fi
  rm -rf "$OUT/csmith-board/work"
  ;;
abi) abi "${1:-8}" "${2:-1}" ;;
g-invariance) g_invariance "${1:-100}" "${2:-${CSMITH_SEED:-1}}" ;;
cfi) cfi "${1:-100}" "${2:-${CSMITH_SEED:-1}}" ;;
selftest)
  E=${1:-}
  if [ -z "$E" ]; then "$HERE/emu_suite.sh" "$OUT/emu-O1" -O1; E=$OUT/emu-O1; fi
  run "harness self-test" "$OUT/selftest.log" "$HERE/selftest.sh" "$OUT/selftest" "$E" ${2:+"$2"}
  ;;
oracle) oracle "${1:-}" ;;
baseline)
  [ $# -ge 1 ] || die "usage: validate.sh baseline <run-dir>..."
  for d in "$@"; do
    for sub in emu-O1 emu-O2 board-O2; do
      [ -d "$d/$sub" ] || continue
      rm -rf "${BASE:?}/$sub"; mkdir -p "$BASE/$sub"
      for f in "$d/$sub"/*.out; do
        n=$(basename "$f" .out)
        # The whole filtered text, also for a program stopped by the cap:
        # compare.sh checks its first 12 lines and its verdicts.
        uart_filter "$f" >"$BASE/$sub/$n.txt"
        printf '%s\t%s\n' "$n" "$(stop_of "$f")" >>"$BASE/$sub/stop.tsv"
      done
      [ -f "$d/$sub/stats.tsv" ] && cp "$d/$sub/stats.tsv" "$BASE/$sub/"
      result PASS "baseline $sub" "from $d/$sub ($(toolchain_id))"
    done
    if [ -f "$d/perf.tsv" ]; then
      python3 -I "$HERE/perf.py" merge "$BASE/perf.tsv" "$d/perf.tsv" "$(toolchain_id)" &&
        result PASS "baseline perf" "merged $d/perf.tsv"
    fi
  done
  ;;
*) die "unknown mode '$MODE' (run without arguments for help)" ;;
esac

echo "---- summary ($OUT) ----"
cat "$SUM"
# PASSED needs positive evidence: at least one PASS line in the summary, no
# FAIL line there, and no failure counted by result() (a FAIL whose summary
# write was lost still counts; the zephyr mode's results come from a
# subshell, so the summary is the record for those).
if [ "$NFAIL" -ne 0 ] || grep -q '^FAIL' "$SUM" 2>/dev/null; then
  echo "validate $MODE: FAILED"; exit 1
fi
if ! grep -q '^PASS' "$SUM" 2>/dev/null; then
  echo "validate $MODE: FAILED (no check recorded a result in $SUM)"; exit 1
fi
echo "validate $MODE: PASSED"
