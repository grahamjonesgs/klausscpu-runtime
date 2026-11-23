/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
/*
 * ptrace debugging on KlaussCPU: hardware single step and the two user
 * data watchpoints (klaussCPU MMU_PLAN.md §13; arch/klausscpu/kernel/
 * ptrace.c).  <asm/ptrace.h> includes this header.
 *
 * Single step (CPU_FEATURES[28]).  PTRACE_SINGLESTEP runs one user
 * instruction, then the tracee stops with SIGTRAP, si_code TRAP_TRACE and
 * si_addr = the address of the instruction that ran; its PC is the next
 * instruction (a branch, CALL or RET's target as taken).  Without the
 * feature PTRACE_SINGLESTEP fails with EIO.
 *   - A stepped SYSCALL: the stop comes after the system call returns,
 *     with PC = the instruction after the SYSCALL (or wherever execve or
 *     rt_sigreturn put it) and si_addr = the SYSCALL's address.
 *   - A signal delivered while stepping (PTRACE_SINGLESTEP with a signal,
 *     or one that arrives): the tracee stops with SIGTRAP at the handler's
 *     first instruction before running it (as on x86 and arm64); the next
 *     PTRACE_SINGLESTEP runs that instruction, PTRACE_CONT runs the handler.
 *   - A stepped instruction that faults (a page fault, a misaligned access
 *     the kernel emulates) still counts as one instruction.
 *   - LR ... SC: every exception clears the reservation, so a stepped SC
 *     always fails and an LR/SC loop stepped one instruction at a time never
 *     finishes.  Step over the whole sequence (a breakpoint after the loop),
 *     as on RISC-V; a watchpoint hit inside the loop livelocks it the same
 *     way.
 *   - fork/clone children never start stepping.
 *
 * Watchpoints (CPU_FEATURES[29]): the regset NT_KLAUSSCPU_HW_WATCH, read
 * and written with PTRACE_GETREGSET / PTRACE_SETREGSET as one
 * struct klausscpu_hw_watch.  A slot watches the bytes of one aligned
 * doubleword that its byte mask selects, for loads (R), stores (W) or both.
 * A hit is reported after the access completes: SIGTRAP, si_code
 * TRAP_HWBKPT, si_addr = the access's effective address, PC = the next
 * instruction, and `hit` in the regset says which slot(s) matched.  Only
 * the tracee's own user-mode accesses hit: the kernel's (read() into a
 * watched buffer, copy_to_user) never do, nor does a misaligned access the
 * kernel emulates.  Per thread; not inherited by fork or clone, cleared by
 * execve and by PTRACE_DETACH.
 */
#ifndef _UAPI_ASM_KLAUSSCPU_DEBUG_H
#define _UAPI_ASM_KLAUSSCPU_DEBUG_H

#include <linux/types.h>

/* The regset's ELF note type (core dumps too); 0xb00-0xbff are KlaussCPU's. */
#define NT_KLAUSSCPU_HW_WATCH		0xb00

#define KLAUSSCPU_HW_WATCH_SLOTS	2

/* klausscpu_hw_watch.wp[].ctrl, the hardware's WPn_CTRL. */
#define KLAUSSCPU_WATCH_BYTES		0x0ff	/* bit i: the byte at addr + i */
#define KLAUSSCPU_WATCH_R		0x100	/* loads hit */
#define KLAUSSCPU_WATCH_W		0x200	/* stores hit */
#define KLAUSSCPU_WATCH_U		0x400	/* user accesses only: always set */

/* klausscpu_hw_watch.hit: the thread's last watchpoint hit. */
#define KLAUSSCPU_WATCH_HIT_WP0		0x1	/* slot 0 matched */
#define KLAUSSCPU_WATCH_HIT_WP1		0x2	/* slot 1 matched (both may) */
#define KLAUSSCPU_WATCH_HIT_WRITE	0x4	/* the access was a store */
#define KLAUSSCPU_WATCH_HIT_STEP	0x8	/* it was also the single-stepped
						   instruction: the step is done */

/*
 * PTRACE_SETREGSET:
 *   - info and hit are read-only and ignored on write;
 *   - a slot is enabled when R or W is set; then its addr must be 8-byte
 *     aligned and the doubleword in user space (below 0x80000000), and its
 *     byte mask nonzero;
 *   - ctrl bits other than [10:0] are refused (EINVAL); U is forced on;
 *   - a disabled slot is stored as written (with U unless all zero);
 *   - without the feature, enabling a slot fails with ENODEV.
 * The whole write is checked before anything changes.
 */
struct klausscpu_hw_watch {
	__u32 info;	/* read-only: [7:0] the number of slots (2; 0 = no
			   watchpoints on this CPU), [31:8] 0 */
	__u32 hit;	/* read-only: KLAUSSCPU_WATCH_HIT_* of the last hit,
			   0 before the first; replaced by each hit and cleared
			   by execve.  Only meaningful at a TRAP_HWBKPT stop. */
	struct {
		__u64 addr;	/* the doubleword's address, [2:0] = 0 */
		__u32 ctrl;	/* KLAUSSCPU_WATCH_* */
		__u32 pad;	/* reads 0, ignored on write */
	} wp[KLAUSSCPU_HW_WATCH_SLOTS];
};

#endif
