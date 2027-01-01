// SPDX-License-Identifier: GPL-2.0
/*
 * Floats the shader cannot do arrive here as illegal instructions. Without this
 * the square root in awk or a power in Lua ends the program.
 */
#include <linux/kernel.h>
#include <linux/sched.h>
#include <asm/ptrace.h>
#include <asm/switch_to.h>

#include "lx_float.h"

bool lx_float_trap(struct pt_regs *regs); /* arch/riscv/kernel/traps.c calls it */

bool lx_float_trap(struct pt_regs *regs)
{
	struct __riscv_d_ext_state *state = &current->thread.fstate;
	u32 ins = regs->badaddr;	/* the shader leaves the instruction in stval */
	unsigned int from = ins >> 15 & 31, to = ins >> 7 & 31;
	u64 out;
	bool whole;

	if ((regs->status & SR_FS) == SR_FS_OFF)
		return false;
	fstate_save(current, regs);
	if (!lx_float(ins, state->f, from ? ((unsigned long *)regs)[from] : 0, state->fcsr >> 5 & 7, &out, &whole))
		return false;
	if (!whole)
		state->f[to] = out;
	else if (to)
		((unsigned long *)regs)[to] = out;
	fstate_restore(current, regs);
	regs->epc += 4;
	return true;
}
