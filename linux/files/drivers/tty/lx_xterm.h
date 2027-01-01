/* SPDX-License-Identifier: GPL-2.0 */
/*
 * The terminal: a byte stream in xterm's language becomes cells at a fixed
 * place in memory. Plain C without calls to the outside except lx_answer(),
 * so ../host/fuzz.c runs the same source against libvterm.
 *
 * cell, 64 bits, one texel of guest RAM
 *    0..20  code point, 0 = nothing was printed here
 *   21      left half of a double-width character      22  right half
 *   23 bold  24 faint  25 italic  26 underline  27 blink  28 inverse
 *   29 invisible  30 struck through  31 not used
 *   32..47  foreground     48..63  background
 *           0 = default, 0x100 | index of the 256 colours, 0x8000 | RGB 5:5:5
 *
 * line, 64 bits. A row of the screen is one line, and lines are what scrolls.
 *    0..15  where its cells are: cell[128 * this]
 *   16..23  how many of them count. The rest of the row is empty
 *   24      the text goes on in the next row
 *   32..47  background of the rest
 *   48..63  stamp: head.serial (low half) of the last write that changed it
 *
 * Lines 0..447 are a ring. The main screen starts at head.base and the rows
 * before it are its history. Lines 448..511 are the alternate screen.
 */
#define LX_STRIDE	128
#define LX_MAIN		448
#define LX_ROWS		64
#define LX_LINES	(LX_MAIN + LX_ROWS)

#define LX_LEFT		(1u << 21)
#define LX_PAD		(1u << 22)
#define LX_BOLD		(1u << 23)
#define LX_FAINT	(1u << 24)
#define LX_ITALIC	(1u << 25)
#define LX_UNDER	(1u << 26)
#define LX_BLINK	(1u << 27)
#define LX_INVERSE	(1u << 28)
#define LX_HIDDEN	(1u << 29)
#define LX_STRIKE	(1u << 30)
#define LX_POINT	0x1fffffu
#define LX_BG(cell)	((cell) & 0xffff000000000000ull)
#define LX_WRAPPED	(1ull << 24)

/* head.modes. The world needs these to send the right bytes. */
enum {
	LX_CURSOR_KEYS	= 1 << 0,	/* ?1     arrows are ESC O A. The driver already does this */
	LX_KEYPAD	= 1 << 1,	/* ESC =  */
	LX_PASTE	= 1 << 2,	/* ?2004  wrap a paste in ESC [ 200 ~ and ESC [ 201 ~ */
	LX_MOUSE	= 1 << 3,	/* ?1000  press and release */
	LX_MOUSE_DRAG	= 1 << 4,	/* ?1002  and moves with a button down */
	LX_MOUSE_MOVE	= 1 << 5,	/* ?1003  and all moves */
	LX_MOUSE_SGR	= 1 << 6,	/* ?1006  ESC [ < b ; x ; y M or m */
	LX_FOCUS	= 1 << 7,	/* ?1004  ESC [ I and ESC [ O */
	LX_REVERSED	= 1 << 8,	/* ?5     the whole screen, a visual bell */
	LX_VISIBLE	= 1 << 9,	/* ?25    cursor */
	LX_ALTERNATE	= 1 << 10,	/* ?1049  rows are lines 448.. */
	LX_SYNC		= 1 << 11,	/* ?2026  a frame is half drawn */
	/* not interesting outside */
	LX_AUTOWRAP	= 1 << 16,
	LX_ORIGIN	= 1 << 17,
	LX_INSERT	= 1 << 18,
	LX_NEWLINE	= 1 << 19,
	LX_CURSOR_BLINK	= 1 << 20,
};

struct lx_head {
	u32 magic;		/* "LXT1" */
	u32 size;		/* columns | rows << 16 */
	u32 serial;		/* counts writes. Unequal: look again */
	u32 cursor;		/* column | row << 16. Whether visible: modes */
	u32 modes;
	u32 base;		/* line of the main screen's first row */
	u32 scrolled;		/* lines that left the main screen at the top, ever */
	u32 history;		/* how many of those are still there */
	u32 lflag;		/* c_lflag of the terminal */
	u32 shape;		/* cursor: 0 1 blinking block, 2 block, 3 4 underline, 5 6 bar */
	u32 bells;
	u32 titles;		/* counts changes of the title */
	u32 given, taken;	/* bytes of keys: from the world, by a program */
	u32 disk;		/* a question for the world, lx_disk.c */
	u32 spare[17];
	char title[128];	/* UTF-8, ends with a zero */
};

struct lx_saved {
	u64 pen;
	u8 x, y, g[2], gl;
	bool wrap, origin;
};

struct lx_term {
	struct lx_head *head;
	u64 *line, *cell;
	u64 pen;		/* attributes and colours, as in a cell */
	u32 modes, serial, base;
	u8 cols, rows, x, y, top, bottom;
	bool wrap;		/* the last column is written, the next character wraps */
	u8 g[2], gl;		/* '0' = line drawing */
	u8 state, need;		/* UTF-8 bytes still missing */
	u32 point, least, last;
	u8 private, middle, params;
	u16 param[16];
	u32 colons;		/* bit i: parameter i was preceded by a colon */
	u8 length;
	char text[128];		/* of an OSC or DCS string */
	u64 tabs[2];
	struct lx_saved saved[2];
};

/* Bytes for the program, as if typed. */
static void lx_answer(struct lx_term *t, const char *s, int n);

#include "lx_width.h"
struct ucs_recomposition { u16 base, mark, recomposed; };
#include LX_RECOMPOSE

static u32 lx_compose(u32 base, u32 mark)
{
	unsigned int lo = 0, hi = ARRAY_SIZE(ucs_recomposition_table);
	u32 key = base << 16 | mark;

	if (base > 0xffff || mark > 0xffff)
		return 0;
	while (lo < hi) {
		unsigned int mid = (lo + hi) / 2;
		u32 k = (u32)ucs_recomposition_table[mid].base << 16 | ucs_recomposition_table[mid].mark;

		if (k == key)
			return ucs_recomposition_table[mid].recomposed;
		if (k < key)
			lo = mid + 1;
		else
			hi = mid;
	}
	return 0;
}

/* ---- lines ---- */

static u64 *lx_line(const struct lx_term *t, unsigned int y)
{
	if (t->modes & LX_ALTERNATE)
		return t->line + LX_MAIN + y;
	y += t->base;
	return t->line + (y < LX_MAIN ? y : y - LX_MAIN);
}
static u64 *lx_cells(const struct lx_term *t, u64 line)
{
	return t->cell + (line & 0xffff) * LX_STRIDE;
}
static unsigned int lx_length(u64 line)
{
	return line >> 16 & 0xff;
}
static u64 lx_rest(u64 line) /* as an empty cell */
{
	return line >> 32 << 48;
}
static u64 lx_pack(const struct lx_term *t, u64 line, unsigned int length, u64 rest, u64 wrapped)
{
	return (line & 0xffff) | length << 16 | wrapped | rest >> 16 | (u64)t->serial << 48;
}

static void lx_fill(u64 *to, u64 v, unsigned int n)
{
	for (; n >= 4; n -= 4, to += 4)
		to[0] = v, to[1] = v, to[2] = v, to[3] = v;
	while (n--)
		*to++ = v;
}

/* An edge at x goes through a double-width character: both halves become empty. */
static void lx_split(u64 *cell, unsigned int length, unsigned int x)
{
	if (x < length && cell[x] & LX_PAD) {
		cell[x - 1] &= ~(u64)(LX_POINT | LX_LEFT);
		cell[x] &= ~(u64)LX_PAD;
	}
}

static void lx_clear_rows(struct lx_term *t, unsigned int from, unsigned int to)
{
	for (; from < to; from++) {
		u64 *line = lx_line(t, from);

		*line = lx_pack(t, *line, 0, LX_BG(t->pen), 0);
	}
}

/* Cells from..to-1 of row y become empty in the present background. */
static void lx_erase(struct lx_term *t, unsigned int y, unsigned int from, unsigned int to)
{
	u64 *line = lx_line(t, y), *cell = lx_cells(t, *line), bg = LX_BG(t->pen), rest = lx_rest(*line);
	unsigned int length = lx_length(*line);
	u64 wrapped = *line & LX_WRAPPED;

	if (to >= t->cols) {
		wrapped = 0;
		if (from < length)
			lx_split(cell, length, from);
		else if (rest == bg)
			from = length;
		else
			lx_fill(cell + length, rest, from - length);
		length = from;
		rest = bg;
	} else if (from < length || rest != bg) {
		if (to > length) {
			lx_fill(cell + length, rest, to - length);
			length = to;
		}
		lx_split(cell, length, from);
		lx_split(cell, length, to);
		lx_fill(cell + from, bg, to - from);
	}
	*line = lx_pack(t, *line, length, rest, wrapped);
}

/* Rows top..bottom go up by n, or down for a negative n, and leave empty rows. */
static void lx_rotate(struct lx_term *t, unsigned int top, unsigned int bottom, int n)
{
	unsigned int all = bottom - top + 1, i, up = n < 0 ? all + n : n;
	u64 was[LX_ROWS];

	for (i = 0; i < all; i++)
		was[i] = *lx_line(t, top + i);
	for (i = 0; i < all; i++) {
		unsigned int from = i + up;
		u64 line = was[from < all ? from : from - all];

		*lx_line(t, top + i) = (line & 0xffffffffffffull) | (u64)t->serial << 48;
	}
}

static void lx_up(struct lx_term *t, unsigned int top, unsigned int bottom, unsigned int n)
{
	if (n > bottom - top + 1)
		n = bottom - top + 1;
	if (!top && !(t->modes & LX_ALTERNATE)) {
		/* Move the screen over the ring. Rows below the region come back. */
		t->base += n;
		if (t->base >= LX_MAIN)
			t->base -= LX_MAIN;
		t->head->base = t->base;
		t->head->scrolled += n;
		t->head->history = min(t->head->history + n, (u32)(LX_MAIN - LX_ROWS));
		if (bottom < t->rows - 1u)
			lx_rotate(t, bottom + 1 - n, t->rows - 1, -(int)n);
	} else if (n <= bottom - top)
		lx_rotate(t, top, bottom, n);
	lx_clear_rows(t, bottom + 1 - n, bottom + 1);
}

static void lx_down(struct lx_term *t, unsigned int top, unsigned int bottom, unsigned int n)
{
	if (n > bottom - top + 1)
		n = bottom - top + 1;
	if (n <= bottom - top)
		lx_rotate(t, top, bottom, -(int)n);
	lx_clear_rows(t, top, top + n);
}

static void lx_feed(struct lx_term *t)
{
	if (t->y == t->bottom)
		lx_up(t, t->top, t->bottom, 1);
	else if (t->y < t->rows - 1)
		t->y++;
}

static void lx_insert(struct lx_term *t, unsigned int n)
{
	u64 *line = lx_line(t, t->y), *cell = lx_cells(t, *line), rest = lx_rest(*line), bg = LX_BG(t->pen);
	unsigned int length = lx_length(*line), x = t->x, room = t->cols - x;

	if (n > room)
		n = room;
	if (length > t->cols)
		length = t->cols;
	if (x >= length) {
		if (rest == bg)
			return;
		lx_fill(cell + length, rest, x - length);
		length = x;
	}
	lx_split(cell, length, x);
	if (length + n > t->cols) {
		lx_split(cell, length, t->cols - n);
		length = t->cols - n;
	}
	memmove(cell + x + n, cell + x, (length - x) * sizeof(*cell));
	lx_fill(cell + x, bg, n);
	*line = lx_pack(t, *line, length + n, rest, 0);
}

static void lx_delete(struct lx_term *t, unsigned int n)
{
	u64 *line = lx_line(t, t->y), *cell = lx_cells(t, *line), rest = lx_rest(*line), bg = LX_BG(t->pen);
	unsigned int length = lx_length(*line), x = t->x, room = t->cols - x;

	if (n > room)
		n = room;
	if (length > t->cols)
		length = t->cols;
	lx_split(cell, length, x);
	lx_split(cell, length, x + n);
	if (x + n < length) {
		memmove(cell + x, cell + x + n, (length - x - n) * sizeof(*cell));
		length -= n;
	} else if (x < length)
		length = x;
	if (rest != bg) {
		lx_fill(cell + length, rest, t->cols - n - length);
		length = t->cols - n;
	}
	*line = lx_pack(t, *line, length, bg, 0);
}

/* ---- printing ---- */

static void lx_wrap(struct lx_term *t)
{
	u64 *line = lx_line(t, t->y);

	*line |= LX_WRAPPED;
	t->x = 0;
	t->wrap = false;
	lx_feed(t);
}

/* Makes room for "width" cells at the cursor and returns the first. */
static u64 *lx_place(struct lx_term *t, unsigned int width)
{
	u64 *line, *cell;
	unsigned int length, x;

	if (t->wrap || t->x + width > t->cols) {
		if (t->modes & LX_AUTOWRAP)
			lx_wrap(t);
		else
			t->x = t->cols - width;
	}
	if (t->modes & LX_INSERT)
		lx_insert(t, width);
	x = t->x;
	line = lx_line(t, t->y);
	cell = lx_cells(t, *line);
	length = lx_length(*line);
	if (x > length)
		lx_fill(cell + length, lx_rest(*line), x - length);
	else if (x < length) {
		lx_split(cell, length, x);
		lx_split(cell, length, x + width);
	}
	*line = lx_pack(t, *line, max(length, x + width), lx_rest(*line), *line & LX_WRAPPED);
	x += width;
	if (x >= t->cols) {
		x = t->cols - 1;
		t->wrap = t->modes & LX_AUTOWRAP;
	}
	cell += t->x;
	t->x = x;
	return cell;
}

/* A combining mark: the character before it becomes the composed one, if there is one. */
static void lx_mark(struct lx_term *t, u32 mark)
{
	u64 *line = lx_line(t, t->y), *cell = lx_cells(t, *line);
	unsigned int x = t->x + t->wrap;
	u32 made;

	if (!x || x > lx_length(*line))
		return;
	x--;
	if (cell[x] & LX_PAD)
		x--;
	made = lx_compose(cell[x] & LX_POINT, mark);
	if (made) {
		cell[x] = (cell[x] & ~(u64)LX_POINT) | made;
		*line = (*line & 0xffffffffffffull) | (u64)t->serial << 48;
	}
}

static void lx_put(struct lx_term *t, u32 c)
{
	static const u16 lines[] = { /* _ to ~ of the line drawing set */
		0x00a0, 0x25c6, 0x2592, 0x2409, 0x240c, 0x240d, 0x240a, 0x00b0, 0x00b1, 0x2424, 0x240b,
		0x2518, 0x2510, 0x250c, 0x2514, 0x253c, 0x23ba, 0x23bb, 0x2500, 0x23bc, 0x23bd, 0x251c,
		0x2524, 0x2534, 0x252c, 0x2502, 0x2264, 0x2265, 0x03c0, 0x2260, 0x00a3, 0x00b7,
	};
	int width;
	u64 *cell;

	if (t->g[t->gl] == '0' && c - 0x5f < ARRAY_SIZE(lines))
		c = lines[c - 0x5f];
	width = lx_width(c);
	if (!width) {
		lx_mark(t, c);
		return;
	}
	t->last = c;
	cell = lx_place(t, width);
	if (width == 2) {
		cell[0] = t->pen | c | LX_LEFT;
		cell[1] = t->pen | LX_PAD;
	} else
		cell[0] = t->pen | c;
}

/* A run of ASCII on one row, which is nearly everything. Returns how many bytes it took. */
static noinline int lx_ascii(struct lx_term *t, const u8 *p, int n)
{
	u64 pen = t->pen, *cell, *line;
	unsigned int x = t->x, room = t->cols - x, length;
	const u8 *from = p, *end;

	if (t->modes & LX_INSERT || t->g[t->gl] == '0')
		return 0;
	if (t->wrap) {
		lx_wrap(t);
		x = 0;
		room = t->cols;
	}
	line = lx_line(t, t->y);
	cell = lx_cells(t, *line);
	length = lx_length(*line);
	if (x > length)
		lx_fill(cell + length, lx_rest(*line), x - length);
	else if (x < length)
		lx_split(cell, length, x);
	cell += x;
	end = p + (room < n ? room : n);
	do {
		u32 c = *p;

		if (c - 0x20 >= 0x5f)
			break;
		*cell++ = pen | c;
	} while (++p < end);
	n = p - from;
	x += n;
	if (x < length)
		*cell &= ~(u64)LX_PAD; /* its left half is gone */
	else
		length = x;
	t->last = p[-1];
	*line = lx_pack(t, *line, length, lx_rest(*line), *line & LX_WRAPPED);
	if (x == t->cols) {
		x--;
		t->wrap = t->modes & LX_AUTOWRAP;
	}
	t->x = x;
	return n;
}

/*
 * Runs of ordinary text on one row: ASCII, accented Latin letters, kana, CJK,
 * Hangul and box lines. Only the two ends of a run can cut a double-width
 * character in half. Returns how many bytes it took.
 */
static noinline int lx_text(struct lx_term *t, const u8 *p, int n)
{
	const u8 *from = p, *end = p + n;
	unsigned int x = t->x, length;
	u64 pen = t->pen, *line, *cell, *stop;
	u32 c = *p;

	if (c - 0x20 >= 0x5f && c < 0xc3)
		return 0;
	if (t->modes & LX_INSERT || t->g[t->gl] == '0')
		return 0;
	if (t->wrap) {
		if (c >= 0x80) /* perhaps a combining mark */
			return 0;
		lx_wrap(t);
		x = 0;
	}
	line = lx_line(t, t->y);
	cell = lx_cells(t, *line);
	length = lx_length(*line);
	if (x > length)
		lx_fill(cell + length, lx_rest(*line), x - length);
	else
		lx_split(cell, length, x);
	stop = cell + t->cols;
	cell += x;
	while (p < end && cell < stop) {
		c = *p;
		if (c - 0x20 < 0x5f) {
			do {
				*cell++ = pen | c;
				if (++p == end || cell == stop)
					break;
				c = *p;
			} while (c - 0x20 < 0x5f);
			continue;
		}
		if (c - 0xe2 < 14 && end - p > 2 && (p[1] & 0xc0) == 0x80 && (p[2] & 0xc0) == 0x80) {
			c = (c & 15) << 12 | (p[1] & 63) << 6 | (p[2] & 63);
			if (c - 0x4e00 < 0x5200 || c - 0x3041 < 0x56 || c - 0x309b < 0x65 || c - 0x3001 < 0x29 ||
			    c - 0xac00 < 0x2ba4 || c - 0xff01 < 0x60) {
				if (cell + 1 == stop)
					break;
				cell[0] = pen | c | LX_LEFT;
				cell[1] = pen | LX_PAD;
				cell += 2;
			} else if (c - 0x2500 < 0xfd || c - 0x2190 < 0x18a)
				*cell++ = pen | c;
			else
				break;
			p += 3;
			continue;
		}
		if (c - 0xc3 < 9 && end - p > 1 && (p[1] & 0xc0) == 0x80) {
			c = (c & 31) << 6 | (p[1] & 63);
			*cell++ = pen | c;
			p += 2;
			continue;
		}
		break;
	}
	if (p == from)
		return 0;
	t->last = cell[-1] & LX_PAD ? cell[-2] & LX_POINT : cell[-1] & LX_POINT;
	x = t->cols - (stop - cell);
	if (x < length)
		*cell &= ~(u64)LX_PAD;
	*line = lx_pack(t, *line, max(length, x), lx_rest(*line), *line & LX_WRAPPED);
	if (x == t->cols) {
		x--;
		t->wrap = t->modes & LX_AUTOWRAP;
	}
	t->x = x;
	return p - from;
}

/* ---- control sequences ---- */

static void lx_to(struct lx_term *t, int x, int y)
{
	int top = t->modes & LX_ORIGIN ? t->top : 0, bottom = t->modes & LX_ORIGIN ? t->bottom : t->rows - 1;

	t->x = clamp(x, 0, t->cols - 1);
	t->y = clamp(y, top, bottom);
	t->wrap = false;
}

static void lx_tab(struct lx_term *t, int n)
{
	int x = t->x;

	for (; n > 0 && x < t->cols - 1; n--)
		while (++x < t->cols - 1 && !(t->tabs[x >> 6] >> (x & 63) & 1))
			;
	for (; n < 0 && x > 0; n++)
		while (--x > 0 && !(t->tabs[x >> 6] >> (x & 63) & 1))
			;
	t->x = x;
}

static void lx_save(struct lx_term *t)
{
	t->saved[!!(t->modes & LX_ALTERNATE)] = (struct lx_saved){
		.pen = t->pen, .x = t->x, .y = t->y, .g = { t->g[0], t->g[1] }, .gl = t->gl,
		.wrap = t->wrap, .origin = t->modes & LX_ORIGIN,
	};
}

static void lx_restore(struct lx_term *t)
{
	const struct lx_saved *s = &t->saved[!!(t->modes & LX_ALTERNATE)];

	t->pen = s->pen;
	t->g[0] = s->g[0];
	t->g[1] = s->g[1];
	t->gl = s->gl;
	t->modes = (t->modes & ~LX_ORIGIN) | (s->origin ? LX_ORIGIN : 0);
	lx_to(t, s->x, s->y);
	t->wrap = s->wrap && t->x == t->cols - 1;
}

static void lx_alternate(struct lx_term *t, bool on)
{
	t->modes = on ? t->modes | LX_ALTERNATE : t->modes & ~LX_ALTERNATE;
}

static void lx_soft_reset(struct lx_term *t)
{
	int i;

	t->pen = 0;
	t->modes = (t->modes & (LX_ALTERNATE | LX_CURSOR_BLINK | LX_PASTE | LX_MOUSE | LX_MOUSE_DRAG | LX_MOUSE_MOVE |
		   LX_MOUSE_SGR | LX_FOCUS)) | LX_VISIBLE | LX_AUTOWRAP;
	t->top = 0;
	t->bottom = t->rows - 1;
	t->g[0] = t->g[1] = 'B';
	t->gl = 0;
	t->wrap = false;
	for (i = 0; i < 2; i++)
		t->saved[i] = (struct lx_saved){ .g = { 'B', 'B' } };
}

static void lx_reset(struct lx_term *t)
{
	lx_soft_reset(t);
	t->x = t->y = 0;
	t->state = 0;
	t->need = 0;
	t->last = 0;
	t->head->shape = 0;
	t->tabs[0] = t->tabs[1] = 0x0101010101010101ull;
	t->modes = LX_ALTERNATE;
	lx_clear_rows(t, 0, LX_ROWS);
	t->modes = LX_VISIBLE | LX_AUTOWRAP;
	lx_clear_rows(t, 0, LX_MAIN);
	t->head->history = 0;
}

/* The first time: every line gets its cells. */
static void lx_begin(struct lx_term *t, struct lx_head *head, u64 *line, u64 *cell, int cols, int rows)
{
	int i;

	t->head = head;
	t->line = line;
	t->cell = cell;
	t->cols = cols;
	t->rows = rows;
	for (i = 0; i < LX_LINES; i++)
		line[i] = i;
	lx_reset(t);
	head->size = cols | rows << 16;
	head->modes = t->modes;
	head->magic = 0x3154584c;
}

static void lx_size(struct lx_term *t, int cols, int rows)
{
	bool whole = t->top == 0 && t->bottom == t->rows - 1;
	u32 now = t->modes;
	int over = t->y - (rows - 1), i;

	t->serial++;
	/* Rows that come back into view at the bottom may hold old text. */
	for (i = 0; i < 2; i++) {
		t->modes = i ? now | LX_ALTERNATE : now & ~LX_ALTERNATE;
		if (rows > t->rows)
			lx_clear_rows(t, t->rows, rows);
	}
	t->modes = now;
	/* A new right edge goes through characters. Longer rows keep their text for a wider screen. */
	for (i = 0; i < LX_LINES; i++)
		lx_split(lx_cells(t, t->line[i]), lx_length(t->line[i]), cols);
	if (over > 0) { /* keep the row of the cursor */
		lx_up(t, 0, t->rows - 1, over);
		t->y -= over;
	}
	t->cols = cols;
	t->rows = rows;
	if (whole || t->bottom >= rows) {
		t->top = 0;
		t->bottom = rows - 1;
	}
	t->x = min_t(int, t->x, cols - 1);
	t->wrap = false;
	t->head->size = cols | rows << 16;
	t->head->cursor = t->x | t->y << 16;
	t->head->serial = t->serial;
}

static u32 lx_parameter(const struct lx_term *t, unsigned int i, u32 otherwise)
{
	return i < t->params && t->param[i] ? t->param[i] : otherwise;
}

/* 38, 48 and 58, with ; or with : between the numbers. Returns the last one used. */
static unsigned int lx_colour(const struct lx_term *t, unsigned int i, u32 *colour)
{
	unsigned int kind = i + 1 < t->params ? t->param[i + 1] : 0, end = i + 1;
	const u16 *p;

	*colour = 0;
	if (t->colons >> (i + 1) & 1) { /* everything up to the next semicolon belongs to it */
		while (end + 1 < t->params && t->colons >> (end + 1) & 1)
			end++;
		p = t->param + end - (kind == 2 ? 2 : 0); /* 2:r:g:b and 2:space:r:g:b */
		if (kind == 2 && end - i < 4)
			return end;
	} else {
		end = i + (kind == 2 ? 4 : kind == 5 ? 2 : 1);
		p = t->param + i + 2;
		if (end >= t->params)
			return t->params;
	}
	if (kind == 5 && *p < 256)
		*colour = 0x100 | *p;
	else if (kind == 2)
		*colour = 0x8000 | min_t(u32, p[0], 255) >> 3 << 10 | min_t(u32, p[1], 255) >> 3 << 5 | min_t(u32, p[2], 255) >> 3;
	return end;
}

static void lx_sgr(struct lx_term *t)
{
	static const u32 on[10] = { 0, LX_BOLD, LX_FAINT, LX_ITALIC, LX_UNDER, LX_BLINK, LX_BLINK, LX_INVERSE, LX_HIDDEN, LX_STRIKE };
	static const u32 off[10] = { 0, 0, LX_BOLD | LX_FAINT, LX_ITALIC, LX_UNDER, LX_BLINK, 0, LX_INVERSE, LX_HIDDEN, LX_STRIKE };
	u64 pen = t->pen;
	u32 fg = pen >> 32 & 0xffff, bg = pen >> 48, attributes = pen, colour;
	unsigned int i;

	for (i = 0; i < t->params; i++) {
		u32 p = t->param[i];

		if (p == 4 && i + 1 < t->params && t->colons >> (i + 1) & 1) { /* 4:0 to 4:5 */
			i++;
			attributes = t->param[i] ? attributes | LX_UNDER : attributes & ~LX_UNDER;
		} else if (!p)
			attributes = fg = bg = 0;
		else if (p < 10)
			attributes |= on[p];
		else if (p == 21)
			attributes |= LX_UNDER;
		else if (p - 20 < 10)
			attributes &= ~off[p - 20];
		else if (p == 38 || p == 48 || p == 58) {
			i = lx_colour(t, i, &colour);
			if (p == 38 && colour)
				fg = colour;
			else if (p == 48 && colour)
				bg = colour;
		} else if (p - 30 < 8)
			fg = 0x100 | (p - 30);
		else if (p == 39)
			fg = 0;
		else if (p - 40 < 8)
			bg = 0x100 | (p - 40);
		else if (p == 49)
			bg = 0;
		else if (p - 90 < 8)
			fg = 0x108 | (p - 90);
		else if (p - 100 < 8)
			bg = 0x108 | (p - 100);
	}
	t->pen = attributes | (u64)fg << 32 | (u64)bg << 48;
}

static u32 lx_mode_bit(u32 number)
{
	switch (number) {
	case 1: return LX_CURSOR_KEYS;
	case 5: return LX_REVERSED;
	case 6: return LX_ORIGIN;
	case 7: return LX_AUTOWRAP;
	case 12: return LX_CURSOR_BLINK;
	case 25: return LX_VISIBLE;
	case 47: case 1047: case 1049: return LX_ALTERNATE;
	case 66: return LX_KEYPAD;
	case 1000: return LX_MOUSE;
	case 1002: return LX_MOUSE_DRAG;
	case 1003: return LX_MOUSE_MOVE;
	case 1004: return LX_FOCUS;
	case 1006: return LX_MOUSE_SGR;
	case 2004: return LX_PASTE;
	case 2026: return LX_SYNC;
	}
	return 0;
}

static void lx_mode(struct lx_term *t, bool on)
{
	unsigned int i;

	for (i = 0; i < t->params; i++) {
		u32 p = t->param[i], bit;

		if (!t->private) {
			bit = p == 4 ? LX_INSERT : p == 20 ? LX_NEWLINE : 0;
			t->modes = on ? t->modes | bit : t->modes & ~bit;
			continue;
		}
		if (t->private != '?')
			return;
		if (p == 1048 || (p == 1049 && on)) {
			if (on)
				lx_save(t);
			else
				lx_restore(t);
		}
		bit = lx_mode_bit(p);
		if (bit == LX_ALTERNATE) {
			bool was = t->modes & LX_ALTERNATE;

			if (p == 1047 && !on && was)
				lx_clear_rows(t, 0, t->rows);
			lx_alternate(t, on);
			if (p == 1049 && on)
				lx_clear_rows(t, 0, t->rows);
			if (p == 1049 && !on)
				lx_restore(t);
			continue;
		}
		t->modes = on ? t->modes | bit : t->modes & ~bit;
		if (bit == LX_ORIGIN)
			lx_to(t, 0, on ? t->top : 0);
		if (bit == LX_AUTOWRAP && !on)
			t->wrap = false;
	}
}

static void lx_reply(struct lx_term *t, const char *format, u32 a, u32 b)
{
	char s[40];

	lx_answer(t, s, snprintf(s, sizeof(s), format, a, b));
}

static void lx_csi(struct lx_term *t, u8 final)
{
	u32 n = lx_parameter(t, 0, 1);
	int origin = t->modes & LX_ORIGIN ? t->top : 0, y;
	u32 bit;

	if (t->middle) {
		if (t->middle == ' ' && final == 'q' && t->param[0] < 7)
			t->head->shape = t->param[0];
		else if (t->middle == '!' && final == 'p')
			lx_soft_reset(t);
		else if (t->middle == '$' && final == 'p') { /* DECRQM */
			bit = t->private ? lx_mode_bit(t->param[0]) : t->param[0] == 4 ? LX_INSERT : t->param[0] == 20 ? LX_NEWLINE : 0;
			lx_reply(t, t->private ? "\033[?%u;%u$y" : "\033[%u;%u$y", t->param[0], !bit ? 0 : t->modes & bit ? 1 : 2);
		}
		return;
	}
	if (t->private) {
		if (final == 'h' || final == 'l')
			lx_mode(t, final == 'h');
		else if (t->private == '>' && final == 'c')
			lx_reply(t, "\033[>0;100;0c", 0, 0); /* what libvterm says it is */
		else if (t->private == '>' && final == 'q')
			lx_reply(t, "\033P>|chill(1)\033\\", 0, 0);
		else if (t->private == '=' && final == 'c')
			lx_reply(t, "\033P!|00000000\033\\", 0, 0);
		else if (t->private == '?' && final == 'n' && t->param[0] == 6)
			lx_reply(t, "\033[?%u;%uR", t->y - origin + 1, t->x + 1);
		if (t->private != '?' || (final != 'J' && final != 'K'))
			return;
	}
	switch (final) {
	case '@':
		lx_insert(t, n);
		t->wrap = false;
		break;
	case 'A':
		y = t->y >= t->top ? t->top : 0;
		t->y = max_t(int, t->y - (int)n, y);
		t->wrap = false;
		break;
	case 'B':
	case 'e':
		y = t->y <= t->bottom ? t->bottom : t->rows - 1;
		t->y = min_t(int, t->y + (int)n, y);
		t->wrap = false;
		break;
	case 'C':
	case 'a':
		lx_to(t, t->x + n, t->y);
		break;
	case 'D':
		lx_to(t, t->x - (int)n, t->y);
		break;
	case 'E':
		t->x = 0;
		y = t->y <= t->bottom ? t->bottom : t->rows - 1;
		t->y = min_t(int, t->y + (int)n, y);
		t->wrap = false;
		break;
	case 'F':
		t->x = 0;
		y = t->y >= t->top ? t->top : 0;
		t->y = max_t(int, t->y - (int)n, y);
		t->wrap = false;
		break;
	case 'G':
	case '`':
		lx_to(t, n - 1, t->y);
		break;
	case 'H':
	case 'f':
		lx_to(t, lx_parameter(t, 1, 1) - 1, origin + n - 1);
		break;
	case 'I':
		lx_tab(t, n);
		break;
	case 'J':
		n = t->param[0];
		if (n == 0) {
			lx_erase(t, t->y, t->x, t->cols);
			lx_clear_rows(t, t->y + 1, t->rows);
		} else if (n == 1) {
			lx_clear_rows(t, 0, t->y);
			lx_erase(t, t->y, 0, t->x + 1);
		} else if (n == 2)
			lx_clear_rows(t, 0, t->rows);
		else if (n == 3)
			t->head->history = 0;
		t->wrap = false;
		break;
	case 'K':
		n = t->param[0];
		if (n < 3)
			lx_erase(t, t->y, n ? 0 : t->x, n == 1 ? t->x + 1 : t->cols);
		t->wrap = false;
		break;
	case 'L':
	case 'M':
		if (t->y < t->top || t->y > t->bottom)
			break;
		if (final == 'L')
			lx_down(t, t->y, t->bottom, n);
		else if (t->y) /* no history for deleted rows */
			lx_up(t, t->y, t->bottom, n);
		else {
			n = min_t(u32, n, t->bottom + 1);
			lx_rotate(t, 0, t->bottom, n);
			lx_clear_rows(t, t->bottom + 1 - n, t->bottom + 1);
		}
		t->x = 0;
		t->wrap = false;
		break;
	case 'P':
		lx_delete(t, n);
		t->wrap = false;
		break;
	case 'S':
		lx_up(t, t->top, t->bottom, n);
		break;
	case 'T':
		if (t->params <= 1)
			lx_down(t, t->top, t->bottom, n);
		break;
	case 'X':
		lx_erase(t, t->y, t->x, min_t(u32, t->x + n, t->cols));
		t->wrap = false;
		break;
	case 'Z':
		lx_tab(t, -(int)n);
		t->wrap = false;
		break;
	case 'b':
		for (n = min_t(u32, n, t->cols * t->rows); n && t->last; n--)
			lx_put(t, t->last);
		break;
	case 'c':
		if (!t->param[0])
			lx_reply(t, "\033[?62;22c", 0, 0);
		break;
	case 'd':
		lx_to(t, t->x, origin + n - 1);
		break;
	case 'g':
		if (!t->param[0])
			t->tabs[t->x >> 6] &= ~(1ull << (t->x & 63));
		else if (t->param[0] == 3)
			t->tabs[0] = t->tabs[1] = 0;
		break;
	case 'h':
	case 'l':
		lx_mode(t, final == 'h');
		break;
	case 'm':
		lx_sgr(t);
		break;
	case 'n':
		if (t->param[0] == 5)
			lx_reply(t, "\033[0n", 0, 0);
		else if (t->param[0] == 6)
			lx_reply(t, "\033[%u;%uR", t->y - origin + 1, t->x + 1);
		break;
	case 'r': {
		u32 bottom = min_t(u32, lx_parameter(t, 1, t->rows), t->rows);

		if (n < bottom) {
			t->top = n - 1;
			t->bottom = bottom - 1;
			lx_to(t, 0, t->modes & LX_ORIGIN ? t->top : 0);
		}
		break;
	}
	case 's':
		lx_save(t);
		break;
	case 't':
		if (t->param[0] == 18)
			lx_reply(t, "\033[8;%u;%ut", t->rows, t->cols);
		break;
	case 'u':
		lx_restore(t);
		break;
	}
}

static void lx_escape(struct lx_term *t, u8 c)
{
	if (t->middle) {
		if (t->middle == '(' || t->middle == ')')
			t->g[t->middle == ')'] = c;
		else if (t->middle == '#' && c == '8') {
			unsigned int y;

			t->top = 0;
			t->bottom = t->rows - 1;
			for (y = 0; y < t->rows; y++) {
				u64 *line = lx_line(t, y);

				lx_fill(lx_cells(t, *line), 'E', t->cols);
				*line = lx_pack(t, *line, t->cols, 0, 0);
			}
			lx_to(t, 0, 0);
		}
		return;
	}
	switch (c) {
	case '7':
		lx_save(t);
		break;
	case '8':
		lx_restore(t);
		break;
	case '=':
		t->modes |= LX_KEYPAD;
		break;
	case '>':
		t->modes &= ~LX_KEYPAD;
		break;
	case 'D':
		lx_feed(t);
		t->wrap = false;
		break;
	case 'E':
		t->x = 0;
		lx_feed(t);
		t->wrap = false;
		break;
	case 'H':
		t->tabs[t->x >> 6] |= 1ull << (t->x & 63);
		break;
	case 'M':
		if (t->y == t->top)
			lx_down(t, t->top, t->bottom, 1);
		else if (t->y)
			t->y--;
		t->wrap = false;
		break;
	case 'Z':
		lx_reply(t, "\033[?62;22c", 0, 0);
		break;
	case 'c':
		lx_reset(t);
		break;
	}
}

/* An OSC or DCS string is complete. private is ']' or 'P'. */
static void lx_string(struct lx_term *t)
{
	const char *s = t->text;

	t->text[t->length] = 0;
	if (t->private == 'P') {
		if (s[0] == '$' && s[1] == 'q') /* DECRQSS: not here */
			lx_reply(t, "\033P0$r\033\\", 0, 0);
		else if (s[0] == '+' && s[1] == 'q') /* XTGETTCAP: use terminfo */
			lx_reply(t, "\033P0+r\033\\", 0, 0);
		return;
	}
	if ((s[0] == '0' || s[0] == '2') && s[1] == ';') {
		memcpy(t->head->title, s + 2, t->length - 1);
		t->head->titles++;
	} else if (s[0] == '1' && s[1] >= '0' && s[1] <= '2' && s[2] == ';' && s[3] == '?') /* 10 to 12: colours */
		lx_reply(t, s[1] == '1' ? "\033]11;rgb:1010/1212/1616\033\\" : "\033]1%u;rgb:e6e6/e6e6/e6e6\033\\", s[1] - '0', 0);
}

enum { LX_GROUND, LX_ESC, LX_CSI, LX_CSI_BAD, LX_STRING, LX_STRING_ESC, LX_SKIP, LX_SKIP_ESC };

static void lx_control(struct lx_term *t, u8 c, bool cooked)
{
	switch (c) {
	case 7:
		t->head->bells++;
		break;
	case 8:
		if (t->x)
			t->x--;
		t->wrap = false;
		break;
	case 9:
		lx_tab(t, 1);
		break;
	case 10:
	case 11:
	case 12:
		if ((cooked && c == 10) || t->modes & LX_NEWLINE)
			t->x = 0;
		lx_feed(t);
		t->wrap = false;
		break;
	case 13:
		t->x = 0;
		t->wrap = false;
		break;
	case 14:
	case 15:
		t->gl = c == 14;
		break;
	}
}

static noinline void lx_byte(struct lx_term *t, u8 c, bool cooked)
{
	if (t->state == LX_GROUND && c >= 0x80) { /* UTF-8 */
		if (t->need && (c & 0xc0) == 0x80) {
			t->point = t->point << 6 | (c & 63);
			if (--t->need)
				return;
			if (t->point < t->least || t->point > 0x10ffff || t->point - 0xd800 < 0x800)
				t->point = 0xfffd;
			if (t->point >= 0xa0) /* no C1 controls */
				lx_put(t, t->point);
			return;
		}
		if (t->need)
			lx_put(t, 0xfffd);
		t->need = c - 0xc2 < 0x1e ? 1 : c >> 4 == 14 ? 2 : c - 0xf0 < 5 ? 3 : 0;
		t->point = c & (0x3f >> t->need);
		t->least = t->need == 1 ? 0x80 : t->need == 2 ? 0x800 : 0x10000;
		if (!t->need)
			lx_put(t, 0xfffd);
		return;
	}
	if (t->need) {
		t->need = 0;
		lx_put(t, 0xfffd);
	}
	if (t->state >= LX_STRING) {
		bool skip = t->state >= LX_SKIP;

		if (t->state == LX_STRING_ESC || t->state == LX_SKIP_ESC) {
			if (!skip)
				lx_string(t);
			t->state = LX_GROUND;
			if (c == '\\')
				return;
			t->state = LX_ESC; /* the escape began something else */
			t->middle = 0;
		} else if (c == 27) {
			t->state = skip ? LX_SKIP_ESC : LX_STRING_ESC;
			return;
		} else if (c == 7 || c == 24 || c == 26) {
			if (c == 7 && !skip)
				lx_string(t);
			t->state = LX_GROUND;
			return;
		} else {
			if (c >= 32 && t->length < sizeof(t->text) - 1)
				t->text[t->length++] = c;
			return;
		}
	}
	if (c < 32) {
		if (c == 27) {
			t->state = LX_ESC;
			t->middle = 0;
		} else if (c == 24 || c == 26)
			t->state = LX_GROUND;
		else
			lx_control(t, c, cooked);
		return;
	}
	switch (t->state) {
	case LX_GROUND:
		if (c != 127)
			lx_put(t, c);
		break;
	case LX_ESC:
		if (c < 0x30) {
			t->middle = c;
			break;
		}
		t->state = LX_GROUND;
		if (t->middle)
			lx_escape(t, c);
		else if (c == '[') {
			t->state = LX_CSI;
			t->private = 0;
			t->params = 0;
			t->colons = 0;
			t->param[0] = 0;
		} else if (c == ']' || c == 'P') {
			t->state = LX_STRING;
			t->private = c;
			t->length = 0;
		} else if (c == 'X' || c == '^' || c == '_')
			t->state = LX_SKIP;
		else
			lx_escape(t, c);
		break;
	case LX_CSI:
		if (c - '0' < 10u) {
			u32 n;

			if (!t->params)
				t->params = 1;
			n = t->param[t->params - 1] * 10 + c - '0';
			t->param[t->params - 1] = min_t(u32, n, 9999);
		} else if (c == ';' || c == ':') {
			if (!t->params)
				t->params = 1;
			if (t->params == ARRAY_SIZE(t->param)) {
				t->state = LX_CSI_BAD; /* what came so far is not used either */
				break;
			}
			t->colons |= (u32)(c == ':') << t->params;
			t->param[t->params++] = 0;
		} else if (c >= 0x3c && c < 0x40) {
			if (t->params || t->private)
				t->state = LX_CSI_BAD;
			t->private = c;
		} else if (c < 0x30)
			t->middle = c;
		else {
			t->state = LX_GROUND;
			if (c == 127)
				break;
			if (!t->params)
				t->params = 1;
			lx_csi(t, c);
		}
		break;
	case LX_CSI_BAD:
		if (c >= 0x40)
			t->state = LX_GROUND;
		break;
	}
}

/* ESC [ and numbers with ; between them, as nearly every sequence is. Returns how many bytes it took. */
static noinline int lx_sequence(struct lx_term *t, const u8 *p, int n)
{
	const u8 *from = p, *end = p + n;
	unsigned int params = 1, number = 0, digits = 0;
	u32 c;

	if (n < 3 || p[1] != '[')
		return 0;
	for (p += 2; p < end; p++) {
		c = *p;
		if (c - '0' < 10) {
			number = number * 10 + c - '0';
			digits++;
		} else if (c == ';' && params < 8) {
			t->param[params++ - 1] = min_t(u32, number, 9999);
			number = 0;
		} else
			break;
	}
	if (p == end || c - 0x40 >= 0x3f || digits > 9)
		return 0; /* the long way */
	t->param[params - 1] = min_t(u32, number, 9999);
	t->params = params;
	t->private = t->middle = 0;
	t->colons = 0;
	if (c == 'm')
		lx_sgr(t);
	else
		lx_csi(t, c);
	return p + 1 - from;
}

static void lx_write(struct lx_term *t, const u8 *p, int n, bool cooked)
{
	t->serial++;
	while (n > 0) {
		int k;

		if (t->state == LX_GROUND && !t->need) {
			if (*p - 0x20u < 0x5f) {
				k = lx_ascii(t, p, n);
				p += k;
				n -= k;
				if (n <= 0)
					break;
			}
			if (*p >= 0xc3) {
				k = lx_text(t, p, n);
				p += k;
				n -= k;
				if (n <= 0)
					break;
			}
			if (*p == '\n') { /* as in lx_control() */
				if (cooked)
					t->x = 0;
				lx_feed(t);
				t->wrap = false;
				if (t->modes & LX_NEWLINE)
					t->x = 0;
				p++;
				n--;
				continue;
			}
			if (*p == 27) {
				k = lx_sequence(t, p, n);
				p += k;
				n -= k;
				if (k)
					continue;
			}
		}
		lx_byte(t, *p++, cooked);
		n--;
	}
	t->head->cursor = t->x | t->y << 16;
	t->head->modes = t->modes;
	t->head->serial = t->serial;
}
