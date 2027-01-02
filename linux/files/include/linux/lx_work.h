/* SPDX-License-Identifier: GPL-2.0 */
/*
 * How much the shader machine has done, in microseconds of one that does a round of
 * some 190 instructions in 32 of them: the time it slept, and a sixth of a microsecond
 * for each instruction.
 *
 * The clock follows the one on the wall, and at speed x8 this machine does seven rounds
 * in 10 ms, at the slowest speed not one. Whoever is patient with a program, or shares
 * the processor out among them, has to count in this instead. The shader also slows the
 * clock down while a program has the keyboard for itself, and a process that ran too
 * long by the one clock would pay for it by the other, for a minute.
 */
#ifndef _LINUX_LX_WORK_H
#define _LINUX_LX_WORK_H
#include <linux/types.h>
#include <asm/csr.h>

#ifdef CONFIG_LX_TERM
extern u64 lx_slept; /* arch_cpu_idle() counts it. The kernel's own idle time holds the way in and out as well */

static __always_inline u64 lx_work(void)
{
	return lx_slept + csr_read(CSR_INSTRET) / 6;
}
#else
static inline u64 lx_work(void) { return 0; }
#endif
#endif
