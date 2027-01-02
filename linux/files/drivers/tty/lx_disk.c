// SPDX-License-Identifier: GPL-2.0
/*
 * Files of the world as disks that can only be read: /dev/lxdN is file number N.
 *
 * Opening one asks the world for the file, and waits until the world has it and
 * shows it in a window of physical memory above the RAM. Nothing is copied: the
 * processor reads and runs the file where it is. After the last close it stays
 * in its window until another file needs the place.
 *
 * Number 1000 is the index. It has window 1 for itself, and a new one comes
 * under the same number. So it is asked for whenever nobody has it open.
 *
 * Number 1001 is a file from the internet (guest/fetch.c). Which one, somebody
 * writes before into /sys/module/lx_disk/parameters/address. An empty line leaves
 * it to the person at the tablet, who has to allow each of them. It is asked for
 * like the index, and goes as soon as nobody has it open. The view shows the
 * address only as long as the question stands there, because its words may get
 * other work one day. So the question goes with its answer, which operation 3 says.
 *
 * The question is a word in the terminal's header, which the world reads anyway:
 *   serial << 24 | operation << 20 | window << 16 | N
 *                                       1 show N there, 2 the window is free,
 *                                       3 nothing is asked any more (only 1001)
 * The answer is a frame among the keys (lx_term.c), FF 04 and then
 *   window, status, pages of 4 KiB (3 bytes), serial
 * A file that did not come leaves the one before it in the window.
 *
 * Only whoever reads a file can tell that it is not the one that was meant, for
 * the mirror may change while a list of it is in use. LXD_STALE says so, and the
 * next one who opens the disk gets the file from the world again.
 */
#include <linux/blkdev.h>
#include <linux/highmem.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/list.h>
#include <linux/lx_disk.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/slab.h>
#include <linux/unaligned.h>
#include <linux/wait.h>
#include <asm/cacheflush.h>
#include <asm/tlbflush.h>

#define LXD_MAJOR	240	/* for local use */
#define INDEX		1000
#define ADDRESS		1001
#define WINDOWS		4	/* 1 for the index, 2 to 4 for the rest */
#define WINDOW_SIZE	SZ_128M
#define WINDOW(n)	(0x80000000ull + (u64)(n) * WINDOW_SIZE)
#define SHOW		1
#define FREE		2
#define DONE		3
#define LXD_STALE	_IO('L', 1)	/* guest/apk/mirror.h has it too */

struct lx_disk {
	struct list_head list;
	struct gendisk *gd;
	unsigned int file;
	unsigned int window;	/* 0: not there */
	unsigned int users;	/* who has it open or waits for it */
	bool tried;		/* somebody got as far as opening it */
	bool stale;		/* not to be used again when its last user has left */
	u64 size;
};

/*
 * Held for a moment only, never while the world works: others close their files
 * and open those that are there.
 */
static DEFINE_MUTEX(lock);
static LIST_HEAD(disks);		/* only lxd_probe() needs it, and runs once at a time */
static struct {
	struct lx_disk *disk;
	void *base;
	unsigned long used;	/* when its last user left */
} windows[WINDOWS + 1];

/* The world gets one question at a time. */
static unsigned int asked;	/* the window it is about, 0: none is open */
static u8 serial;
static bool answered = true;
static u8 answer[6];
static DECLARE_WAIT_QUEUE_HEAD(waiting);

/* What the world could not do, as an error whose text says so. */
static const int errors[] = {
	0, -EIO,
	-EACCES,	/* 2 nothing ever came: untrusted addresses may be off */
	-ENOENT,	/* 3 the server has no such file */
	-EILSEQ,	/* 4 what came is not the file that was meant */
	-ENOMEM,	/* 5 no memory on the graphics card */
	-ENXIO,		/* 6 the world knows no such number */
	-ETIMEDOUT,	/* 7 */
};

void lx_disk_answer(const u8 *frame)
{
	if (answered || frame[5] != serial)
		return; /* to somebody who pressed Ctrl+C and is gone */
	memcpy(answer, frame, sizeof(answer));
	smp_store_release(&answered, true);
	wake_up_all(&waiting);
}

static void ask(unsigned int op, unsigned int window, unsigned int file)
{
	unsigned long flags;

	local_irq_save(flags); /* an answer to the question before may come now */
	serial++;
	answered = op != SHOW;
	local_irq_restore(flags);
	lx_term_ask((u32)serial << 24 | op << 20 | window << 16 | file);
}

static bool lxd_used(unsigned int n)
{
	return windows[n].disk && windows[n].disk->users;
}

/* Its own, an empty one, or else the one whose file nobody has used for longest. */
static unsigned int lxd_window(struct lx_disk *d)
{
	unsigned int n, best = 0;

	if (d->file == INDEX)
		return lxd_used(1) && windows[1].disk != d ? 0 : 1;
	if (d->window)
		return d->window; /* it is stale */
	for (n = 2; n <= WINDOWS; n++) {
		if (!windows[n].disk)
			return n;
		if (!windows[n].disk->users && (!best || time_before(windows[n].used, windows[best].used)))
			best = n;
	}
	/* One from the internet does not stay. It may borrow the place of an index that nobody reads. */
	if (!best && d->file == ADDRESS && !lxd_used(1))
		best = 1;
	return best;
}

static void lxd_put(unsigned int n, struct lx_disk *d)
{
	if (windows[n].disk)
		windows[n].disk->window = 0;
	windows[n].disk = d;
	if (d)
		d->window = n;
}

/*
 * A file from the internet that nobody reads any more goes. Not while a question
 * is open, for there is only one word to ask with. Then it goes after that one.
 */
static void lxd_leave(void)
{
	unsigned int n;

	for (n = 1; n <= WINDOWS && !asked; n++) {
		if (!windows[n].disk || windows[n].disk->file != ADDRESS || lxd_used(n))
			continue;
		ask(FREE, n, ADDRESS);
		lxd_put(n, NULL);
	}
}

/* Gets the file into a window. Gives the lock back while it waits for the world. */
static int lxd_fetch(struct lx_disk *d)
{
	unsigned int n = lxd_window(d), pages;
	unsigned long base;
	int ret;

	if (!n)
		return -EBUSY; /* all are in use */
	if (!windows[n].base)
		windows[n].base = memremap(WINDOW(n), WINDOW_SIZE, MEMREMAP_WB);
	base = (unsigned long)windows[n].base;
	if (!base)
		return -ENOMEM;

	asked = n;
	ask(SHOW, n, d->file);
	mutex_unlock(&lock);
	ret = wait_event_killable(waiting, smp_load_acquire(&answered));
	mutex_lock(&lock);
	asked = 0;
	wake_up_all(&waiting);
	if (ret) {
		/* The file may be there by now, or come. Nobody knows what the window shows. */
		ask(FREE, n, d->file);
		lxd_put(n, NULL);
		return ret;
	}
	if (d->file == ADDRESS)
		ask(DONE, n, d->file);
	if (answer[1])
		return answer[1] < ARRAY_SIZE(errors) ? errors[answer[1]] : -EIO;

	/* Another file was here, with other programs and another length. */
	flush_tlb_kernel_range(base, base + WINDOW_SIZE);
	flush_icache_all();
	lxd_put(n, NULL);
	pages = get_unaligned_le24(answer + 2);
	if (!pages || pages > WINDOW_SIZE >> PAGE_SHIFT)
		return -EIO;
	lxd_put(n, d);
	d->stale = false;
	d->size = (u64)pages << PAGE_SHIFT;
	set_capacity(d->gd, d->size >> SECTOR_SHIFT);
	return 0;
}

static int lxd_open(struct gendisk *gd, blk_mode_t mode)
{
	struct lx_disk *d = gd->private_data;
	bool fresh;
	int ret = mode & BLK_OPEN_WRITE ? -EROFS : 0;

	mutex_lock(&lock);
	fresh = (d->file < INDEX && !d->stale) || d->users;
	d->users++;
	d->tried = true;
	/* The block layer lets one process at a time in here for the same disk. */
	while (!ret && !(fresh && d->window && d->window != asked)) {
		if (!asked) {
			ret = lxd_fetch(d);
			break;
		}
		mutex_unlock(&lock);
		ret = wait_event_killable(waiting, !READ_ONCE(asked));
		mutex_lock(&lock);
	}
	if (ret)
		d->users--;
	lxd_leave();
	mutex_unlock(&lock);
	return ret;
}

static void lxd_release(struct gendisk *gd)
{
	struct lx_disk *d = gd->private_data;

	mutex_lock(&lock);
	d->users--;
	windows[d->window].used = jiffies;
	lxd_leave();
	mutex_unlock(&lock);
}

static int lxd_ioctl(struct block_device *bdev, blk_mode_t mode, unsigned int cmd, unsigned long arg)
{
	struct lx_disk *d = bdev->bd_disk->private_data;

	if (cmd != LXD_STALE)
		return -ENOTTY;
	mutex_lock(&lock);
	d->stale = true;
	mutex_unlock(&lock);
	return 0;
}

/* For whoever does not know that the file lies in memory: dd, any other file system. */
static void lxd_submit_bio(struct bio *bio)
{
	struct lx_disk *d = bio->bi_bdev->bd_disk->private_data;
	struct bvec_iter i;
	struct bio_vec v;

	if (op_is_write(bio_op(bio))) {
		bio_io_error(bio);
		return;
	}
	bio_for_each_segment(v, bio, i)
		memcpy_to_bvec(&v, windows[d->window].base + (i.bi_sector << SECTOR_SHIFT));
	bio_endio(bio);
}

static void lxd_free(struct gendisk *gd)
{
	kfree(gd->private_data);
}

static const struct block_device_operations lxd_fops = {
	.owner		= THIS_MODULE,
	.open		= lxd_open,
	.release	= lxd_release,
	.ioctl		= lxd_ioctl,
	.submit_bio	= lxd_submit_bio,
	.free_disk	= lxd_free,
};

/* Whoever asks has the device open, so the file stays there. */
struct lx_place lx_disk_place(struct block_device *bdev)
{
	struct lx_disk *d = bdev->bd_disk->private_data;

	if (bdev->bd_disk->fops != &lxd_fops)
		return (struct lx_place){ };
	return (struct lx_place){ windows[d->window].base, PHYS_PFN(WINDOW(d->window)), d->size };
}

/* Devices whose file never came, or had to go. Each would keep 18 KiB for ever. */
static void lxd_tidy(void)
{
	struct lx_disk *d, *next;
	bool gone;

	list_for_each_entry_safe(d, next, &disks, list) {
		struct gendisk *gd = d->gd;

		mutex_lock(&lock);
		gone = d->tried && !d->window && !d->users;
		mutex_unlock(&lock);
		if (!gone)
			continue;
		list_del(&d->list);
		del_gendisk(gd);
		put_disk(gd);
	}
}

/* Somebody opens a number that has no device. The block layer calls this for one number at a time. */
static void lxd_probe(dev_t dev)
{
	struct queue_limits limits = { .logical_block_size = PAGE_SIZE, .physical_block_size = PAGE_SIZE };
	struct lx_disk *d;

	lxd_tidy();
	if (MINOR(dev) > ADDRESS)
		return;
	list_for_each_entry(d, &disks, list)
		if (d->file == MINOR(dev))
			return; /* two at once, and the other one was first */
	d = kzalloc(sizeof(*d), GFP_KERNEL);
	if (!d)
		return;
	d->file = MINOR(dev);
	d->gd = blk_alloc_disk(&limits, NUMA_NO_NODE);
	if (IS_ERR(d->gd)) {
		kfree(d);
		return;
	}
	d->gd->major = LXD_MAJOR;
	d->gd->first_minor = d->file;
	d->gd->minors = 1;
	d->gd->flags = GENHD_FL_NO_PART;
	d->gd->fops = &lxd_fops;
	d->gd->private_data = d;
	snprintf(d->gd->disk_name, DISK_NAME_LEN, "lxd%u", d->file);
	set_disk_ro(d->gd, true);
	if (add_disk(d->gd)) {
		put_disk(d->gd);
		kfree(d);
		return;
	}
	list_add(&d->list, &disks);
}

/* -EBUSY while somebody has the file of the address before: who opens it now would get that one. */
static int lxd_address(const char *text, const struct kernel_param *param)
{
	unsigned int n;
	int ret = 0;

	mutex_lock(&lock);
	for (n = 1; n <= WINDOWS; n++)
		if (lxd_used(n) && windows[n].disk->file == ADDRESS)
			ret = -EBUSY;
	if (!ret)
		lx_term_address(text, strcspn(text, "\n"));
	mutex_unlock(&lock);
	return ret;
}
static const struct kernel_param_ops address_ops = { .set = lxd_address };
module_param_cb(address, &address_ops, NULL, 0200);

static int __init lxd_init(void)
{
	return __register_blkdev(LXD_MAJOR, "lxd", lxd_probe);
}
device_initcall(lxd_init);
