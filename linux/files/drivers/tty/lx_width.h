/* SPDX-License-Identifier: GPL-2.0 */
/*
 * How many columns a character takes: 0, 1 or 2. The terminal, the shell's line
 * editor, vi and Lua's prompt all ask here. If two of them disagreed, the cursor
 * would stand beside the text. Needs u16, u32, ARRAY_SIZE and LX_WIDTHS, the name
 * of the kernel's table. Its encoding is explained in drivers/tty/vt/ucs.c: one
 * table for zero and two columns, and the low bits of ucs_nonbmp_ranges[].last
 * say which of the two, for both tables.
 */
struct ucs_width16 { u16 first, last; };
struct ucs_width32 { u32 first, last; };
#define BMP_0WIDTH(first, last)   first, last
#define BMP_2WIDTH(first, last)   first, last
#define RANGE_0WIDTH(first, last) (u32)(first) << 12, (u32)(last) << 12
#define RANGE_2WIDTH(first, last) (u32)(first) << 12, (u32)(last) << 12 | 1u << 11
#define BMP_2W_BITS(b)            (b)
#include LX_WIDTHS

/* The entry that holds x, or the size of the table */
#define LX_FIND(table, x) ({ \
	unsigned int lo = 0, hi = ARRAY_SIZE(table); \
	while (lo < hi) { \
		unsigned int mid = (lo + hi) / 2; \
		if ((x) > (table)[mid].last) lo = mid + 1; else hi = mid; \
	} \
	lo < ARRAY_SIZE(table) && (x) >= (table)[lo].first ? lo : (unsigned int)ARRAY_SIZE(table); })

/* What the table says. host/fuzz.c holds lx_width() against it. */
static int lx_table(u32 c)
{
	unsigned int i;

	if (c > 0xffff) {
		i = LX_FIND(ucs_nonbmp_ranges, c << 12);
		return i == ARRAY_SIZE(ucs_nonbmp_ranges) ? 1 : ucs_nonbmp_ranges[i].last >> 10 & 2;
	}
	i = LX_FIND(ucs_bmp_ranges, c);
	return i == ARRAY_SIZE(ucs_bmp_ranges) ? 1 :
	       (ucs_nonbmp_ranges[i / UCS_NONBMP_BMP_BITS].last >> i % UCS_NONBMP_BMP_BITS & 1) * 2;
}

static int lx_width(u32 c)
{
	if (c < 0x300)
		return 1;
	/* What most text is made of, before any table. */
	if (c - 0x4e00 < 0x5200 || c - 0xac00 < 0x2ba4 || c - 0x3041 < 0x56 || c - 0x309b < 0x65 ||
	    c - 0x3001 < 0x29 || c - 0xff01 < 0x60)
		return 2;
	if (c - 0x2500 < 0xfd || c - 0x2190 < 0x18a)
		return 1;
	return lx_table(c);
}
