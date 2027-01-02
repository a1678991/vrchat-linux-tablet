/* SPDX-License-Identifier: GPL-2.0 */
#ifndef LX_DISK_H
#define LX_DISK_H
#include <linux/types.h>

struct block_device;

/* A file of the world, as it lies in memory. Its pages have no struct page. */
struct lx_place {
	void *at;		/* NULL: not such a file */
	unsigned long pfn;
	u64 size;
};

/* drivers/tty/lx_term.c: a word that the world reads */
void lx_term_ask(u32 word);
void lx_term_address(const char *s, unsigned int n); /* the same, for file 1001 */

/* drivers/tty/lx_disk.c */
#ifdef CONFIG_LX_DISK
void lx_disk_answer(const u8 *frame);	/* WINDOW STATUS PAGES(3) SERIAL, in an interrupt */
struct lx_place lx_disk_place(struct block_device *bdev);
#else
static inline void lx_disk_answer(const u8 *frame) { }
static inline struct lx_place lx_disk_place(struct block_device *bdev)
{
	return (struct lx_place){ };
}
#endif
#endif
