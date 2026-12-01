# tools/validate — toolchain validation harness

The checks every klausscpu-llvm change goes through before it is committed:
the bare-metal corpus on the emulator, Csmith differential testing (on the
emulator, and on the board against the emulator), the C ABI conformance test,
a byte-for-byte "oracle" of the toolchain's output, the board suite with its
cycle counts, CoreMark and Embench-IoT, the Zephyr apps, and lldb end to end
on the emulator and the board.  One driver runs
the right subset and prints a PASS/FAIL summary:

```sh
export KLAUSSCPU_LLVM_BIN=<klausscpu-llvm>/build/bin
tools/validate/validate.sh quick            # ~1 min, emulator only
tools/validate/validate.sh full             # ~4 min, emulator + lit + lldb + oracle
BOARD_LOCK=/path/board.lock tools/validate/validate.sh board    # ~4 min on the board
BOARD_LOCK=/path/board.lock tools/validate/validate.sh zephyr   # ~15 min on the board
tools/validate/validate.sh csmith 300 120000          # 300 seeds from 120000
BOARD_LOCK=/path/board.lock tools/validate/validate.sh csmith-board 100 120000
tools/validate/validate.sh oracle [<previous oracle dir>]
tools/validate/validate.sh cfi 100 120000   # ~4 min, unwind info vs emulator runs
tools/validate/validate.sh lldb             # ~15 s, lldb on the emulator
BOARD_LOCK=/path/board.lock tools/validate/validate.sh lldb-board  # ~15 s on the board
```

Each run writes into `-o <outdir>` (default
`${VALIDATE_OUT:-${TMPDIR:-/tmp}/klausscpu-validate}/<mode>-<time>`), ends
with `validate <mode>: PASSED` or `FAILED`, and exits 0 or 1.  Every check's
log is in the output directory; `summary.txt` repeats the PASS/FAIL lines.
A full run needs about 300 MB in the output directory while it runs (the
oracle alone is 80 MB).  On a tmpfs `/tmp` with a per-user quota, a full
quota makes builds and links fail ("Disk quota exceeded", even a linker bus
error): that shows up as FAILs, never as a PASS, but it is not a compiler
problem.

## What it needs

| | |
|---|---|
| `KLAUSSCPU_LLVM_BIN` | the toolchain's `bin/` (default `<runtime>/../klausscpu-llvm/build/bin`) |
| `KLAUSSCPU_LLVM_SRC` | the klausscpu-llvm source tree, for the compiler-rt sources, lit and the oracle's test inputs (default `$KLAUSSCPU_LLVM_BIN/../..`) |
| `KLAUSSCC` | klausscc (default `<runtime>/../klausscc/target/release/klausscc`, then `klausscc` on `PATH`).  The emulator and the board loader. |
| `BOARD_LOCK` | every board command runs under `flock $BOARD_LOCK`, so several sessions can share the board (default `${XDG_RUNTIME_DIR:-/tmp}/klausscpu-board.lock`; everyone sharing the board must use the same file, and the board modes print the one they use in their first lines) |
| `JOBS` | parallel jobs (default `nproc`) |
| `KLAUSSCPU_BOARD_IP`, `KLAUSSCPU_SSH_PASS` | the board's address for the Zephyr VNC grabs and SSH session (default 192.168.68.59, and ssh_server.c's default password) |
| `ZEPHYR_WS` | the west workspace (default `<runtime>/zephyr-ws`) |
| host tools | `gcc` with ASan/UBSan, `csmith` (and `/usr/include/csmith`, else the `include/csmith*` next to the binary; `CSMITH_INC` overrides), `python3` (PIL for the VNC grabs), `flock`, `ssh`, GNU coreutils, GNU sed and GNU grep |

On macOS, `brew install coreutils gnu-sed grep csmith flock bash` (and
`meson` for `build-picolibc.sh`; `swig` for an lldb with the Python the
FreeRTOS thread plugin needs); `common.sh` puts Homebrew's GNU `coreutils`,
`sed` and `grep` first on `PATH` itself and stops if they are missing.  The
board modes need `flock`, and `full` needs bash 4 or later (`mapfile`,
`declare -A`): macOS ships 3.2, so Homebrew's bash must come before `/bin`
on `PATH` (the scripts use `#!/usr/bin/env bash`).

The runtime checkout must have its gitignored prerequisites: `picolibc-install`
(`./build-picolibc.sh`), and for the network programs `lwip` (`./get-lwip.sh`);
for Zephyr the west workspace, the wolfSSL/wolfSSH sources and doomgeneric.
In a fresh clone, `validate.sh deps <other checkout>` symlinks all of them
from an existing checkout instead (and lists the links in
`.git/info/exclude`, so `git status` and `git add -A` leave them alone).  The benchmark sources are fetched on
first use if `baremetal/benchmarks/{coremark,embench-iot}` are missing.

The harness never builds in the checkout: each bare-metal build runs in a
staged copy of `baremetal/` under the output directory (the other top-level
directories are symlinked), so it can run next to development work and
several runs can go at once.  `make clean` in `baremetal/` is not needed.

## Modes

**quick** — `emu_suite.sh` builds every bare-metal program (`make all`) at
-O1 and at -O2 and runs each on the emulator (800M-instruction cap).
`compare.sh` compares the UART output with `baselines/emu-O1` and
`baselines/emu-O2`, after filtering the lines that change legitimately with
code generation (cycle and time figures, addresses, the loader's lines, the
interrupt race count in test_atomic, test_big's SD-card root listing and
free-space line (they follow the card's contents; its `PASS f_readdir` and
`PASS f_getfree` verdicts stay), Zephyr log timestamps: `uart_filter` in
`common.sh`; a line that starts with `PASS` or `FAIL` is always kept).
How each run ended must match the baseline too (`baselines/*/stop.tsv`:
`Halt`, `InstructionCap`, `Trap`, `InvalidOpcode`, ...): a program that used
to halt and now hangs, traps or is killed fails with `STOP <prog>: Halt ->
<new>` even when every line it printed is the same.  A program whose
baseline stop is `InstructionCap` (it idles or waits for a peripheral the
emulator does not model, so the cap stops it; today test_rtos, test_sync,
adventure, blit_capture, crypto_selftest, crypto_test, eth_test and the six
network demos, see `stop.tsv`) prints more or less before the cap, and
interleaves its tasks differently, as the code gets faster or slower.  It
is compared on its first 12 lines (in any order: a reordering is listed as
`ORDER` but does not fail) and on its self-check verdicts anywhere in the
output: the distinct lines with a `PASS` or `FAIL` word or `Result:`,
digits ignored (`verdicts` in `common.sh`).  Every verdict of the baseline
must still be printed (`VERDICT <prog> lost: Result: PASS` fails, e.g.
when test_rtos's line 39 turns FAIL or never comes), and a new verdict
that says FAIL fails (`VERDICT <prog> new:`); a new PASS verdict, from a
run that now gets further, is only listed.  Every other program is
compared on its whole output.  The summary line reads `uart: N programs, D
differ, S stop differently, M missing`.  It also prints the emulator instruction count and `.text` size of every program
that changed, the totals, and a WARN for any program that grew by more than
`STATS_TOL` (2%).  Then 4 ABI conformance seeds and 30 Csmith seeds.

**misalign** (part of `quick` on the emulator and of `board` on both) —
`misalign.sh`: `programs/test_misalign.c` for CASE=0 (byte, MEMGET32 and
64-bit accesses at every misalignment must not trap; the output must match
between emulator and board) and for each trapping case (a 16-bit access at an
odd address, a 32-bit one not 4-aligned: loads, stores, signed, indexed; built
at -O1 and -O2, with the address hidden from the compiler, which would
otherwise split an access it can see is misaligned).  A trapping program
must stop the emulator with `Misaligned`, and on the board print a crash dump
with `ERR=0A`, PC inside the faulting function, and the call chain in F1 and
F3 (return addresses into the two callers), and never retire the access.
The klaussCPU 3508f87 core traps these (older ones aligned the address down).

**full** — quick, plus 300 Csmith seeds at -O0/-O1/-O2/-Os/-Oz (from
`CSMITH_SEED`, default 1), 150 `--float` seeds, 30 ABI seeds, 100
g-invariance seeds (see below), the KlaussCPU
lit tests (`llvm/test/{CodeGen,MC,MC/Disassembler,DebugInfo,Transforms/LoopUnroll}/KlaussCPU`,
`lld/test/ELF/klausscpu-*`, `clang/test/{CodeGen,Driver,Preprocessor}/klausscpu-*`,
and when the build has lldb and its tests (`LLDB_INCLUDE_TESTS=ON`) every
`KlaussCPU` directory or `klausscpu-*` file under `lldb/test`) and
`KlaussCPUTests`, lldb end to end on the emulator (the `lldb` mode), and an
oracle snapshot, diffed against `ORACLE_BASE` when that is set (a failed
`oracle.sh` is a FAIL).

**board** — first `vga_off` (programs/vga_off.c, also before `zephyr`): the
VGA controller keeps scanning DRAM out after a GUI program, and with it on
the CPU's cache-miss penalty doubles (klaussCPU 3508f87: 29 -> 56 cycles,
`mem_stream` +31%, `ptr_chase` +50%), so a board run after a Zephyr GUI app
would fail the perf comparison; then `misalign.sh` on the board, then `board_suite.sh` builds the
self-checking programs at -O2, the runtime's default level (among them `test_hwcg`, the compiler's code for
the 3508f87 instructions: FBR W / imm32 at every predicate and at the range
limit, CMPRVW.S, MULV.S; `test_leapc`: LEAPC.S around +-32 KiB; `test_icall`: calls whose callee's
I-cache line fill meets the return-address push, the klaussCPU c1874cf bug, which it
catches on bc527b1/be78350; `test_diei`;
`test_flags`), plus
Dhrystone with `-fno-builtin` (`dhrystone_nobuiltin`, the like-for-like
figure: since strcpy/strcmp became built-ins the default build folds
Dhrystone's string work), and runs each twice on the board.  It checks that
every program halts (test_rtos and test_sync idle instead, and are stopped
after 12 s), that the UART output matches `baselines/board-O2`, and that the
two runs agree.  Then `bench.sh` runs CoreMark and Embench-IoT at -O2 and -Os
(`BENCH=0` skips them); every CoreMark CRC and Embench verification must
pass.  `perf.py` turns the captures into numbers (`perf.tsv` in the output)
and compares them with `baselines/perf.tsv`.

**zephyr** — `zephyr/suite.sh` builds the Zephyr apps pristine (hello,
synchronization with debug info, irq_soak, irq_dev, irq_dev_spurious,
tick_cost, llext_demo, mandel, gui_demo, gui_lvgl, doom, ssh_shell), runs each on the emulator for 200M instructions
and on the board: the GUI apps with a VNC grab (`<app>.png`), ssh_shell with
an SSH session (`kernel version`, `kernel uptime`).  The expected lines are
in `zephyr/expect-emu.txt` and `zephyr/expect-board.txt`; the mandel, doom,
irq_soak, tick_cost, irq_dev (blit interrupts in phase C2) and gui_lvgl figures
go through `perf.py` like the board's.  `irq_dev` takes real device interrupts
on the board (VGA vsync connected with `IRQ_CONNECT`, the blitter with
`irq_connect_dynamic`, counted against the VGA frame counter and the number of
blits, under load, plus the ISR stack's high-water mark); `irq_dev_spurious`
is the same app with an enabled source nobody connected, which must stop with
"spurious interrupt"; `tick_cost` measures what a timer tick costs the
interrupted thread (pinned to 6xx cycles).  The emulator models only the
timer, so these three run there only as far as their first line.
`ZEPHYR_APPS` picks a subset, and `ZEPHYR_CMAKE_ARGS` adds `-D` options to
every build (`-DCONFIG_SIZE_OPTIMIZATIONS_AGGRESSIVE=y` builds at -Oz,
`-DCONFIG_LTO=y` with LTO; the expectations are the same).  The build step
also runs two builds that must fail (`build-neg`; `ZEPHYR_NEG_CHECKS=0`
skips them, a few seconds): irq_dev with `CONFIG_IRQ_DEV_BAD_CONNECT=y`
(`IRQ_CONNECT` of the tick's IRQ 0) must stop at the port's static assertion, and `zephyr/build_assert_probe/` (a `BUILD_ASSERT(0)`)
must stop at the static assertion, which shows the port's C11 keeps Zephyr's
build-time checks live.

**LLEXT extensions on the SD card** (not a validate.sh mode: it rewrites
files on the card) — `zephyr/llext_sd.sh <outdir> [build] [backup] [upload]
[run]` rebuilds the extensions the ssh_shell app loads from the card
(`make ext-demos` in a staged copy, and ssh_shell's `apibackend.llext` and
`ctrl.llext`), loads ssh_shell on the board, downloads every `.llext` on the
card to `<outdir>/backup/`, uploads the new ones to the card's `/llext/`
(refusing to overwrite a file it has not backed up), then `run`s each program over SSH and compares
its output with the program's bare-metal baseline (`llext` for a program
whose extension build differs, such as test_atomic, else `board-O2`, else
`emu-O1`), and `svc load`s each backend and queries its HTTP route.  The
kernel refuses an extension built for another C ABI version (the low byte of
`e_flags`): `run` prints "built for C ABI 0, this kernel is ABI 3 (e_flags
0x0): rebuild it" instead of loading it.

**csmith N [FIRST]** — `csmith_run.sh`: each program's checksum from host gcc
-O0 against KlaussCPU clang at -O0/-O1/-O2/-Os/-Oz (-Oz runs the
MachineOutliner) on the emulator; `csmith_run.sh <first> <count> <dir>
[level...]` takes other levels, and a level can carry more flags joined by
`+` (`-Os+-moutline`).  Programs
with undefined behaviour that the host can see are discarded first: the host
build under `-fsanitize=undefined,address,float-cast-overflow` must run clean
and print the same checksum (status `host-ub`).  Packed structs are off.
Results in `csmith/results.tsv` (`seed opt status host target
instructions`), failing seeds' sources, outputs and ELFs in `csmith/fail/`.
A run must end in HALT: a trap or other abnormal stop is `stop-<reason>`
(a failure) even after a correct checksum.  When one level runs past the
2G-instruction cap while another level of the same seed halts with the
right checksum, that level is run again with `EMU_RETRY_MAX` (2e10, about
two minutes): it must then halt with the right checksum (`ok-long`).  A
slow -O0 build of a loop the optimiser removed is the usual reason (seed
120376 with `--float`: 103K instructions at -O1, 10.4G at -O0); a
miscompiled infinite loop is the one to catch.  A level still running then
is `HANG` (a failure), unless the program is heavy on the host as well: when
its gcc -O0 build executes at least `EMU_RETRY_MAX / EMU_LONG_RATIO` (100,
so 2e8) instructions (`perf stat`; without perf, its CPU time at 3e9 per
second), KlaussCPU code up to 100 times as long could still be running, and
the level is `long` (not a failure, not checked to the end; the host count
is the last line of its `emu<opt>.long.out`).  A `long` level can be
checked to the end by running its seed again with a larger `EMU_RETRY_MAX`
(it is then `ok-long` or `HANG`); the cloud campaign's four heavy -O0 seeds
took 3.85e10 to 2.0e11 instructions.  Seed 700263 at -O0 is one: an
int32 loop that runs 2.39e8 times until it overflows, 1.19e10 host
instructions and 6.6e11 on KlaussCPU (an hour on the emulator), where -O1
and up take 275K.  Csmith programs typically run about 1e6 host
instructions, so a hang in one stays a `HANG`.  When every
level hits the cap, the program is just long (`instr-cap`, not a failure).
`CSMITH_OPTS=--float` for the FP runs.  Csmith's `--float` programs often
pass a `float *` where an `int32_t *` is expected (59 of 150 seeds from
121300; no integer seed tried does): reading a float through an int lvalue
is aliasing UB the sanitizers cannot see, and TBAA then changes the result
(seed 121439: a different checksum at -O1 and above, the same one on host
clang -O1 for x86, the right one with `-fno-strict-aliasing`).  A seed
whose source converts between incompatible pointer types (gcc's
`[-Wincompatible-pointer-types]` diagnostic) is therefore built with
`-fno-strict-aliasing` (listed in `csmith/no-strict-aliasing.txt`, counted
in the summary); every other seed keeps TBAA.  In practice that screens
nearly every `--float` program (254 of the 300 tested from 153000), since
they pass a `float *` to `transparent_crc_bytes(char *)`.  That call alone is
no aliasing UB, but the screen deliberately keeps counting it: leaving it out
(TBAA for 126 more of those seeds) made seed 153272 `--float` a false `HANG`
at -O1 and up, where host clang -O1 and gcc -O2 for x86 also go wrong unless
built with `-fno-strict-aliasing`.  Its UB is punning through pointers to
the members of a union (cvise): it stores the `uint32_t` member through an
`int32_t *`, the `int64_t` member through an `int64_t *`, and reads the
first back, which only an access through the union itself would make
defined, and which gcc does not diagnose.  Integer programs keep TBAA (no
seed tried has an incompatible pointer type), so the same union punning
could in principle give an integer seed a false failure too; none has yet.
The screen reads gcc's diagnostics, not its exit status: gcc 14 and later
make the diagnostic an error, while gcc 13 keeps it a warning that `-w`
silences even under `-Werror=`, so the old exit-status check screened
nothing on gcc 13 (found by the cloud Csmith campaign of 2026-10-28; the
self-test also runs the screen through a gcc that only warns).
`CSMITH_TARGET_CFLAGS` adds flags to every KlaussCPU build of the run,
after the level's (`-fno-inline`, say), and a later `--packed-struct` in
`CSMITH_OPTS` turns packed structs back on.  The flags also come after the
screen's `-fno-strict-aliasing`, so `CSMITH_TARGET_CFLAGS=-fstrict-aliasing`
turns TBAA back on for the screened seeds (to see whether the screen still
matters: seed 121439 `--float` then gives a `MISMATCH` at -O1 and up); the
seeds are still listed in `no-strict-aliasing.txt`.  A packed-struct run
wants `CSMITH_TARGET_CFLAGS="-fsanitize=alignment -fsanitize-trap=alignment"`:
a misaligned access through a pointer into a `#pragma pack(1)` struct is
undefined, the host (whose own layout may happen to be aligned) cannot see
it, and the sanitizer turns it into a `stop-Trap`, which the harness counts
as a failure; each such trap must be checked in the emulator trace (the
cloud campaign's 7 packed-struct seeds that trapped were all of this kind).
The C library (`picolibc-install`) must be built with the current toolchain
(`build-picolibc.sh`): lld refuses to mix ABI versions (the low byte of
`e_flags`), so a stale one fails the link.

**csmith-board N [FIRST]** — `csmith_board.sh`: one ELF per seed and level
(-O1 -O2), run on the emulator and on the board, so the RTL is compared with
the emulator on random code.  Each result is `all-equal`; `BOARD-EMU`
(board != emulator: an RTL or emulator bug; the ELF, source and both
outputs are kept in `csmith-board/board-emu/`); `EMU-HOST` (board = host !=
emulator: an emulator bug, kept there too); or `COMPILER` (emulator = board
!= host: a compiler bug, in `csmith-board/compiler/`).  Seeds whose emulator
run exceeds `EMU_MAX_INSTRUCTIONS` (300M) are not run on the board
(`skip-long`), nor are programs with more than `MAX_TEXT` bytes of .text
(`skip-big`, only when the emulator's checksum is right; a big program with
a wrong one is `COMPILER`).  A `skip-long` level of a seed whose other level was
`all-equal` gets the same `EMU_RETRY_MAX` re-run on the emulator as above
(`skip-long-ok`, `skip-long-long` as `long` above, or `HANG`).  The board
run must print `CPU halted` too.
Csmith's default programs take about 150K instructions on average and a few
million at most (2.5M in 858 runs), and load in under a second.

**abi [N] [FIRST]** — `abi-test/run_abi_test.sh` (generated caller/callee
pairs in separate translation units, every mix of -O0/-O1/-O2/-Os/-Oz
(`OPTS`, with the same `+` syntax), against host gcc).

**lldb / lldb-board** — `lldb_e2e.sh <outdir> emu|board`: lldb (from
`KLAUSSCPU_LLVM_BIN`) against `klausscc --gdbserver`, each session scripted
with `lldb -b -s` (`lldb/*.lldb`, with the source lines substituted) and its
output checked line by line.  `lldb/e2e.lldb` runs `dbgtest`
(`baremetal/programs/dbgtest.c`) built with -g at -O0, -O1 and -O2: line and
function breakpoints, step-in / finish (with return values) / next,
backtraces through a frameless leaf, a shrink-wrapped early exit and a tail
call (an artificial frame from -O1 on), frame variables and r4-r7 of outer
frames whose values live in callee-saved registers (restored from the
CFI), expressions, the exit status.  `lldb/zephyr.lldb` (the synchronization
sample with debug info and thread names, `zephyr/build.sh
dbg_synchronization`) and `lldb/freertos.lldb` (`freertos/demo` with -g,
built in a staged copy of `freertos/`) load the RTOS OS plugin
(`debug/klausscpu_rtos.py`): a backtrace from the timer interrupt's C
handler through the assembly handler (a trap handler frame) into the
interrupted code, which must be shown at its PC's own line; the thread list,
every thread named with its state and with its own stack; expressions over
kernel objects.  `lldb-board` needs the board's `DEBUG_EN=1` bitstream and a
klausscc built with `--features board` (`KLAUSSCC`); each session holds
`BOARD_LOCK`.  `E2E_OPTS`, `E2E_PROGS` (dbgtest zephyr freertos) and
`E2E_PORT` narrow or move it.  `full` runs the emulator half.

**g-invariance [N] [FIRST]** — `g_invariance.sh`: debug info must not
change code.  N Csmith programs (default 100, from `CSMITH_SEED`) are
compiled at -Oz and at -Os -moutline with -g and with -g0, and each pair's
`.text` must be identical (`g_invariance.sh <first> <count> <dir>
[level...]` takes other levels).  The MachineOutliner is the reason: -g's
debug instructions used to change which of two equally good candidates it
outlined, in a third of these programs, while a lit test showed one case
where they did not.  Nothing is run, so it takes seconds.

**cfi [N] [FIRST]** — `cfi_run.sh` and `cfi_check.py`: the unwind info
(`.debug_frame`) must be right at every instruction that runs.
`cfi_check.py <elf>` runs the program on the emulator with `--trace` and
replays the trace against a shadow call stack: a call records the caller's
SP (the CFA), the return address, and the caller's R15 and R4-R7; before
every instruction in a function with an FDE, the row covering its PC
(`llvm-dwarfdump --debug-frame`) is evaluated on the registers and on a
shadow copy of memory built from the trace's stores, and must give back
all of them (a register without a rule must still hold the caller's value;
a save slot below SP is an error too, since an interrupt may overwrite it).
A tail call keeps the frame it replaces; a frame ends when SP reaches its
CFA (a return or longjmp); interrupt handlers (entered at an `INT_VECn`
address) are not checked, the calls they make are; a `SETSP` of anything
but R15 (a context switch) suspends checking until the next call.  It
prints each disagreement with its function, PC, register, and the
expected and recovered values.  The mode first checks the checker
(`cfi_run.sh selftest`: a hand-written function with right CFI passes,
with a LEAVERET epilogue and with `SETSP R15; POP R15`, and copies with a
callee-saved spill missing its rule, a wrong CFA offset, or a callee-saved
rule kept after `SETSP R15` left its slot below SP are flagged), then runs
N Csmith programs (default 100, from `CSMITH_SEED`; seeds with host-visible
UB discarded as for `csmith`) at -O2 -g, -O3 -g and -O3 -g
`-mllvm -klausscpu-enter-leave=false` (the `PUSH R15; GETSP R15; ADDSP`
prologue, otherwise used only for frames too big for ENTER, and the
`SETSP R15; POP R15` epilogue, otherwise never used), and the bare-metal
corpus at -O3 -g with
each program cut off at `CFI_MAX` instructions (default 20M; the idle and
long-running programs are checked that far).  `cfi_run.sh csmith <first>
<count> <dir> [level...]` and `cfi_run.sh corpus <dir> [level...]` take
other levels.  It flags the -O3 tail duplication of a shrink-wrapped
prologue that klausscpu-llvm now prevents (`cfi-prologue-no-taildup.ll`)
in the review's reproducer and in 199 of 200 generated programs built
around that shape (a select diamond in front of a prologue block of at most
four instructions); the corpus and 300 Csmith seeds never contained it.
Without ENTER/LEAVE it also flagged all 158 programs of a second such
generator, at the `POP R15` of each epilogue, until `SETSP R15` (which
leaves the callee-saved slots below SP) dropped their rules itself.  A run counts as `check-fail`, and fails the mode,
when the checker could not check it: it crashed or was killed, the
emulator stopped other than by halting or reaching its cap, or not one PC
was checked.  About 3 minutes for the corpus, 45 seconds per 100 seeds.

**oracle [BASE]** — `oracle.sh` snapshots the toolchain's output bytes: the
corpus objects and ELFs at -O1/-O2/-Os/-Oz and -Oz -mno-outline with their
disassembly, llvm-mc on the
ISA coverage inputs (`oracle-inputs/`, generated by the ISA coverage tool)
and on the MC tests with short forms on and off, disassembly of the
Disassembler tests, and llc -O0/-O1/-O2 of every CodeGen test.
`oracle_diff.sh A B` lists every file that differs.  Use it to show that a
refactor changes no output.

**selftest [EMU_RUN [BOARD_RUN]]** — `selftest.sh`, fault injection for
the harness itself: it tampers with copies of a -O1 emulator run (and of a
board run when one is given) and checks that `compare.sh` catches a program
that hangs part-way, traps after its last line, is killed, starts halting,
changes an early line, or goes missing, a `PASS` line that turns into
`FAIL`, a capped program (test_rtos, test_sync) whose late verdict turns
`FAIL`, that stops before its verdicts or that prints a new `FAIL` (and
that a capped program that gets less far, interleaves differently or
reaches a new `PASS` still passes), and a board program that stops halting;
then that Csmith flags a trap after a good checksum and a level that only
halts with the larger cap (`ok-long`) or not at all (`HANG`), and that the
aliasing screen takes seed 121439 `--float` (a float read through an
`int32_t *`) and leaves integer seed 120000 with TBAA; that
csmith-board flags a wrong emulator checksum in a program too big for the
board (`COMPILER`, not `skip-big`); and that `perf.py` fails a metric that
is no longer measured.  Run it after changing any script here.

**baseline DIR...** — after an intended change of output or performance,
rewrite the baselines from the output directories of quick, board and/or
zephyr runs: `baselines/emu-O1`, `emu-O2`, `board-O2` (filtered UART text and
`stats.tsv`) and the values in `baselines/perf.tsv` (direction and tolerance
of each existing metric are kept).  Commit the result with the change.

## Baselines

`baselines/emu-O1/`, `baselines/emu-O2/`: the whole filtered UART output of
every bare-metal program (also of those the cap stops, for their verdicts),
`stats.tsv` (emulator instructions, `nohalt` for a
program that ran into the cap, `.text` bytes) and `stop.tsv` (how each run
ended).  `baselines/board-O2/`: the UART output and `stop.tsv` of the board
suite (`Halt`, or `none` for test_rtos and test_sync, which idle until the
timeout).  `baselines/llext/`: the expected output of an SD-card extension
whose build differs from the bare-metal program's (`zephyr/llext_sd.sh`;
test_atomic leaves out the tests that take over INT_MASK and the timer).
`baselines/perf.tsv`:
one board metric per line — key, value, the better direction (`lower`,
`higher`, or `info`: reported, never judged) and the tolerance in percent.
`validate.sh board` and `zephyr` flag a metric that got worse by more than its
tolerance as a REGRESSION (and fail).  A judged metric that the run did not
produce while it measured others of its group (the first two parts of the
key: `board.O2`, `bench.O2`, `zephyr.mandel`) is MISSING and fails too, so
a Dhrystone or perf_baseline line that stops being printed, or changes
format, does not pass silently; a group that was not run at all (`BENCH=0`,
a `ZEPHYR_APPS` subset) is only listed as not measured.  The board's cycle counts repeat to
within a few cycles (kernels that miss the cache vary a little with DDR
refresh), so the bare-metal tolerances are tight (0.2-0.5%); the Zephyr
figures are wall-clock rates and are looser (1-10%).  The file's comments
name the toolchain each figure came from.

### Expected FAIL lines

The baselines are what the programs print today, not a list of what works,
and some of it is a known failure that no compiler change should alter; a
change in any of it is a regression like any other.

- Emulator (no model of these peripherals): `test_sd`, `fs_demo`, `loader`
  and the FatFs part of `test_big` (no SD card: `f_mount` fails with 3);
  `blit_selftest` and `blit_capture` (no blitter); `crypto_test` (no
  AES engine: the result reads 0); `crypto_selftest` (`FAIL  TRNG never
  became ready`: the TRNG's STATUS reads 0, and the test stops there); `test_eth` (`[FAIL] scratch`: the
  Ethernet controller's scratch register reads 0, and the test stops
  there).
  `test_cache` (`Geometry check: FAIL`) is no longer an emulator-only
  failure: klausscc 8463af5 models the cache-info registers (2 ways x 1024
  sets x 32 B = 64 KB, as the board reports), and the failure is now the
  test's stale expectation of 2048 sets, as on the board.
- Board: `test_cache` `Geometry check: FAIL` (the test expects 2048 sets,
  the cache reports 2 ways x 1024 sets, 64 KB: a stale expectation in the
  test); `test_big` `FAIL read hello.txt` (the SD card in the board has no
  `hello.txt`; the other FatFs checks pass).

## Scripts

| Script | |
|---|---|
| `validate.sh` | the driver |
| `common.sh` | tool lookup, `board`/`emu` helpers, `uart_filter`, the staged build tree |
| `emu_suite.sh <out> [OPT]` | build and run the corpus on the emulator |
| `compare.sh <base> <new>` | UART, instruction-count and size comparison of two runs, or of a run and a baseline dir (needs no toolchain) |
| `board_suite.sh <out> [OPT]` | build and run the board programs (`BOARD_RUNS`, `BOARD_PROGS`) |
| `bench.sh <out> [OPT...]` | CoreMark + Embench-IoT on the board (`baremetal/benchmarks/run-benchmarks.sh`) |
| `perf.py` | extract board figures; compare with or merge into a baseline |
| `csmith_run.sh`, `csmith_board.sh`, `csmith_lib.sh` | Csmith on the emulator / on the board and the emulator |
| `g_invariance.sh` | -g vs -g0 `.text` of Csmith programs |
| `oracle.sh`, `oracle_diff.sh` | output-byte snapshot and diff |
| `selftest.sh <out> <emu-O1 run> [<board-O2 run>]` | fault injection for compare.sh, perf.py and the Csmith scripts |
| `linux.sh <out> [mode] [emu\|board]` | build the Linux port and run it on the emulator or the board (modes in its header) |
| `board-check.sh [--boot] [--quick] [out]` | the running board's Linux checked in one go after a bitstream, kernel or image change: kernel log, ping, httpd, SSH on 22 and 2222 with the keystore host key, scp round trip, `buildroot-test`, Python modules and ctypes, the dynlink and libffi board suites (`--quick` skips those two); `--boot` reloads the kernel over the UART first. Holds both board locks for the whole run; `BOARD_SSH`/`BOARD_SCP` for the login (default key-based) |
| `zephyr/suite.sh` | Zephyr build, emulator and board runs; `zephyr/build.sh <app> <dir>` builds one app; `zephyr/sshrun.sh` drives an SSH session; `zephyr/vncgrab.py` grabs a VNC frame |
| `zephyr/llext_sd.sh <out> [steps]` | rebuild, back up, upload and run the SD card's LLEXT extensions; `zephyr/llext_sd.py` lists, downloads and uploads card files over HTTP and drives `run`/`svc` over SSH |

The perf_haz program (the per-kernel hazard breakdown: data, load-use,
flags, SP, mul/div, branch flush, I-fetch miss and memory-wait stall cycles)
runs in both the emulator corpus and the board suite; its `HAZ` lines land in
`perf.tsv` as `info` metrics.

## Reducing a failure

A Csmith failure keeps `t.c` and the outputs.  `cvise` is installed; an
interestingness test builds the program at the failing level, runs it with
`klausscc --emulate` (or on the board, under the lock) and checks that the
checksum still differs while host gcc's UBSan/ASan build still runs clean.
