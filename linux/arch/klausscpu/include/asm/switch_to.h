/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _ASM_KLAUSSCPU_SWITCH_TO_H
#define _ASM_KLAUSSCPU_SWITCH_TO_H

struct task_struct;

extern struct task_struct *__switch_to(struct task_struct *prev,
				       struct task_struct *next);
/* ptrace.c: load next's watchpoints, or none, into WP0/WP1. */
extern void klausscpu_watch_switch(struct task_struct *next);

/*
 * The user watchpoints are per-thread (ptrace.c): reload the SRs only when
 * prev or next has one, so threads without them pay two loads.  U = 1, so
 * no kernel access before or after the switch can hit them.
 */
#define switch_to(prev, next, last)					\
do {									\
	if (unlikely((prev)->thread.watch_on | (next)->thread.watch_on))	\
		klausscpu_watch_switch(next);				\
	((last) = __switch_to((prev), (next)));				\
} while (0)

#endif
