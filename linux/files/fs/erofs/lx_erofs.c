// SPDX-License-Identifier: GPL-2.0
/*
 * EROFS on a file of the world (drivers/tty/lx_disk.c), where it lies in memory.
 *
 * Nothing goes through the page cache. Names and inodes are read in their place,
 * read() copies from there, and the pages of a program are those of the file.
 * They have no struct page. Only whole blocks that are not compressed can be used
 * like this: mkfs.erofs -Enoinline_data, and no -z. The rest takes the usual way.
 */
#include "internal.h"
#include <linux/sched/signal.h>
#include <linux/uio.h>

/* Byte pos of a file, and how many follow it in one piece. */
static void *lx_at(struct inode *inode, erofs_off_t pos, u64 *length)
{
	struct erofs_sb_info *sbi = EROFS_I_SB(inode);
	struct erofs_map_blocks map = { .m_la = pos };
	u64 at;

	if (!sbi->place.at || erofs_inode_is_data_compressed(EROFS_I(inode)->datalayout) ||
	    erofs_map_blocks(inode, &map) || !(map.m_flags & EROFS_MAP_MAPPED) || map.m_deviceid)
		return NULL;
	at = sbi->dif0.fsoff + map.m_pa + (pos - map.m_la);
	*length = map.m_llen - (pos - map.m_la);
	if (at >= sbi->place.size || *length > sbi->place.size - at)
		return NULL;
	return sbi->place.at + at;
}

/* For erofs_bread(): metadata, or a block of a directory, which is always in one piece. */
void *erofs_lx_bread(struct erofs_buf *buf, erofs_off_t at)
{
	struct inode *inode = buf->mapping->host;
	u64 length;

	if (buf->place)
		return at < buf->place->size ? buf->place->at + at : ERR_PTR(-EFSCORRUPTED);
	return inode->i_sb->s_magic == EROFS_SUPER_MAGIC ? lx_at(inode, at, &length) : NULL;
}

ssize_t erofs_lx_read(struct kiocb *iocb, struct iov_iter *to)
{
	struct inode *inode = file_inode(iocb->ki_filp);
	loff_t size = i_size_read(inode);
	ssize_t done = 0;

	while (iov_iter_count(to) && iocb->ki_pos < size) {
		u64 n;
		void *p = lx_at(inode, iocb->ki_pos, &n);
		size_t want, got;

		if (!p) { /* a hole, or compressed */
			ssize_t rest = filemap_read(iocb, to, done);

			return rest < 0 && done ? done : rest;
		}
		want = min3(n, (u64)(size - iocb->ki_pos), (u64)iov_iter_count(to));
		got = copy_to_iter(p, want, to);
		iocb->ki_pos += got;
		done += got;
		if (got != want)
			return done ?: -EFAULT;
		if (fatal_signal_pending(current))
			break;
		cond_resched();
	}
	return done;
}

#define AROUND (32 * PAGE_SIZE)	/* What one fault maps. More gains nothing */

static vm_fault_t lx_fault(struct vm_fault *vmf)
{
	struct vm_area_struct *vma = vmf->vma;
	struct inode *inode = file_inode(vma->vm_file);
	struct erofs_sb_info *sbi = EROFS_I_SB(inode);
	unsigned long address = vmf->address & PAGE_MASK, from, to, pfn, i;
	erofs_off_t pos = (erofs_off_t)vmf->pgoff << PAGE_SHIFT;
	spinlock_t *ptl;
	u64 n;
	pte_t *pte;
	void *p;

	if (pos >= i_size_read(inode))
		return VM_FAULT_SIGBUS;
	p = lx_at(inode, pos, &n);
	if (!p || !PAGE_ALIGNED(p) || n < PAGE_SIZE) /* the end of a file among the metadata is no page */
		return filemap_fault(vmf);
	if (vmf->cow_page) {
		vm_fault_t ret;

		copy_page(page_address(vmf->cow_page), p);
		__SetPageUptodate(vmf->cow_page);
		ret = finish_fault(vmf);
		return ret ?: VM_FAULT_DONE_COW;
	}
	/* Some pages around it too, as far as they follow each other on the disk as in the file. */
	from = max(ALIGN_DOWN(address, AROUND), vma->vm_start);
	to = min3(ALIGN_DOWN(address, AROUND) + AROUND, vma->vm_end, address + (unsigned long)(n & PAGE_MASK));
	if (EROFS_I(inode)->datalayout == EROFS_INODE_CHUNK_BASED)
		from = address;
	pte = get_locked_pte(vma->vm_mm, from, &ptl);
	if (!pte)
		return VM_FAULT_OOM;
	pfn = sbi->place.pfn + PHYS_PFN(p - sbi->place.at) - PHYS_PFN(address - from);
	/* set_pte() and not set_pte_at(): the driver did the fence.i for all of the file. */
	for (i = 0; from + i * PAGE_SIZE < to; i++)
		if (pte_none(ptep_get(pte + i)))
			set_pte(pte + i, pte_mkspecial(pfn_pte(pfn + i, vma->vm_page_prot)));
	pte_unmap_unlock(pte, ptl);
	return VM_FAULT_NOPAGE;
}

/*
 * A breakpoint. The kernel gives the page to the program as its own when it writes
 * there, but not when somebody else does. It works when the page is not mapped yet.
 */
static int lx_poke(struct vm_area_struct *vma, unsigned long address, const void *buf, int length)
{
	struct page *page;
	spinlock_t *ptl;
	pte_t *pte = get_locked_pte(vma->vm_mm, address, &ptl);

	if (!pte)
		return -ENOMEM;
	if (pte_special(ptep_get(pte)))
		ptep_clear_flush(vma, address & PAGE_MASK, pte);
	pte_unmap_unlock(pte, ptl);
	if (get_user_pages_remote(vma->vm_mm, address, 1, FOLL_WRITE | FOLL_FORCE, &page, NULL) != 1)
		return -EFAULT;
	length = min_t(unsigned int, length, PAGE_SIZE - offset_in_page(address));
	copy_to_user_page(vma, page, address, page_address(page) + offset_in_page(address), buf, length);
	set_page_dirty_lock(page);
	put_page(page);
	return length;
}

/* /proc/PID/mem and ptrace, for strace and gdb. A page without struct page is closed to them otherwise. */
static int lx_access(struct vm_area_struct *vma, unsigned long address, void *buf, int length, int write)
{
	u64 n;
	void *p = lx_at(file_inode(vma->vm_file), ((u64)vma->vm_pgoff << PAGE_SHIFT) + address - vma->vm_start, &n);

	if (!p)
		return -EFAULT;
	if (write)
		return lx_poke(vma, address, buf, length);
	length = min3((u64)length, n, (u64)(vma->vm_end - address));
	memcpy(buf, p, length);
	return length;
}

static const struct vm_operations_struct lx_vm_ops = {
	.fault = lx_fault,
	.access = lx_access,
};

int erofs_lx_mmap_prepare(struct vm_area_desc *desc)
{
	struct inode *inode = file_inode(desc->file);
	int ret = generic_file_readonly_mmap_prepare(desc);

	if (!ret && EROFS_I_SB(inode)->place.at && !erofs_inode_is_data_compressed(EROFS_I(inode)->datalayout)) {
		desc->vm_ops = &lx_vm_ops;
		vma_desc_set_flags(desc, VMA_MIXEDMAP_BIT);
	}
	return ret;
}
