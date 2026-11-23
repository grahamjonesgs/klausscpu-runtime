// SPDX-License-Identifier: GPL-2.0
/*
 * ptrace-step: hardware single step and watchpoints under ptrace
 * (arch/klausscpu/kernel/ptrace.c, klaussCPU MMU_PLAN.md §13; the uapi is
 * <asm/klausscpu-debug.h>).  Prints "PASS name" or "FAIL name: why" per
 * check and ends with "ptrace-step: PASS" or "ptrace-step: FAIL (n)".
 *
 * Without the CPU feature (an older bitstream, klausscc --no-ustep) it
 * prints "ptrace-step: single step not supported" and/or "ptrace-step:
 * watchpoints not supported", skips those cases and still passes.
 *
 * The tracee is a forked child that stops itself (kill SIGSTOP) in a loop.
 * At each stop the tracer saves its registers, points its PC at one of the
 * assembly blocks below with the inputs in registers, steps or continues
 * it to the block's closing TRAP, and puts the saved registers back.
 */
#include <errno.h>
#include <signal.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <elf.h>
#include <sys/ptrace.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>
#include <asm/ptrace.h>
#include <asm/klausscpu-debug.h>

#define STR(x)	#x
#define XSTR(x)	STR(x)

/*
 * The blocks.  Each ends in TRAP (SIGTRAP, TRAP_BRKPT, PC = the TRAP).
 * Labels are global so that C can name every instruction; branches go to
 * local twins (.L), as a fused branch can't reach a global symbol.
 */
asm(
	"	.text\n"
	"	.p2align 2\n"
	/* Stepping: r0 = the free-run loop count.  r1 ends at 3 + 5 + 10. */
	"	.globl ps_step0, ps_step1, ps_step2, ps_step3, ps_step4, ps_step5\n"
	"	.globl ps_step6, ps_loop, ps_step_end, ps_sub, ps_sub1\n"
	"ps_step0:	setr r1, 0\n"
	"ps_step1:	addi r1, r1, 1\n"
	"ps_step2:	addi r1, r1, 2\n"
	"ps_step3:	fbri r1, 3, 0, .Lps_step5\n"	/* EQ: taken */
	"ps_step4:	addi r1, r1, 100\n"
	"ps_step5:\n.Lps_step5:	callrel ps_sub\n"
	"ps_step6:	addi r1, r1, 10\n"
	"ps_loop:\n.Lps_loop:	addi r0, r0, -1\n"
	"	fbri r0, 0, 8, .Lps_loop\n"		/* NE */
	"ps_step_end:	trap\n"
	"ps_sub:	addi r1, r1, 5\n"
	"ps_sub1:	ret\n"
	/* A stepped SYSCALL (getpid). */
	"	.globl ps_sys0, ps_sys1, ps_sys2, ps_sys3\n"
	"ps_sys0:	setr r12, " XSTR(SYS_getpid) "\n"
	"ps_sys1:	syscall\n"
	"ps_sys2:	nop\n"
	"ps_sys3:	trap\n"
	/* A signal arrives here; ps_handler is SIGUSR1's handler. */
	"	.globl ps_sig0, ps_sig1, ps_handler, ps_handler1, ps_handler2\n"
	"ps_sig0:	nop\n"
	"ps_sig1:	trap\n"
	"	.type ps_handler, @function\n"
	"ps_handler:	setr r1, 77\n"
	"ps_handler1:	nop\n"
	"ps_handler2:	ret\n"
	/*
	 * fork() by clone(SIGCHLD, 0, 0, 0, 0) (r12, r0-r4 set): the child
	 * loops, then exit_group(42); the parent wait4(-1, r5, 0, 0)s for it.
	 */
	"	.globl ps_fork0, ps_fork1, ps_fork_parent, ps_fork_end\n"
	"ps_fork0:	syscall\n"
	"ps_fork1:	fbri r12, 0, 8, .Lps_fork_parent\n"
	"	setr r3, 200\n"
	"1:	addi r3, r3, -1\n"
	"	fbri r3, 0, 8, 1b\n"
	"	setr r0, 42\n"
	"	setr r12, " XSTR(SYS_exit_group) "\n"
	"	syscall\n"
	"ps_fork_parent:\n.Lps_fork_parent:	setr r0, -1\n"
	"	copy r1, r5\n"
	"	setr r2, 0\n"
	"	setr r3, 0\n"
	"	setr r12, " XSTR(SYS_wait4) "\n"
	"	syscall\n"
	"ps_fork_end:	trap\n"
	/* Watched accesses: r0 = &wvar, r1 = the value. */
	"	.globl ps_w0, ps_w1, ps_w2, ps_w3, ps_w4\n"
	"ps_w0:	stidx64 r1, r0, 8\n"	/* the next doubleword: no hit */
	"ps_w1:	stidx64 r1, r0, 0\n"	/* store */
	"ps_w2:	ldidx64 r2, r0, 0\n"	/* load */
	"ps_w3:	stidx8 r1, r0, 4\n"	/* byte 4 */
	"ps_w4:	trap\n"
	/* The kernel writes the watched doubleword: read(r0, r1, r2). */
	"	.globl ps_k0, ps_k1\n"
	"ps_k0:	syscall\n"
	"ps_k1:	trap\n"
	/* A misaligned 64-bit load (r0 = &wvar + 1), which the kernel emulates. */
	"	.globl ps_m0, ps_m1\n"
	"ps_m0:	ldidx64 r2, r0, 0\n"
	"ps_m1:	trap\n");

extern char ps_step0[], ps_step1[], ps_step2[], ps_step3[], ps_step4[], ps_step5[];
extern char ps_step6[], ps_loop[], ps_step_end[], ps_sub[], ps_sub1[];
extern char ps_sys0[], ps_sys1[], ps_sys2[], ps_sys3[];
extern char ps_sig0[], ps_sig1[], ps_handler1[], ps_handler2[];
extern void ps_handler(int);
extern char ps_fork0[], ps_fork1[], ps_fork_parent[], ps_fork_end[];
extern char ps_w0[], ps_w1[], ps_w2[], ps_w3[], ps_w4[];
extern char ps_k0[], ps_k1[];
extern char ps_m0[], ps_m1[];

#define A(p)	((unsigned long)(p))

/* In the tracee: the watched doublewords and wait4's status. */
static volatile uint64_t wvar[2] __attribute__((aligned(8)));
static volatile int gstatus;

static int fails;
static pid_t child;
static struct user_pt_regs saved;	/* at the tracee's SIGSTOP */

static void pass(const char *n) { printf("PASS %s\n", n); }

static void fail(const char *n, const char *fmt, ...)
	__attribute__((format(printf, 2, 3)));
static void fail(const char *n, const char *fmt, ...)
{
	va_list ap;

	printf("FAIL %s: ", n);
	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
	printf("\n");
	fails++;
}

static int getregs(struct user_pt_regs *r)
{
	struct iovec io = { r, sizeof(*r) };

	return ptrace(PTRACE_GETREGSET, child, (void *)NT_PRSTATUS, &io) ? -errno : 0;
}

static int setregs(const struct user_pt_regs *r)
{
	struct iovec io = { (void *)r, sizeof(*r) };

	return ptrace(PTRACE_SETREGSET, child, (void *)NT_PRSTATUS, &io) ? -errno : 0;
}

static int getwatch(struct klausscpu_hw_watch *w)
{
	struct iovec io = { w, sizeof(*w) };

	memset(w, 0, sizeof(*w));
	return ptrace(PTRACE_GETREGSET, child, (void *)NT_KLAUSSCPU_HW_WATCH, &io) ? -errno : 0;
}

static int setwatch(const struct klausscpu_hw_watch *w)
{
	struct iovec io = { (void *)w, sizeof(*w) };

	return ptrace(PTRACE_SETREGSET, child, (void *)NT_KLAUSSCPU_HW_WATCH, &io) ? -errno : 0;
}

/* One stop of the tracee. */
struct stop {
	int sig;		/* WSTOPSIG, or -1: it exited or died */
	int code;		/* PTRACE_GETSIGINFO si_code */
	unsigned long addr;	/* si_addr */
	struct user_pt_regs r;
};

/*
 * Resume with @req (PTRACE_CONT / PTRACE_SINGLESTEP) and @sig, and wait for
 * the next stop.  SIGCHLD stops (the fork case's grandchild) are passed
 * over with the same request.
 */
static int resume(int req, int sig, struct stop *s)
{
	int st;
	siginfo_t si;

	memset(s, 0, sizeof(*s));
	for (;;) {
		if (ptrace(req, child, 0, (void *)(long)sig) < 0)
			return -errno;
		if (waitpid(child, &st, __WALL) != child)
			return -errno;
		if (!WIFSTOPPED(st)) {
			s->sig = -1;
			return 0;
		}
		if (WSTOPSIG(st) != SIGCHLD)
			break;
		sig = 0;
	}
	s->sig = WSTOPSIG(st);
	if (ptrace(PTRACE_GETSIGINFO, child, 0, &si) == 0) {
		s->code = si.si_code;
		s->addr = (unsigned long)si.si_addr;
	}
	return getregs(&s->r);
}

/*
 * Point the tracee (stopped at its SIGSTOP) at @pc with the saved registers
 * plus @r0..@r5 (and @r12).
 */
static int enter_block(unsigned long pc, unsigned long r0, unsigned long r1,
		       unsigned long r2, unsigned long r12)
{
	struct user_pt_regs r = saved;

	r.pc = pc;
	r.r[0] = r0;
	r.r[1] = r1;
	r.r[2] = r2;
	r.r[12] = r12;
	return setregs(&r);
}

/* After a block: back to the tracee's loop, to its next SIGSTOP. */
static int leave_block(void)
{
	struct stop s;
	int e = setregs(&saved);

	if (e)
		return e;
	e = resume(PTRACE_CONT, 0, &s);
	if (e)
		return e;
	if (s.sig != SIGSTOP)
		return -EPROTO;
	saved = s.r;
	return 0;
}

static const char *signame(int sig)
{
	return sig < 0 ? "exited" : strsignal(sig);
}

/* A stop must be SIGTRAP with this si_code, PC and (if nonzero) si_addr. */
static int check_stop(const char *n, const struct stop *s, int code,
		      unsigned long pc, unsigned long addr)
{
	if (s->sig != SIGTRAP) {
		fail(n, "stopped by %s, not SIGTRAP", signame(s->sig));
		return -1;
	}
	if (code && s->code != code) {
		fail(n, "si_code %d, want %d (pc %08lx)", s->code, code, (unsigned long)s->r.pc);
		return -1;
	}
	if (s->r.pc != pc) {
		fail(n, "pc %08lx, want %08lx", (unsigned long)s->r.pc, pc);
		return -1;
	}
	if (addr && s->addr != addr) {
		fail(n, "si_addr %08lx, want %08lx", s->addr, addr);
		return -1;
	}
	return 0;
}

/* Run the tracee freely to the block's TRAP at @pc. */
static int run_to_trap(const char *n, unsigned long pc, struct stop *s)
{
	int e = resume(PTRACE_CONT, 0, s);

	if (e) {
		fail(n, "PTRACE_CONT: %s", strerror(-e));
		return -1;
	}
	return check_stop(n, s, TRAP_BRKPT, pc, 0);
}

/* Single steps through ps_step0.., then PTRACE_CONT runs the loop freely. */
static void test_step(void)
{
	static const struct { char *from, *to; } want[] = {
		{ ps_step0, ps_step1 }, { ps_step1, ps_step2 }, { ps_step2, ps_step3 },
		{ ps_step3, ps_step5 },	/* taken branch */
		{ ps_step5, ps_sub },	/* CALL */
		{ ps_sub, ps_sub1 },
		{ ps_sub1, ps_step6 },	/* RET */
		{ ps_step6, ps_loop },
	};
	struct stop s;
	unsigned int i;
	int e;

	if (enter_block(A(ps_step0), 1000, 99, 0, 0)) {
		fail("step", "SETREGSET failed");
		return;
	}
	for (i = 0; i < sizeof(want) / sizeof(want[0]); i++) {
		e = resume(PTRACE_SINGLESTEP, 0, &s);
		if (e) {
			fail("step", "PTRACE_SINGLESTEP %u: %s", i, strerror(-e));
			return;
		}
		if (check_stop("step", &s, TRAP_TRACE, A(want[i].to), A(want[i].from)))
			return;
	}
	if (s.r.r[1] != 18 || s.r.r[0] != 1000) {
		fail("step", "r1 %lu (want 18), r0 %lu (want 1000)", s.r.r[1], s.r.r[0]);
		return;
	}
	pass("step");
	/* PTRACE_CONT after steps: 2000 instructions, then the TRAP, no STEP. */
	if (run_to_trap("cont-after-step", A(ps_step_end), &s))
		return;
	if (s.r.r[0] != 0 || s.r.r[1] != 18)
		fail("cont-after-step", "r0 %lu r1 %lu: the loop didn't run", s.r.r[0], s.r.r[1]);
	else
		pass("cont-after-step");
}

/* A step over SYSCALL stops after it returns, at the next instruction. */
static void test_syscall(void)
{
	struct stop s;
	int e;

	if (enter_block(A(ps_sys0), 0, 0, 0, 0)) {
		fail("step-syscall", "SETREGSET failed");
		return;
	}
	e = resume(PTRACE_SINGLESTEP, 0, &s);
	if (e || check_stop("step-syscall", &s, TRAP_TRACE, A(ps_sys1), A(ps_sys0)))
		return;
	e = resume(PTRACE_SINGLESTEP, 0, &s);
	if (e) {
		fail("step-syscall", "PTRACE_SINGLESTEP: %s", strerror(-e));
		return;
	}
	if (check_stop("step-syscall", &s, TRAP_TRACE, A(ps_sys2), A(ps_sys1)))
		return;
	if (s.r.r[12] != (unsigned long)child) {
		fail("step-syscall", "getpid returned %ld, want %d", (long)s.r.r[12], child);
		return;
	}
	e = resume(PTRACE_SINGLESTEP, 0, &s);
	if (e || check_stop("step-syscall", &s, TRAP_TRACE, A(ps_sys3), A(ps_sys2)))
		return;
	pass("step-syscall");
	if (run_to_trap("step-syscall", A(ps_sys3), &s))
		return;
}

/*
 * PTRACE_SINGLESTEP with SIGUSR1: the tracee stops at the handler's first
 * instruction before running it; the next step runs that one instruction;
 * PTRACE_CONT runs the handler, rt_sigreturn and the block's TRAP.
 */
static void test_signal(void)
{
	struct stop s;
	int e;

	if (enter_block(A(ps_sig0), 0, 5, 0, 0)) {
		fail("step-signal", "SETREGSET failed");
		return;
	}
	e = resume(PTRACE_SINGLESTEP, SIGUSR1, &s);
	if (e) {
		fail("step-signal", "PTRACE_SINGLESTEP: %s", strerror(-e));
		return;
	}
	if (check_stop("step-signal", &s, 0, A(ps_handler), 0))
		return;
	if (s.r.r[0] != SIGUSR1) {
		fail("step-signal", "the handler's r0 is %lu, not SIGUSR1", s.r.r[0]);
		return;
	}
	e = resume(PTRACE_SINGLESTEP, 0, &s);
	if (e || check_stop("step-signal", &s, TRAP_TRACE, A(ps_handler1), A(ps_handler)))
		return;
	if (s.r.r[1] != 77) {
		fail("step-signal", "r1 %lu after the handler's first instruction", s.r.r[1]);
		return;
	}
	if (run_to_trap("step-signal", A(ps_sig1), &s))
		return;
	if (s.r.r[1] != 5) {
		fail("step-signal", "r1 %lu after rt_sigreturn, want 5", s.r.r[1]);
		return;
	}
	pass("step-signal");
}

static int have_step;

/* The tracee's SIGUSR2 handler: forges the saved flags (all ones) for rt_sigreturn. */
#include <ucontext.h>
static void forge_flags(int sig, siginfo_t *si, void *uc)
{
	(void)sig;
	(void)si;
	((ucontext_t *)uc)->uc_mcontext.__flags = ~0UL;
}

static int getwatch_of(pid_t pid, struct klausscpu_hw_watch *w)
{
	struct iovec io = { w, sizeof(*w) };

	memset(w, 0, sizeof(*w));
	return ptrace(PTRACE_GETREGSET, pid, (void *)NT_KLAUSSCPU_HW_WATCH, &io) ? -errno : 0;
}

/*
 * A child forked by a stepped clone runs freely: with PTRACE_O_TRACEFORK the
 * grandchild is auto-attached, so an inherited SS would show as a SIGTRAP
 * stop.  It must reach exit 42 with no stop but its initial SIGSTOP, and
 * its watch regset must be empty.
 */
static void test_fork(void)
{
	const char *n = "fork-no-step";
	struct user_pt_regs r = saved;
	struct klausscpu_hw_watch w;
	siginfo_t si;
	pid_t gc = 0;
	int st, got_trace = 0, got_end = 0, gc_exit = 0, gc_seen = 0, iter = 0;
	pid_t p;
	long v;

	r.pc = A(ps_fork0);
	r.r[12] = SYS_clone;
	r.r[0] = SIGCHLD;
	r.r[1] = r.r[2] = r.r[3] = r.r[4] = 0;
	r.r[5] = A(&gstatus);
	if (setregs(&r)) {
		fail(n, "SETREGSET failed");
		return;
	}
	if (ptrace(PTRACE_SETOPTIONS, child, 0, (void *)(long)PTRACE_O_TRACEFORK)) {
		fail(n, "SETOPTIONS: %s", strerror(errno));
		return;
	}
	if (ptrace(PTRACE_SINGLESTEP, child, 0, 0) < 0) {
		fail(n, "PTRACE_SINGLESTEP: %s", strerror(errno));
		return;
	}
	while ((!got_end || !gc_exit) && ++iter < 100) {
		p = waitpid(-1, &st, __WALL);
		if (p < 0) {
			fail(n, "waitpid: %s", strerror(errno));
			return;
		}
		if (p == child) {
			int sig, req = got_trace ? PTRACE_CONT : PTRACE_SINGLESTEP;

			if (!WIFSTOPPED(st)) {
				fail(n, "the tracee died");
				return;
			}
			sig = WSTOPSIG(st);
			if ((st >> 16) == PTRACE_EVENT_FORK) {
				unsigned long msg = 0;

				ptrace(PTRACE_GETEVENTMSG, child, 0, &msg);
				gc = (pid_t)msg;
			} else if (sig == SIGTRAP) {
				memset(&si, 0, sizeof(si));
				ptrace(PTRACE_GETSIGINFO, child, 0, &si);
				getregs(&r);
				if (!got_trace) {
					if (si.si_code != TRAP_TRACE || r.pc != A(ps_fork1) ||
					    (unsigned long)si.si_addr != A(ps_fork0) ||
					    (long)r.r[12] <= 0) {
						fail(n, "the step: si_code %d pc %08lx r12 %ld", si.si_code,
						     (unsigned long)r.pc, (long)r.r[12]);
						return;
					}
					got_trace = 1;
					req = PTRACE_CONT;
				} else {
					if (si.si_code != TRAP_BRKPT || r.pc != A(ps_fork_end)) {
						fail(n, "the tracee: SIGTRAP code %d pc %08lx", si.si_code,
						     (unsigned long)r.pc);
						return;
					}
					got_end = 1;
					continue;
				}
			} else if (sig != SIGCHLD) {
				fail(n, "the tracee stopped by %s", signame(sig));
				return;
			}
			if (ptrace(req, child, 0, 0) < 0) {
				fail(n, "resume: %s", strerror(errno));
				return;
			}
			continue;
		}
		/* The grandchild (it may be seen before the fork event). */
		if (!gc)
			gc = p;
		if (p != gc) {
			fail(n, "unknown pid %d", p);
			return;
		}
		if (WIFEXITED(st)) {
			if (WEXITSTATUS(st) != 42) {
				fail(n, "the grandchild exit %d, want 42", WEXITSTATUS(st));
				return;
			}
			gc_exit = 1;
		} else if (WIFSIGNALED(st)) {
			fail(n, "the grandchild killed by %s", signame(WTERMSIG(st)));
			return;
		} else if (WIFSTOPPED(st)) {
			if (gc_seen || WSTOPSIG(st) != SIGSTOP) {
				fail(n, "the grandchild stopped by %s%s", signame(WSTOPSIG(st)),
				     WSTOPSIG(st) == SIGTRAP ? " (an inherited step?)" : "");
				ptrace(PTRACE_CONT, gc, 0, 0);
				return;
			}
			gc_seen = 1;
			if (getwatch_of(gc, &w) == 0 &&
			    (w.wp[0].ctrl | w.wp[1].ctrl | w.wp[0].addr | w.wp[1].addr | w.hit)) {
				fail(n, "the grandchild's watch regset is not empty");
				ptrace(PTRACE_CONT, gc, 0, 0);
				return;
			}
			if (ptrace(PTRACE_CONT, gc, 0, 0) < 0) {
				fail(n, "grandchild CONT: %s", strerror(errno));
				return;
			}
		}
	}
	if (!got_end || !gc_exit || !gc_seen) {
		fail(n, "incomplete: trace %d end %d exit %d seen %d", got_trace, got_end, gc_exit, gc_seen);
		return;
	}
	ptrace(PTRACE_SETOPTIONS, child, 0, 0);
	errno = 0;
	v = ptrace(PTRACE_PEEKDATA, child, (void *)A(&gstatus), 0);
	st = (int)v;
	if (errno)
		fail(n, "PEEKDATA: %s", strerror(errno));
	else if (!WIFEXITED(st) || WEXITSTATUS(st) != 42)
		fail(n, "wait4 status %#x, want exit 42", st);
	else
		pass(n);
}

/*
 * SETREGSET and POKEUSR write only the PC and flags of the frame: no SS.
 * (a) with every way to reach bit 45 tried, one PTRACE_SINGLESTEP gives
 * exactly one TRAP_TRACE and PTRACE_CONT then runs to the TRAP.
 */
static void test_setregs_no_ss(void)
{
	struct user_pt_regs r = saved;
	struct stop s;
	int e;

	r.pc = A(ps_sig0) | (1UL << 45);
	r.flags = ~0UL;
	if (setregs(&r)) {
		fail("setregs-no-ss", "SETREGSET failed");
		return;
	}
	if (ptrace(PTRACE_POKEUSER, child, (void *)offsetof(struct user_pt_regs, flags),
		   (void *)~0UL) ||
	    ptrace(PTRACE_POKEUSER, child, (void *)offsetof(struct user_pt_regs, pc),
		   (void *)(A(ps_sig0) | (1UL << 45)))) {
		fail("setregs-no-ss", "POKEUSER: %s", strerror(errno));
		return;
	}
	if (getregs(&r) == 0 && (r.flags != 0x7f || r.pc != A(ps_sig0))) {
		fail("setregs-no-ss", "flags %#lx pc %#lx read back, want 0x7f %#lx", r.flags,
		     (unsigned long)r.pc, A(ps_sig0));
		return;
	}
	if (have_step) {
		e = resume(PTRACE_SINGLESTEP, 0, &s);
		if (e) {
			fail("setregs-no-ss", "PTRACE_SINGLESTEP: %s", strerror(-e));
			return;
		}
		if (check_stop("setregs-no-ss", &s, TRAP_TRACE, A(ps_sig1), A(ps_sig0)))
			return;
		/* Then the TRAP itself, no TRAP_TRACE: check_stop wants TRAP_BRKPT. */
	}
	if (run_to_trap("setregs-no-ss", A(ps_sig1), &s))
		return;
	pass("setregs-no-ss");
}

/*
 * (b) rt_sigreturn with a forged sigcontext (flags all ones, from the
 * SIGUSR2 handler) sets no SS: under PTRACE_CONT the block's TRAP is the
 * next stop, not a TRAP_TRACE.
 */
static void test_sigreturn_no_ss(void)
{
	struct stop s;
	int e;

	if (enter_block(A(ps_sig0), 0, 0, 0, 0)) {
		fail("sigreturn-no-ss", "SETREGSET failed");
		return;
	}
	e = resume(PTRACE_CONT, SIGUSR2, &s);
	if (e) {
		fail("sigreturn-no-ss", "PTRACE_CONT: %s", strerror(-e));
		return;
	}
	if (check_stop("sigreturn-no-ss", &s, TRAP_BRKPT, A(ps_sig1), 0))
		return;
	if ((s.r.flags & ~0x7fUL) != 0) {
		fail("sigreturn-no-ss", "flags %#lx", s.r.flags);
		return;
	}
	pass("sigreturn-no-ss");
}

static void set_slot(struct klausscpu_hw_watch *w, int i, unsigned long addr, unsigned int ctrl)
{
	w->wp[i].addr = addr;
	w->wp[i].ctrl = ctrl;
}

/* PTRACE_SETREGSET of the watch regset: what it refuses and keeps. */
static void test_watch_regset(void)
{
	struct klausscpu_hw_watch w, r;
	int e;

	memset(&w, 0, sizeof(w));
	set_slot(&w, 0, A(&wvar[0]), 0xff | KLAUSSCPU_WATCH_W | 0x800);
	e = setwatch(&w);
	memset(&w, 0, sizeof(w));
	set_slot(&w, 1, 0x80000000UL, 0xff | KLAUSSCPU_WATCH_R);
	if (e != -EINVAL || (e = setwatch(&w)) != -EINVAL) {
		fail("watch-regset", "unknown ctrl bit or kernel address: %s", strerror(-e));
		return;
	}
	set_slot(&w, 1, A(&wvar[0]) + 4, 0xff | KLAUSSCPU_WATCH_R);
	if ((e = setwatch(&w)) != -EINVAL) {
		fail("watch-regset", "misaligned address: %s", strerror(-e));
		return;
	}
	set_slot(&w, 1, A(&wvar[0]), KLAUSSCPU_WATCH_R);
	if ((e = setwatch(&w)) != -EINVAL) {
		fail("watch-regset", "empty byte mask: %s", strerror(-e));
		return;
	}
	set_slot(&w, 1, A(&wvar[0]), 0x0f | KLAUSSCPU_WATCH_R);
	if ((e = setwatch(&w)) || (e = getwatch(&r))) {
		fail("watch-regset", "a valid slot: %s", strerror(-e));
		return;
	}
	if (r.info != KLAUSSCPU_HW_WATCH_SLOTS || r.wp[1].addr != A(&wvar[0]) ||
	    r.wp[1].ctrl != (0x0f | KLAUSSCPU_WATCH_R | KLAUSSCPU_WATCH_U) ||
	    r.wp[0].ctrl || r.wp[0].addr) {
		fail("watch-regset", "read back info %u slot1 %#llx/%#x slot0 %#x", r.info,
		     (unsigned long long)r.wp[1].addr, r.wp[1].ctrl, r.wp[0].ctrl);
		return;
	}
	memset(&w, 0, sizeof(w));
	if ((e = setwatch(&w))) {
		fail("watch-regset", "clearing: %s", strerror(-e));
		return;
	}
	pass("watch-regset");
}

/* Write and read watchpoints, the byte mask, and clearing them. */
static void test_watch(void)
{
	const unsigned long val = 0x1122334455667788UL;
	struct klausscpu_hw_watch w, r;
	struct stop s;
	long v;
	int e;

	/* Slot 0: stores to wvar[0]. */
	memset(&w, 0, sizeof(w));
	set_slot(&w, 0, A(&wvar[0]), 0xff | KLAUSSCPU_WATCH_W);
	if ((e = setwatch(&w)) || enter_block(A(ps_w0), A(&wvar[0]), val, 0, 0)) {
		fail("watch-write", "set: %s", strerror(-e));
		return;
	}
	e = resume(PTRACE_CONT, 0, &s);
	if (e || check_stop("watch-write", &s, TRAP_HWBKPT, A(ps_w2), A(&wvar[0])))
		return;
	errno = 0;
	v = ptrace(PTRACE_PEEKDATA, child, (void *)A(&wvar[0]), 0);
	if (getwatch(&r) || r.hit != (KLAUSSCPU_WATCH_HIT_WP0 | KLAUSSCPU_WATCH_HIT_WRITE))
		fail("watch-write", "hit %#x, want WP0|WRITE", r.hit);
	else if (errno || (unsigned long)v != val)
		fail("watch-write", "wvar %#lx after the store", v);
	else
		pass("watch-write");

	/* Slot 1: loads of bytes 0-3; slot 0: stores to bytes 0-3 only. */
	memset(&w, 0, sizeof(w));
	set_slot(&w, 0, A(&wvar[0]), 0x0f | KLAUSSCPU_WATCH_W);
	set_slot(&w, 1, A(&wvar[0]), 0x0f | KLAUSSCPU_WATCH_R);
	if ((e = setwatch(&w))) {
		fail("watch-read", "set: %s", strerror(-e));
		return;
	}
	e = resume(PTRACE_CONT, 0, &s);
	if (e || check_stop("watch-read", &s, TRAP_HWBKPT, A(ps_w3), A(&wvar[0])))
		return;
	if (getwatch(&r) || r.hit != KLAUSSCPU_WATCH_HIT_WP1)
		fail("watch-read", "hit %#x, want WP1", r.hit);
	else if (s.r.r[2] != val)
		fail("watch-read", "loaded %#lx", s.r.r[2]);
	else
		pass("watch-read");

	/* The byte store to byte 4 is outside both masks: on to the TRAP. */
	if (run_to_trap("watch-mask", A(ps_w4), &s))
		return;
	pass("watch-mask");

	/* Cleared: the block runs from the start to its TRAP. */
	memset(&w, 0, sizeof(w));
	if ((e = setwatch(&w)) || (e = getwatch(&r))) {
		fail("watch-clear", "%s", strerror(-e));
		return;
	}
	if (r.wp[0].ctrl || r.wp[1].ctrl) {
		fail("watch-clear", "ctrl %#x %#x after clearing", r.wp[0].ctrl, r.wp[1].ctrl);
		return;
	}
	if (enter_block(A(ps_w0), A(&wvar[0]), val, 0, 0)) {
		fail("watch-clear", "SETREGSET failed");
		return;
	}
	if (run_to_trap("watch-clear", A(ps_w4), &s))
		return;
	pass("watch-clear");
}

/*
 * A single step onto a watched store: one TRAP_HWBKPT stop whose hit has
 * STEP, then stepping goes on (SS stays).
 */
static void test_watch_step(void)
{
	struct klausscpu_hw_watch w, r;
	struct stop s;
	int e;

	memset(&w, 0, sizeof(w));
	set_slot(&w, 0, A(&wvar[0]), 0xff | KLAUSSCPU_WATCH_W);
	if ((e = setwatch(&w)) || enter_block(A(ps_w1), A(&wvar[0]), 7, 0, 0)) {
		fail("watch-step", "set: %s", strerror(-e));
		return;
	}
	e = resume(PTRACE_SINGLESTEP, 0, &s);
	if (e || check_stop("watch-step", &s, TRAP_HWBKPT, A(ps_w2), A(&wvar[0])))
		return;
	if (getwatch(&r) || r.hit != (KLAUSSCPU_WATCH_HIT_WP0 | KLAUSSCPU_WATCH_HIT_WRITE |
				       KLAUSSCPU_WATCH_HIT_STEP)) {
		fail("watch-step", "hit %#x, want WP0|WRITE|STEP", r.hit);
		return;
	}
	memset(&w, 0, sizeof(w));
	if ((e = setwatch(&w))) {
		fail("watch-step", "clear: %s", strerror(-e));
		return;
	}
	e = resume(PTRACE_SINGLESTEP, 0, &s);
	if (e || check_stop("watch-step", &s, TRAP_TRACE, A(ps_w3), A(ps_w2)))
		return;
	if (run_to_trap("watch-step", A(ps_w4), &s))
		return;
	pass("watch-step");
}

/* A step of a misaligned load the kernel emulates is still one step. */
static void test_step_emulated(void)
{
	const uint64_t lo = 0x8877665544332211ULL, hi = 0x00ffeeddccbbaa99ULL;
	struct stop s;
	int e;

	if (ptrace(PTRACE_POKEDATA, child, (void *)A(&wvar[0]), (void *)(unsigned long)lo) ||
	    ptrace(PTRACE_POKEDATA, child, (void *)A(&wvar[1]), (void *)(unsigned long)hi) ||
	    enter_block(A(ps_m0), A(&wvar[0]) + 1, 0, 0, 0)) {
		fail("step-emulated", "setup: %s", strerror(errno));
		return;
	}
	e = resume(PTRACE_SINGLESTEP, 0, &s);
	if (e || check_stop("step-emulated", &s, TRAP_TRACE, A(ps_m1), A(ps_m0)))
		return;
	if (s.r.r[2] != ((lo >> 8) | (hi << 56)))
		fail("step-emulated", "loaded %#lx", s.r.r[2]);
	else
		pass("step-emulated");
	run_to_trap("step-emulated", A(ps_m1), &s);
}

/* read() into the watched doubleword: the kernel's store never hits. */
static void test_watch_kernel(int wfd, int rfd)
{
	const uint64_t data = 0x0102030405060708ULL;
	struct klausscpu_hw_watch w, w0, w1;
	struct stop s;
	long v;
	int e;

	if (write(wfd, &data, sizeof(data)) != sizeof(data)) {
		fail("watch-kernel-write", "pipe write: %s", strerror(errno));
		return;
	}
	memset(&w, 0, sizeof(w));
	set_slot(&w, 0, A(&wvar[0]), 0xff | KLAUSSCPU_WATCH_W | KLAUSSCPU_WATCH_R);
	if ((e = setwatch(&w)) || (e = getwatch(&w0)) ||
	    enter_block(A(ps_k0), rfd, A(&wvar[0]), 8, SYS_read)) {
		fail("watch-kernel-write", "set: %s", strerror(-e));
		return;
	}
	if (run_to_trap("watch-kernel-write", A(ps_k1), &s))
		return;
	/* A kernel-mode hit would show in the regset (hit) even if no signal came. */
	if ((e = getwatch(&w1))) {
		fail("watch-kernel-write", "GETREGSET: %s", strerror(-e));
		return;
	}
	if (memcmp(&w0, &w1, sizeof(w0))) {
		fail("watch-kernel-write", "the regset changed over read(): hit %#x -> %#x", w0.hit, w1.hit);
		return;
	}
	errno = 0;
	v = ptrace(PTRACE_PEEKDATA, child, (void *)A(&wvar[0]), 0);
	memset(&w, 0, sizeof(w));
	setwatch(&w);
	if (s.r.r[12] != 8)
		fail("watch-kernel-write", "read returned %ld", (long)s.r.r[12]);
	else if (errno || (uint64_t)v != data)
		fail("watch-kernel-write", "wvar %#lx after read()", v);
	else
		pass("watch-kernel-write");
}

static void tracee(int rfd)
{
	struct sigaction sa;

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = ps_handler;
	sigaction(SIGUSR1, &sa, NULL);
	sa.sa_handler = NULL;
	sa.sa_sigaction = forge_flags;
	sa.sa_flags = SA_SIGINFO;
	sigaction(SIGUSR2, &sa, NULL);
	if (ptrace(PTRACE_TRACEME, 0, 0, 0))
		_exit(2);
	(void)rfd;
	for (;;)
		kill(getpid(), SIGSTOP);	/* not raise(): it blocks SIGUSR1 */
}

int main(void)
{
	struct klausscpu_hw_watch w;
	int pfd[2], st, step = 1, watch = 1, e;

	setvbuf(stdout, NULL, _IOLBF, 0);
	if (pipe(pfd)) {
		perror("pipe");
		return 1;
	}
	child = fork();
	if (child < 0) {
		perror("fork");
		return 1;
	}
	if (child == 0)
		tracee(pfd[0]);
	if (waitpid(child, &st, __WALL) != child || !WIFSTOPPED(st) || WSTOPSIG(st) != SIGSTOP) {
		printf("FAIL start: the tracee didn't stop\nptrace-step: FAIL (1)\n");
		return 1;
	}
	if ((e = getregs(&saved))) {
		printf("FAIL start: GETREGSET: %s\nptrace-step: FAIL (1)\n", strerror(-e));
		return 1;
	}

	/* The features: PTRACE_SINGLESTEP fails with EIO without the step. */
	if (enter_block(A(ps_sig0), 0, 0, 0, 0) == 0 &&
	    ptrace(PTRACE_SINGLESTEP, child, 0, 0) < 0 && errno == EIO) {
		step = 0;
		printf("ptrace-step: single step not supported\n");
		if (setregs(&saved) || leave_block())
			fail("start", "the tracee is lost");
	} else {
		/* It stepped the NOP. */
		if (waitpid(child, &st, __WALL) != child || !WIFSTOPPED(st) ||
		    WSTOPSIG(st) != SIGTRAP)
			fail("start", "the first step didn't stop with SIGTRAP");
		else if (leave_block())
			fail("start", "the tracee is lost");
	}
	e = getwatch(&w);
	if (e || w.info == 0) {
		watch = 0;
		printf("ptrace-step: watchpoints not supported\n");
		/* Enabling one must fail with ENODEV (or the regset is absent). */
		memset(&w, 0, sizeof(w));
		set_slot(&w, 0, A(&wvar[0]), 0xff | KLAUSSCPU_WATCH_W);
		e = setwatch(&w);
		if (e == -ENODEV || e == -EINVAL)
			pass("watch-enodev");
		else
			fail("watch-enodev", "SETREGSET: %s", e ? strerror(-e) : "succeeded");
	}

	if (fails == 0 && step) {
		test_step();
		if (!fails && leave_block()) fail("step", "the tracee is lost");
		if (!fails) test_syscall();
		if (!fails && leave_block()) fail("step-syscall", "the tracee is lost");
		if (!fails) test_signal();
		if (!fails && leave_block()) fail("step-signal", "the tracee is lost");
		if (!fails) test_fork();
		if (!fails && leave_block()) fail("fork-no-step", "the tracee is lost");
		if (!fails) test_step_emulated();
		if (!fails && leave_block()) fail("step-emulated", "the tracee is lost");
	}
	have_step = step;
	if (!fails) test_setregs_no_ss();
	if (!fails && leave_block()) fail("setregs-no-ss", "the tracee is lost");
	if (!fails) test_sigreturn_no_ss();
	if (!fails && leave_block()) fail("sigreturn-no-ss", "the tracee is lost");
	if (!fails && watch) {
		test_watch_regset();
		if (!fails) test_watch();
		if (!fails && leave_block()) fail("watch", "the tracee is lost");
		if (!fails) test_watch_kernel(pfd[1], pfd[0]);
		if (!fails && leave_block()) fail("watch-kernel-write", "the tracee is lost");
		if (!fails && step) test_watch_step();
		if (!fails && leave_block()) fail("watch-step", "the tracee is lost");
	}

	kill(child, SIGKILL);
	while (waitpid(child, &st, __WALL) == child && !WIFEXITED(st) && !WIFSIGNALED(st))
		;
	if (fails)
		printf("ptrace-step: FAIL (%d)\n", fails);
	else
		printf("ptrace-step: PASS\n");
	return fails != 0;
}
