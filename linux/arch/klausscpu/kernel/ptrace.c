// SPDX-License-Identifier: GPL-2.0
/*
 * ptrace: the general registers as one regset, NT_PRSTATUS, in the layout
 * of struct user_pt_regs (uapi/asm/ptrace.h: r0-r15, the user SP, the
 * PC and the flags half of the hardware frame) — the same layout as core
 * dumps (klausscpu_elf_core_copy_regs) and signal frames.  PTRACE_GETREGSET
 * and PTRACE_SETREGSET use it, and PTRACE_PEEKUSR/POKEUSR address it by
 * byte offset.
 *
 * At a syscall-entry stop r12 already reads -ENOSYS (do_syscall keeps the
 * number in regs->syscallno and the first argument in orig_r0, as arm64
 * does); a tracer reads and changes the number and arguments with
 * PTRACE_GET/SET_SYSCALL_INFO, which use asm/syscall.h.
 *
 * Hardware single step and the two user watchpoints (klaussCPU MMU_PLAN.md
 * §13, CPU_FEATURES[28] and [29]; the uapi is asm/klausscpu-debug.h):
 *
 * Single step.  The state is frame bit 45, SS, of the tracee's user frame:
 * an IRET of a user frame with SS = 1 runs one instruction and takes STEP;
 * every entry pushes the armed state as SS and disarms.  So
 * user_enable_single_step only sets SS (and TIF_SINGLESTEP, and
 * SYSCALL_EXIT_TRAP for the generic syscall-exit report), and every resume
 * that isn't a step clears it.  A fault on the stepped instruction is
 * retried with SS still set; a stepped SYSCALL takes no STEP, and the
 * generic entry code reports the step at syscall exit
 * (user_single_step_report).  User space can't set SS: SETREGSET, POKEUSR
 * and rt_sigreturn write only the PC and flags of the frame.
 *
 * Watchpoints.  Per thread in thread_struct, set through the regset
 * NT_KLAUSSCPU_HW_WATCH, always with U = 1 so only user-mode accesses hit
 * (never copy_to_user and friends).  The SRs hold current's watchpoints, or
 * none: switch_to reloads them when prev or next has one; a thread's state
 * changes only while it is stopped for its tracer (the regset, detach) or
 * by itself (execve), which writes the SRs too.
 */
#include <linux/elf.h>
#include <linux/entry-common.h>
#include <linux/ptrace.h>
#include <linux/regset.h>
#include <linux/sched.h>
#include <linux/sched/task_stack.h>
#include <linux/uaccess.h>
#include <asm/klausscpu.h>
#include <asm/switch_to.h>

static bool has_uwatch(void)
{
	return klausscpu_cpu_features & CPU_FEAT_UWATCH;
}

static void user_disable_single_step_nr(struct task_struct *child);
static void watch_clear(struct thread_struct *t);

static void udbg_release(struct thread_struct *t)
{
	put_pid(t->udbg_owner);
	t->udbg_owner = NULL;
}

static bool is_tracer_of(struct task_struct *target)
{
	return target->ptrace && target->parent == current;
}

/*
 * The tracer's request (current) on a stopped @target: state armed by an
 * earlier tracer that died without detaching is dropped, so a new tracer
 * neither sees it in the regset nor gets its SIGTRAP.
 */
static void udbg_drop_stale(struct task_struct *target)
{
	struct thread_struct *t = &target->thread;

	if (!is_tracer_of(target) || !t->udbg_owner || t->udbg_owner == task_pid(current))
		return;
	user_disable_single_step_nr(target);
	watch_clear(t);
	udbg_release(t);
}

/* The tracer's request that arms SS or a watchpoint: current owns the state. */
static void udbg_claim(struct task_struct *target)
{
	struct thread_struct *t = &target->thread;

	udbg_drop_stale(target);
	if (!t->udbg_owner)
		t->udbg_owner = get_pid(task_pid(current));
}

/* PTRACE_SINGLESTEP (only where arch_has_single_step()). */
void user_enable_single_step(struct task_struct *child)
{
	udbg_claim(child);
	task_pt_regs(child)->frame |= FRAME_SS;
	set_tsk_thread_flag(child, TIF_SINGLESTEP);
	set_task_syscall_work(child, SYSCALL_EXIT_TRAP);
}

static void user_disable_single_step_nr(struct task_struct *child)
{
	task_pt_regs(child)->frame &= ~FRAME_SS;
	clear_tsk_thread_flag(child, TIF_SINGLESTEP);
	clear_task_syscall_work(child, SYSCALL_EXIT_TRAP);
}

/* Every other resume, fork (copy_process) and detach. */
void user_disable_single_step(struct task_struct *child)
{
	user_disable_single_step_nr(child);
}

/* exit_thread (HAVE_EXIT_THREAD): also a failed fork's. */
void exit_thread(struct task_struct *tsk)
{
	udbg_release(&tsk->thread);
}

static void watch_load(const struct thread_struct *t)
{
	if (t->watch_on) {
		mtsr(SR_WP0_ADDR, t->watch_addr[0]);
		mtsr(SR_WP0_CTRL, t->watch_ctrl[0]);
		mtsr(SR_WP1_ADDR, t->watch_addr[1]);
		mtsr(SR_WP1_CTRL, t->watch_ctrl[1]);
	} else {
		mtsr(SR_WP0_CTRL, 0);
		mtsr(SR_WP1_CTRL, 0);
	}
}

/* switch_to, when prev or next has a watchpoint (so the SRs exist). */
void klausscpu_watch_switch(struct task_struct *next)
{
	watch_load(&next->thread);
}

static void watch_clear(struct thread_struct *t)
{
	memset(t->watch_addr, 0, sizeof(t->watch_addr));
	memset(t->watch_ctrl, 0, sizeof(t->watch_ctrl));
	t->watch_on = 0;
	t->watch_hit = 0;
}

/* Drop current's watchpoints (execve, a tracer gone): the SRs too. */
void klausscpu_watch_flush(void)
{
	struct thread_struct *t = &current->thread;

	/* No switch between clearing watch_on and the SRs: it would skip the reload. */
	preempt_disable();
	if (t->watch_on) {
		t->watch_on = 0;
		watch_load(t);
	}
	watch_clear(t);
	preempt_enable();
}

/* PTRACE_DETACH: the tracee is stopped, so the SRs aren't its. */
void ptrace_disable(struct task_struct *child)
{
	user_disable_single_step(child);
	watch_clear(&child->thread);
	udbg_release(&child->thread);
}

/*
 * A STEP or WATCH for a task whose tracer isn't the one that armed it
 * (it exited without PTRACE_DETACH, and nobody or a new tracer follows):
 * drop the step and the watchpoints rather than kill it with SIGTRAP.
 */
static bool udbg_unowned(void)
{
	struct thread_struct *t = &current->thread;
	struct task_struct *tracer;
	bool owned;

	rcu_read_lock();
	tracer = ptrace_parent(current);
	owned = tracer && t->udbg_owner && task_pid(tracer) == t->udbg_owner;
	rcu_read_unlock();
	if (likely(owned))
		return false;
	user_disable_single_step_nr(current);
	klausscpu_watch_flush();
	udbg_release(t);
	return true;
}

/* A completed single step of the instruction at @addr. */
static void step_report(unsigned long addr)
{
	if (!udbg_unowned())
		force_sig_fault(SIGTRAP, TRAP_TRACE, (void __user *)addr);
}

/*
 * The generic syscall-exit report of a stepped SYSCALL (or of any syscall
 * while stepping): si_addr = the SYSCALL, which do_syscall left in eaddr.
 */
void user_single_step_report(struct pt_regs *regs)
{
	step_report(regs->eaddr);
}

/*
 * The stepped instruction was a misaligned access that unaligned.c
 * emulated: it ran (in the kernel) and the PC moved past it, so this is the
 * step's end, as STEP would have been.  Inside the caller's irqentry.
 */
void klausscpu_emulated_step(struct pt_regs *regs, unsigned long pc)
{
	step_report(pc);
}

/* From klausscpu_do_exception: ECAUSE[7:0] = STEP or WATCH. */
void klausscpu_do_udbg(struct pt_regs *regs, unsigned long cause)
{
	irqentry_state_t state;

	if (unlikely(!user_mode(regs))) {
		/*
		 * Impossible: SS arms only on an IRET to user mode, and the
		 * watchpoints are always U = 1.  Disarm both and go on.
		 */
		WARN_ONCE(1, "KlaussCPU: %s in kernel mode at %08lx (ecause %lx eaddr %lx), disarmed\n",
			  (cause & ECAUSE_CAUSE_MASK) == EXC_STEP ? "STEP" : "WATCH",
			  instruction_pointer(regs), cause, regs->eaddr);
		regs->frame &= ~FRAME_SS;
		if ((cause & ECAUSE_CAUSE_MASK) == EXC_WATCH) {
			mtsr(SR_WP0_CTRL, 0);
			mtsr(SR_WP1_CTRL, 0);
			watch_clear(&current->thread);
		}
		return;
	}
	state = irqentry_enter(regs);
	if ((cause & ECAUSE_CAUSE_MASK) == EXC_STEP) {
		step_report(regs->eaddr);
	} else if (unlikely(!current->thread.watch_on)) {
		/* A WATCH with nothing armed: shouldn't happen; make sure of it. */
		WARN_ONCE(1, "KlaussCPU: WATCH with no watchpoint armed (ecause %lx eaddr %lx)\n",
			  cause, regs->eaddr);
		mtsr(SR_WP0_CTRL, 0);
		mtsr(SR_WP1_CTRL, 0);
	} else if (!udbg_unowned()) {
		/*
		 * TRAP_HWBKPT even when the watched instruction was also the
		 * stepped one (ECAUSE.SSTEP, then KLAUSSCPU_WATCH_HIT_STEP): one
		 * stop, which names the watchpoint.  SS stays as it was, so a
		 * tracer that steps on gets the next instruction.
		 */
		current->thread.watch_hit = (cause >> ECAUSE_UDBG_SHIFT) & 0xf;
		force_sig_fault(SIGTRAP, TRAP_HWBKPT, (void __user *)regs->eaddr);
	}
	irqentry_exit(regs, state);
}

static void regs_to_user(const struct pt_regs *regs, struct user_pt_regs *u)
{
	memcpy(u->r, regs->r, sizeof(u->r));
	u->sp = regs->sp;
	u->pc = instruction_pointer(regs);
	u->flags = (regs->frame & FRAME_FLAGS_MASK) >> FRAME_FLAGS_SHIFT;
}

/* As sigreturn does: the kernel's INT_MASK, DI and PM bits of the frame stay. */
static void user_to_regs(const struct user_pt_regs *u, struct pt_regs *regs)
{
	memcpy(regs->r, u->r, sizeof(regs->r));
	regs->sp = u->sp;
	regs->frame = (regs->frame & ~(FRAME_PC_MASK | FRAME_FLAGS_MASK)) |
		      (u->pc & FRAME_PC_MASK) |
		      ((u->flags << FRAME_FLAGS_SHIFT) & FRAME_FLAGS_MASK);
}

static int gpr_get(struct task_struct *target, const struct user_regset *regset,
		   struct membuf to)
{
	struct user_pt_regs u;

	regs_to_user(task_pt_regs(target), &u);
	return membuf_write(&to, &u, sizeof(u));
}

static int gpr_set(struct task_struct *target, const struct user_regset *regset,
		   unsigned int pos, unsigned int count,
		   const void *kbuf, const void __user *ubuf)
{
	struct pt_regs *regs = task_pt_regs(target);
	struct user_pt_regs u;
	int ret;

	regs_to_user(regs, &u);
	ret = user_regset_copyin(&pos, &count, &kbuf, &ubuf, &u, 0, sizeof(u));
	if (ret)
		return ret;
	user_to_regs(&u, regs);
	return 0;
}

/* NT_KLAUSSCPU_HW_WATCH: struct klausscpu_hw_watch (asm/klausscpu-debug.h). */
static void hw_watch_fill(struct task_struct *target, struct klausscpu_hw_watch *w)
{
	const struct thread_struct *t = &target->thread;
	int i;

	memset(w, 0, sizeof(*w));
	w->info = has_uwatch() ? KLAUSSCPU_HW_WATCH_SLOTS : 0;
	w->hit = t->watch_hit;
	for (i = 0; i < KLAUSSCPU_HW_WATCH_SLOTS; i++) {
		w->wp[i].addr = t->watch_addr[i];
		w->wp[i].ctrl = t->watch_ctrl[i];
	}
}

static int hw_watch_get(struct task_struct *target, const struct user_regset *regset,
			struct membuf to)
{
	struct klausscpu_hw_watch w;

	udbg_drop_stale(target);
	hw_watch_fill(target, &w);
	return membuf_write(&to, &w, sizeof(w));
}

#define WATCH_CTRL_BITS	(KLAUSSCPU_WATCH_BYTES | KLAUSSCPU_WATCH_R | \
			 KLAUSSCPU_WATCH_W | KLAUSSCPU_WATCH_U)

/*
 * The tracee is stopped (ptrace_check_attach), so it isn't current and the
 * SRs aren't its: switch_to loads the new state when it next runs.
 */
static int hw_watch_set(struct task_struct *target, const struct user_regset *regset,
			unsigned int pos, unsigned int count,
			const void *kbuf, const void __user *ubuf)
{
	struct thread_struct *t = &target->thread;
	struct klausscpu_hw_watch w;
	unsigned int on = 0;
	int i, ret;

	udbg_drop_stale(target);
	hw_watch_fill(target, &w);
	ret = user_regset_copyin(&pos, &count, &kbuf, &ubuf, &w, 0, sizeof(w));
	if (ret)
		return ret;
	for (i = 0; i < KLAUSSCPU_HW_WATCH_SLOTS; i++) {
		u64 addr = w.wp[i].addr;
		u32 ctrl = w.wp[i].ctrl;

		if (ctrl & ~WATCH_CTRL_BITS)
			return -EINVAL;
		if (!(ctrl & (KLAUSSCPU_WATCH_R | KLAUSSCPU_WATCH_W)))
			continue;
		if (!(ctrl & KLAUSSCPU_WATCH_BYTES) || (addr & 7) || addr >= TASK_SIZE)
			return -EINVAL;
		on = 1;
	}
	if (on && !has_uwatch())
		return -ENODEV;
	for (i = 0; i < KLAUSSCPU_HW_WATCH_SLOTS; i++) {
		t->watch_addr[i] = w.wp[i].addr;
		/* U = 1: user accesses only (an all-zero slot stays zero). */
		t->watch_ctrl[i] = w.wp[i].ctrl ? w.wp[i].ctrl | KLAUSSCPU_WATCH_U : 0;
	}
	t->watch_on = on;
	if (on)
		udbg_claim(target);
	return 0;
}

/* Core dumps carry the regset only where the watchpoints exist. */
static int hw_watch_active(struct task_struct *target, const struct user_regset *regset)
{
	return has_uwatch() ? regset->n : 0;
}

enum klausscpu_regset { REGSET_GPR, REGSET_HW_WATCH };

static const struct user_regset klausscpu_regsets[] = {
	[REGSET_GPR] = {
		USER_REGSET_NOTE_TYPE(PRSTATUS),
		.n		= ELF_NGREG,
		.size		= sizeof(elf_greg_t),
		.align		= sizeof(elf_greg_t),
		.regset_get	= gpr_get,
		.set		= gpr_set,
	},
	[REGSET_HW_WATCH] = {
		.core_note_type	= NT_KLAUSSCPU_HW_WATCH,
		.core_note_name	= "LINUX",
		.n		= sizeof(struct klausscpu_hw_watch) / sizeof(u32),
		.size		= sizeof(u32),
		.align		= sizeof(u32),
		.active		= hw_watch_active,
		.regset_get	= hw_watch_get,
		.set		= hw_watch_set,
	},
};

static const struct user_regset_view klausscpu_regset_view = {
	.name		= "klausscpu",
	.e_machine	= EM_KLAUSSCPU,
	.regsets	= klausscpu_regsets,
	.n		= ARRAY_SIZE(klausscpu_regsets),
};

const struct user_regset_view *task_user_regset_view(struct task_struct *task)
{
	return &klausscpu_regset_view;
}

/* PTRACE_PEEKUSR/POKEUSR: an aligned word of struct user_pt_regs. */
static int peek_user(struct task_struct *child, unsigned long addr, unsigned long __user *data)
{
	struct user_pt_regs u;

	if (addr & (sizeof(long) - 1) || addr >= sizeof(u))
		return -EIO;
	regs_to_user(task_pt_regs(child), &u);
	return put_user(((unsigned long *)&u)[addr / sizeof(long)], data);
}

static int poke_user(struct task_struct *child, unsigned long addr, unsigned long data)
{
	struct pt_regs *regs = task_pt_regs(child);
	struct user_pt_regs u;

	if (addr & (sizeof(long) - 1) || addr >= sizeof(u))
		return -EIO;
	regs_to_user(regs, &u);
	((unsigned long *)&u)[addr / sizeof(long)] = data;
	user_to_regs(&u, regs);
	return 0;
}

long arch_ptrace(struct task_struct *child, long request,
		 unsigned long addr, unsigned long data)
{
	switch (request) {
	case PTRACE_PEEKUSR:
		return peek_user(child, addr, (unsigned long __user *)data);
	case PTRACE_POKEUSR:
		return poke_user(child, addr, data);
	default:
		return ptrace_request(child, request, addr, data);
	}
}
