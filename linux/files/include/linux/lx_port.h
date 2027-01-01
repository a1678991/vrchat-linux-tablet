/* SPDX-License-Identifier: GPL-2.0 */
/* Shared by lx_port.c, lx_wide.c, hvc_lx.c and vt.c. */
#ifndef _LINUX_LX_PORT_H
#define _LINUX_LX_PORT_H
#include <linux/types.h>

/* Read keys, after taking the frames for the channels out of the stream. */
ssize_t lx_port_keys(u8 *buf, size_t count);
/* Append to a channel's ring from the kernel. */
void lx_port_put(unsigned int channel, const void *data, size_t n);

/* Addresses the VT layer counts cells with. Nothing is stored there. */
#define LX_INDEX	((unsigned long)__va(0x80008000ul))
#define LX_INDEX_BYTES	32768u

struct tty_struct;
struct vc_data;
extern bool lx_tap;
void lx_tap_out(const u8 *buf, int n, bool cooked);
void lx_osc_end(struct vc_data *vc);
void lx_termios(struct tty_struct *tty);
bool lx_con_cooked(struct tty_struct *tty, const u8 *buf, int count, ssize_t *done, unsigned int *column);
#endif
