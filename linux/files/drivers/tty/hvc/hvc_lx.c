// SPDX-License-Identifier: GPL-2.0
/*
 * Console over the SBI debug console, woken by the supervisor external
 * interrupt. kernel.sh copies this file into drivers/tty/hvc.
 *
 * The stock hvc_riscv_sbi polls: a key waits for a timer that backs off to two
 * seconds, and an idle prompt keeps waking up. It also queues what one call did
 * not take and retries after a tick, so a console that moves 7 bytes per call
 * prints 700 bytes a second. The machine holds the interrupt up from the
 * moment a key arrives until a read of zero bytes acknowledges it.
 */
#include <linux/console.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/irq.h>
#include <linux/irqdomain.h>
#include <linux/percpu.h>
#include <linux/smp.h>
#include <asm/sbi.h>
#include "hvc_console.h"

static DEFINE_PER_CPU(struct hvc_struct *, lx_port);

static ssize_t lx_put(uint32_t vtermno, const u8 *buf, size_t count)
{
	size_t done = 0;

	while (done < count) {
		int n = sbi_debug_console_write(buf + done, count - done);

		if (n < 0)
			return done ? done : n;
		if (!n)	/* the screen has not drained the ring yet */
			break;
		done += n;
	}
	return done;
}

static ssize_t lx_get(uint32_t vtermno, u8 *buf, size_t count)
{
	return sbi_debug_console_read(buf, count);
}

static irqreturn_t lx_interrupt(int irq, void *port)
{
	char none;

	sbi_debug_console_read(&none, 0);
	if (hvc_poll(*(struct hvc_struct **)port))
		hvc_kick();
	return IRQ_HANDLED;
}

static void lx_enable(void *irq)
{
	enable_percpu_irq((unsigned long)irq, IRQ_TYPE_NONE);
}

static int lx_add(struct hvc_struct *hp, int irq)
{
	int ret;

	per_cpu(lx_port, 0) = hp;
	ret = request_percpu_irq(irq, lx_interrupt, "console", &lx_port);
	if (ret)
		return ret;
	hp->irq_requested = 1;
	/* Only hart 0 receives the line. */
	return smp_call_function_single(0, lx_enable, (void *)(unsigned long)irq, 1);
}

static void lx_disable(void *irq)
{
	disable_percpu_irq((unsigned long)irq);
}

static void lx_del(struct hvc_struct *hp, int irq)
{
	smp_call_function_single(0, lx_disable, (void *)(unsigned long)irq, 1);
	free_percpu_irq(irq, &lx_port);
	hp->irq_requested = 0;
}

static const struct hv_ops lx_ops = {
	.get_chars = lx_get,
	.put_chars = lx_put,
	.notifier_add = lx_add,
	.notifier_del = lx_del,
	.notifier_hangup = lx_del,
};

static int __init lx_init(void)
{
	struct irq_domain *domain;
	int irq;

	if (!sbi_debug_console_available)
		return -ENODEV;
	domain = irq_find_matching_fwnode(riscv_get_intc_hwnode(), DOMAIN_BUS_ANY);
	irq = irq_create_mapping(domain, RV_IRQ_EXT);
	if (!irq)
		return -ENODEV;
	hvc_instantiate(0, 0, &lx_ops);
	return PTR_ERR_OR_ZERO(hvc_alloc(0, irq, &lx_ops, 256));
}
device_initcall(lx_init);
