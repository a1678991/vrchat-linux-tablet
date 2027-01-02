/* SPDX-License-Identifier: GPL-2.0 */
/* What the tty core and the trap handler share with lx_term.c and lx_float.c */
#ifndef _TTY_LX_H
#define _TTY_LX_H
#include <linux/tty.h>

#ifdef CONFIG_LX_TERM
extern unsigned int lx_reads; /* how often a program took something from a tty */
#define lx_read() (lx_reads++)

bool lx_term_cooked(struct tty_struct *tty, const u8 *p, int n, unsigned int *column);
void lx_tell_shell(struct tty_struct *tty, struct pid *job);
bool lx_begins(struct pid *job);
void lx_flip_push(struct tty_port *port, struct tty_struct *tty);
#else
#define lx_read() do { } while (0)
static inline bool lx_term_cooked(struct tty_struct *tty, const u8 *p, int n, unsigned int *column)
{
	return false;
}
static inline void lx_tell_shell(struct tty_struct *tty, struct pid *job) { }
static inline bool lx_begins(struct pid *job) { return false; }
#endif
#endif
