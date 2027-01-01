/* SPDX-License-Identifier: GPL-2.0 */
/*
 * How many columns a character takes: 0, 1 or 2. The terminal, the shell's line
 * editor, vi and Lua's prompt all ask here. If two of them disagreed, the cursor
 * would stand beside the text. Needs u16, u32, ARRAY_SIZE and LX_WIDTHS, the name
 * of the kernel's table.
 */
struct ucs_interval16 { u16 first, last; };
struct ucs_interval32 { u32 first, last; };
#include LX_WIDTHS

#define LX_FIND(table, x) ({ \
	unsigned int lo = 0, hi = ARRAY_SIZE(table); \
	while (lo < hi) { \
		unsigned int mid = (lo + hi) / 2; \
		if ((x) > (table)[mid].last) lo = mid + 1; else hi = mid; \
	} \
	lo < ARRAY_SIZE(table) && (x) >= (table)[lo].first; })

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
	if (c > 0xffff)
		return LX_FIND(ucs_double_width_non_bmp_ranges, c) ? 2 : !LX_FIND(ucs_zero_width_non_bmp_ranges, c);
	return LX_FIND(ucs_double_width_bmp_ranges, c) ? 2 : !LX_FIND(ucs_zero_width_bmp_ranges, c);
}
