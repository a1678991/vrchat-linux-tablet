// SPDX-License-Identifier: GPL-2.0
/*
 * The terminal of the shader machine, /dev/tty1, without CONFIG_VT.
 *
 *   0x80007000  struct lx_head (lx_xterm.h)
 *   0x80007100 320 bytes, an address on the internet, lx_term_address()
 *   0x80008000  512 lines of 64 bits
 *   0x80100000  512 KiB of cells, 128 for each line
 *
 * Keys come through the SBI debug console and the supervisor external
 * interrupt. Bytes go to the program as they are, with these exceptions, none of
 * which is ever part of UTF-8:
 *   FE          the Escape key. What follows waits until the program has
 *               understood that nothing belongs to it
 *   FF 1 W H    the screen now has W columns and H rows
 *   FF 2 ...    8 bytes of microseconds since 1970 and 32 random bytes
 *   FF 3 L H    the visitor's clock is this many minutes ahead of UTC, 16 bits
 *               with a sign. Programs ask gettimeofday() for it
 *   FF 4 W S PPP N  an answer about a disk, 8 bytes, see lx_disk.c
 */
#include <linux/console.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/irq.h>
#include <linux/irqdomain.h>
#include <linux/kernel.h>
#include <linux/lx_disk.h>
#include <linux/lx_work.h>
#include <linux/module.h>
#include <linux/percpu.h>
#include <linux/random.h>
#include <linux/sched/signal.h>
#include <linux/smp.h>
#include <linux/string.h>
#include <linux/time.h>
#include <linux/timekeeping.h>
#include <linux/timer.h>
#include <linux/tty.h>
#include <linux/tty_driver.h>
#include <linux/tty_flip.h>
#include <linux/unaligned.h>
#include <linux/workqueue.h>
#include <asm/sbi.h>

/* The first size. The world may send another one at any time. */
#define LX_COLUMNS	CONFIG_LX_TERM_COLUMNS
#define LX_SCREEN_ROWS	CONFIG_LX_TERM_ROWS

#define LX_WIDTHS "vt/ucs_width_table.h_shipped"
#define LX_RECOMPOSE "lx_recompose.h"
#include "lx_xterm.h"
#include "lx.h"

static struct lx_term term;
unsigned int lx_reads;
u64 lx_slept;
static struct tty_port port;
static struct tty_driver *driver;

/* Copy every byte the terminal is given to the SBI console as well. */
static bool tap;
module_param(tap, bool, 0644);

/*
 * Keys come from an interrupt and from a timer, answers from the program that
 * writes. Without this one overtakes the other, or both write the same bytes.
 */
static DEFINE_SPINLOCK(in_lock);

static void lx_answer(struct lx_term *t, const char *s, int n)
{
	unsigned long flags;

	spin_lock_irqsave(&in_lock, flags);
	tty_insert_flip_string(&port, (const u8 *)s, n);
	tty_flip_buffer_push(&port);
	spin_unlock_irqrestore(&in_lock, flags);
}

static void lx_tap_out(const u8 *p, int n, bool cooked)
{
	for (; n > 0; n--, p++) {
		if (cooked && *p == '\n')
			while (!sbi_debug_console_write("\r", 1))
				;
		while (!sbi_debug_console_write((char *)p, 1))
			;
	}
}

static ssize_t lx_term_write(struct tty_struct *tty, const u8 *p, size_t n)
{
	if (unlikely(tap))
		lx_tap_out(p, n, false);
	lx_write(&term, p, n, false);
	return n;
}

/*
 * n_tty hands over text that only wants \n turned into \r\n. Nobody has to look
 * at each byte twice for that.
 */
bool lx_term_cooked(struct tty_struct *tty, const u8 *p, int n, unsigned int *column)
{
	if (tty->driver != driver || tty->termios.c_oflag != (OPOST | ONLCR))
		return false;
	if (unlikely(tap))
		lx_tap_out(p, n, true);
	lx_write(&term, p, n, true);
	*column = term.x;
	return true;
}

/*
 * Does a program of this job take Ctrl+C in hand, as less does, which then goes
 * on? A fresh copy of the shell does not: it still has the shell's handler, and
 * dies of it.
 */
static bool lx_in_hand(struct pid *job, struct pid *shell)
{
	struct task_struct *p, *s;
	__sighandler_t theirs = SIG_DFL, h;
	bool in_hand = false;

	read_lock(&tasklist_lock);
	s = pid_task(shell, PIDTYPE_TGID);
	if (s)
		theirs = s->sighand->action[SIGINT - 1].sa.sa_handler;
	do_each_pid_task(job, PIDTYPE_PGID, p) {
		h = p->sighand->action[SIGINT - 1].sa.sa_handler;
		if (h != SIG_DFL && !(p->flags & PF_EXITING) && !(p->flags & PF_FORKNOEXEC && h == theirs))
			in_hand = true;
	} while_each_pid_task(job, PIDTYPE_PGID, p);
	read_unlock(&tasklist_lock);
	return in_hand;
}

/*
 * n_tty calls this for Ctrl+C. A program needs 300 rounds to begin and 300 to
 * end. Ctrl+C in that time meets nobody, or half of a pipe whose last program
 * then ends well, and the shell, which only looks at how the job ended, went on
 * with its loop. So the shell hears of it too. It waits for the job first,
 * whatever it hears.
 */
void lx_tell_shell(struct tty_struct *tty, struct pid *job)
{
	struct pid *shell;

	scoped_guard(spinlock_irqsave, &tty->ctrl.lock)
		shell = get_pid(tty->ctrl.shell);
	if (shell && !lx_in_hand(job, shell))
		kill_pid(shell, SIGINT, 1);
	put_pid(shell);
}

/*
 * A shell that starts a program with vfork() sleeps in the kernel until the
 * program has begun, and only SIGKILL wakes it. Ctrl+Z in that time would stop
 * the program before it begins, the shell would never hear of it, and nobody
 * would be left to continue it. So n_tty asks here first, and that Ctrl+Z is lost.
 */
bool lx_begins(struct pid *job)
{
	struct task_struct *p;
	bool begins = false;

	read_lock(&tasklist_lock);
	do_each_pid_task(job, PIDTYPE_PGID, p) {
		if (READ_ONCE(p->vfork_done))
			begins = true;
	} while_each_pid_task(job, PIDTYPE_PGID, p);
	read_unlock(&tasklist_lock);
	return begins;
}

static unsigned int lx_term_room(struct tty_struct *tty)
{
	return 32768;
}

static void lx_term_termios(struct tty_struct *tty, const struct ktermios *old)
{
	term.head->lflag = tty->termios.c_lflag;
}

static int lx_term_resize(struct tty_struct *tty, struct winsize *ws)
{
	if (ws->ws_col && ws->ws_row) {
		ws->ws_col = clamp_t(int, ws->ws_col, 2, LX_STRIDE);
		ws->ws_row = clamp_t(int, ws->ws_row, 2, LX_ROWS);
		if (ws->ws_col != term.cols || ws->ws_row != term.rows)
			lx_size(&term, ws->ws_col, ws->ws_row);
	}
	return tty_do_resize(tty, ws);
}

static int lx_term_install(struct tty_driver *d, struct tty_struct *tty)
{
	tty->winsize.ws_col = term.cols;
	tty->winsize.ws_row = term.rows;
	return tty_port_install(&port, d, tty);
}

static int lx_term_open(struct tty_struct *tty, struct file *f)
{
	int ret = tty_port_open(&port, tty, f);
	unsigned long flags;

	term.head->lflag = tty->termios.c_lflag;
	/*
	 * Between two shells nobody has the terminal open. Keys that come then lie
	 * in the buffer of the port, and without this they would until the next key.
	 */
	if (!ret && port.count == 1) {
		spin_lock_irqsave(&in_lock, flags);
		tty_flip_buffer_push(&port);
		spin_unlock_irqrestore(&in_lock, flags);
	}
	return ret;
}

static void lx_term_close(struct tty_struct *tty, struct file *f)
{
	tty_port_close(&port, tty, f);
}

static void lx_term_hangup(struct tty_struct *tty)
{
	tty_port_hangup(&port);
}

static const struct tty_operations operations = {
	.install = lx_term_install,
	.open = lx_term_open,
	.close = lx_term_close,
	.hangup = lx_term_hangup,
	.write = lx_term_write,
	.write_room = lx_term_room,
	.set_termios = lx_term_termios,
	.resize = lx_term_resize,
};

static const struct tty_port_operations port_operations = {};

/* ---- the world's side: keys, size, date ---- */

static u8 control[42];		/* a frame that began with FF */
static u8 framed;		/* bytes of it so far */
static u8 begin[40];		/* date and seed, until the work is done. The next frame comes at once */
static u16 new_size;
static bool escape;		/* the program is looking at an Escape */
static u8 waited;		/* how it waited at the last look: 1 in line mode, 2 raw, 0 not */
static unsigned int reads;	/* lx_reads at the last look, */
static u64 since;		/* and when it last changed, lx_work() */
static u64 look;		/* when to look again at the earliest, lx_work() */

static void lx_size_work(struct work_struct *w)
{
	struct winsize ws = { .ws_col = new_size & 255, .ws_row = new_size >> 8 };
	struct tty_struct *tty = tty_port_tty_get(&port);

	if (tty) {
		lx_term_resize(tty, &ws);
		tty_kref_put(tty);
	} else
		lx_size(&term, clamp_t(int, ws.ws_col, 2, LX_STRIDE), clamp_t(int, ws.ws_row, 2, LX_ROWS));
}
static DECLARE_WORK(size_work, lx_size_work);

/* A finished machine starts more than once. This makes each start another one. */
static void lx_start_work(struct work_struct *w)
{
	u64 us = get_unaligned_le64(begin);
	struct timespec64 now = { .tv_sec = us / 1000000, .tv_nsec = us % 1000000 * 1000 };

	do_settimeofday64(&now);
	add_vmfork_randomness(begin + 8, 32);
	memzero_explicit(begin, sizeof(begin));
}
static DECLARE_WORK(start_work, lx_start_work);

static void lx_frame(u8 c)
{
	control[framed++] = c;
	if (framed == 4 && control[1] == 1) {
		new_size = control[2] | control[3] << 8;
		schedule_work(&size_work);
		framed = 0;
	} else if (framed == 4 && control[1] == 3) {
		sys_tz.tz_minuteswest = -(s16)(control[2] | control[3] << 8);
		framed = 0;
	} else if (framed == 8 && control[1] == 4) {
		lx_disk_answer(control + 2);
		framed = 0;
	} else if (framed == sizeof(control)) {
		memcpy(begin, control + 2, sizeof(begin));
		memzero_explicit(control, sizeof(control));
		schedule_work(&start_work);
		framed = 0;
	} else if (framed == 2 && (c < 1 || c > 4))
		framed = 0;
}

/* lx_disk.c asks here, because the world reads the header anyway. */
void lx_term_ask(u32 word)
{
	WRITE_ONCE(term.head->disk, word);
}

/*
 * Behind the header: how long an address is, a number made of all of it (FNV-1a),
 * and its first 312 bytes. The view shows them while file 1001 is asked for.
 */
void lx_term_address(const char *s, unsigned int n)
{
	u32 *to = (u32 *)(term.head + 1), hash = 0x811c9dc5;
	unsigned int i;

	for (i = 0; i < n; i++)
		hash = (hash ^ (u8)s[i]) * 0x01000193;
	memset(to, 0, 320);
	memcpy(to + 2, s, min(n, 312u));
	to[0] = n;
	to[1] = hash;
}

static void lx_keys(void);

/*
 * May the keys behind an Escape go on? Yes when the program waits with nothing
 * left to read, twice, 60 ms apart: it gave up on more. Also yes in line mode,
 * where no program looks for a sequence, and when nobody took a byte for 300 ms.
 * Without these two Escape and then Ctrl+C would not stop a program that never
 * reads, and nothing after it would.
 */
static void lx_escape_timer(struct timer_list *timer)
{
	struct tty_struct *tty;
	u64 now = lx_work();
	u8 waits;
	bool go;

	if (now < look) {
		mod_timer(timer, jiffies + 1 + usecs_to_jiffies(look - now));
		return;
	}
	tty = tty_port_tty_get(&port);
	waits = !tty || tty->termios.c_lflag & ICANON ? 1 :
		waitqueue_active(&tty->read_wait) && !work_busy(&port.buf.work) ? 2 : 0;
	go = waits && waits == waited; /* an editor that just left line mode has to wait twice too */

	tty_kref_put(tty);
	if (reads != lx_reads) {
		reads = lx_reads;
		since = now;
	} else if (now > since + 300000)
		go = true;
	waited = waits;
	if (go) {
		escape = false;
		lx_keys();
	} else {
		look = now + (waits ? 60000 : 5000);
		mod_timer(timer, jiffies + (waits ? 7 : 1));
	}
}
static DEFINE_TIMER(escape_timer, lx_escape_timer);

/*
 * An arrow always arrives as ESC [ A. In application mode a program expects
 * ESC O A, and only here the mode is known for certain.
 */
static void lx_keys(void)
{
	static u8 sequence;	/* 1 after ESC, 2 after ESC [, which waits here */
	static u8 in[8] __aligned(8);	/* one call gives what lies in one such piece */
	static int at, end;	/* bytes behind an Escape stay in it */
	u8 out[64];
	int any = 0, k = 0;
	unsigned long flags;

	spin_lock_irqsave(&in_lock, flags);
	while (!escape) {
		u8 c;

		if (at == end) {
			at = 0;
			end = max(sbi_debug_console_read(in, sizeof(in)), 0);
			if (!end)
				break;
		}
		if (k > sizeof(out) - 4) {
			any += tty_insert_flip_string(&port, out, k);
			term.head->given += k;
			k = 0;
		}
		c = in[at++];
		if (framed || c == 0xff) {
			lx_frame(c);
			continue;
		}
		if (sequence == 2) {
			bool cursor = (c >= 'A' && c <= 'D') || c == 'F' || c == 'H';

			out[k++] = cursor && term.modes & LX_CURSOR_KEYS ? 'O' : '[';
			sequence = 0;
		}
		if (sequence == 1 && c == '[') {
			sequence = 2;
			continue;
		}
		sequence = c == 27;
		if (c == 0xfe) {
			c = 27;
			escape = true;
			waited = 0;
			since = lx_work();
			look = since + 5000;
			mod_timer(&escape_timer, jiffies + 1);
		}
		out[k++] = c;
	}
	if (sequence == 2) {
		out[k++] = '[';
		sequence = 0;
	}
	if (k) {
		any += tty_insert_flip_string(&port, out, k);
		term.head->given += k;
	}
	if (any) {
		struct tty_struct *tty = tty_port_tty_get(&port);

		lx_flip_push(&port, tty);
		tty_kref_put(tty);
	}
	spin_unlock_irqrestore(&in_lock, flags);
}

static DEFINE_PER_CPU(int, lx_dummy);

static irqreturn_t lx_key_interrupt(int irq, void *data)
{
	u8 none[8];

	sbi_debug_console_read(none, 0); /* acknowledge */
	lx_keys();
	return IRQ_HANDLED;
}

/* ---- /dev/console. The kernel itself only speaks here when it dies. ---- */

static void lx_console_write(struct console *c, const char *s, unsigned int n)
{
	if (unlikely(tap || system_state < SYSTEM_RUNNING))
		lx_tap_out((const u8 *)s, n, true);
	if (oops_in_progress || panic_in_progress())
		lx_write(&term, (const u8 *)s, n, true);
}

static struct tty_driver *lx_console_device(struct console *c, int *index)
{
	*index = 0;
	return driver;
}

static struct console lx_console = {
	.name = "tty",
	.write = lx_console_write,
	.device = lx_console_device,
	.flags = CON_PRINTBUFFER,
	.index = 1,
};

static void lx_enable(void *irq)
{
	enable_percpu_irq((unsigned long)irq, IRQ_TYPE_NONE);
}

static int __init lx_term_init(void)
{
	struct irq_domain *domain = irq_find_matching_fwnode(riscv_get_intc_hwnode(), DOMAIN_BUS_ANY);
	int irq = irq_create_mapping(domain, RV_IRQ_EXT), ret;

	if (!irq || !sbi_debug_console_available)
		return -ENODEV;
	lx_begin(&term, __va(0x80007000ul), __va(0x80008000ul), __va(0x80100000ul), LX_COLUMNS, LX_SCREEN_ROWS);

	driver = tty_alloc_driver(1, TTY_DRIVER_REAL_RAW | TTY_DRIVER_RESET_TERMIOS);
	if (IS_ERR(driver))
		return PTR_ERR(driver);
	driver->driver_name = "lx_term";
	driver->name = "tty";
	driver->name_base = 1;
	driver->major = TTY_MAJOR;
	driver->minor_start = 1;
	driver->type = TTY_DRIVER_TYPE_CONSOLE;
	driver->init_termios = tty_std_termios;
	driver->init_termios.c_iflag = ICRNL | IUTF8; /* no IXON: Ctrl-S freezes nothing */
	tty_set_operations(driver, &operations);
	tty_port_init(&port);
	port.ops = &port_operations;
	tty_port_link_device(&port, driver, 0);
	ret = tty_register_driver(driver);
	if (ret)
		return ret;
	register_console(&lx_console);
	ret = request_percpu_irq(irq, lx_key_interrupt, "keys", &lx_dummy);
	return ret ?: smp_call_function_single(0, lx_enable, (void *)(unsigned long)irq, 1);
}
device_initcall(lx_term_init);
