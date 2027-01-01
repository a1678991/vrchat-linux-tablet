/* SPDX-License-Identifier: GPL-2.0 */
/*
 * The F and D instructions with integers, for those the shader refuses: square
 * root, fused multiply-add, single precision, infinities, NaN, subnormals,
 * rounding other than to nearest. Plain C, so ../host/float.c runs the same
 * source against the processor of a PC.
 *
 * Exception flags are not raised, because the shader does not raise them either.
 */
typedef unsigned __int128 lx_u128;

struct lx_real {		/* m * 2^e, m has its top bit set. Or something special */
	enum { LX_ZERO, LX_FINITE, LX_INF, LX_NAN } kind;
	bool minus;
	int e;
	u64 m;
};

#define LX_NAN64	0x7ff8000000000000ull
#define LX_NAN32	0xffffffff7fc00000ull	/* a single lies in a box of ones */

static u64 lx_nan(bool twice)
{
	return twice ? LX_NAN64 : LX_NAN32;
}
static u64 lx_single(u64 r) /* a register as an operand: without its box it is a NaN */
{
	return r >> 32 == 0xffffffff ? r & 0xffffffff : 0x7fc00000;
}

static struct lx_real lx_open(u64 r, bool twice)
{
	struct lx_real x = {LX_FINITE};
	int e, all = twice ? 2047 : 255;

	if (twice) {
		x.minus = r >> 63;
		e = r >> 52 & 2047;
		x.m = r << 12;
	} else {
		r = lx_single(r);
		x.minus = r >> 31;
		e = r >> 23 & 255;
		x.m = r << 41;
	}
	if (e == all)
		x.kind = x.m ? LX_NAN : LX_INF;
	else if (!e && !x.m)
		x.kind = LX_ZERO;
	else {
		if (e)
			x.m = x.m >> 1 | 1ull << 63;
		else { /* subnormal */
			int up = __builtin_clzll(x.m);

			x.m <<= up;
			e = -up;
		}
		x.e = e - (twice ? 1023 : 127) - 63;
	}
	return x;
}

static bool lx_up(int mode, bool minus, bool odd, bool half, bool more)
{
	switch (mode) {
	case 0: return half && (more || odd);
	case 2: return minus && (half || more);
	case 3: return !minus && (half || more);
	case 4: return half;
	}
	return false;
}

/* m * 2^e, and a little more if "more" */
static u64 lx_close(bool minus, int e, lx_u128 m, bool more, bool twice, int mode)
{
	int digits = twice ? 53 : 24, least = twice ? -1022 : -126, all = twice ? 2047 : 255, up, drop;
	u64 kept = 0, sign = (u64)minus << (twice ? 63 : 31), out = 0;
	bool half = false;

	if (m) {
		up = (u64)(m >> 64) ? __builtin_clzll(m >> 64) : 64 + __builtin_clzll(m);
		m <<= up;
		e += 127 - up;
		drop = 128 - digits + (e < least ? least - e : 0);
		if (drop > 128)
			more = true;
		else {
			kept = drop < 128 ? m >> drop : 0;
			half = m >> (drop - 1) & 1;
			more |= (m & (((lx_u128)1 << (drop - 1)) - 1)) != 0;
		}
		kept += lx_up(mode, minus, kept & 1, half, more);
		/* The leading digit adds one to the exponent, and so does a carry out of the digits. */
		out = kept + (e < least ? 0 : (u64)(e - least) << (digits - 1));
		if (out >= (u64)all << (digits - 1)) {
			out = (u64)all << (digits - 1);
			if (mode == 1 || (mode == 2 && !minus) || (mode == 3 && minus))
				out--;
		}
	}
	return out | sign | (twice ? 0 : 0xffffffff00000000ull);
}

static u64 lx_special(bool minus, bool infinite, bool twice)
{
	u64 r = (u64)minus << (twice ? 63 : 31);

	if (infinite)
		r |= twice ? 2047ull << 52 : 255ull << 23;
	return r | (twice ? 0 : 0xffffffff00000000ull);
}

/* a * b + c, rounded once. a + c is a * 1 + c. */
static u64 lx_fused(struct lx_real a, struct lx_real b, struct lx_real c, bool twice, int mode)
{
	bool minus = a.minus ^ b.minus, more = false;
	lx_u128 p, q, small;
	int e, f, apart;

	if (a.kind == LX_NAN || b.kind == LX_NAN || c.kind == LX_NAN)
		return lx_nan(twice);
	if (a.kind == LX_INF || b.kind == LX_INF) {
		if (a.kind == LX_ZERO || b.kind == LX_ZERO || (c.kind == LX_INF && c.minus != minus))
			return lx_nan(twice);
		return lx_special(minus, true, twice);
	}
	if (c.kind == LX_INF)
		return lx_special(c.minus, true, twice);
	if (a.kind == LX_ZERO || b.kind == LX_ZERO) {
		if (c.kind == LX_ZERO)
			return lx_special(c.minus == minus ? minus : mode == 2, false, twice);
		return lx_close(c.minus, c.e, c.m, false, twice, mode);
	}
	p = (lx_u128)a.m * b.m;
	e = a.e + b.e;
	if (c.kind == LX_ZERO)
		return lx_close(minus, e, p, false, twice, mode);
	if (!(p >> 127)) {
		p <<= 1;
		e--;
	}
	q = (lx_u128)c.m << 64;
	f = c.e - 64;
	/* The larger one stays. Both end with zeros, so one step down loses nothing and makes room for a carry. */
	if (f > e || (f == e && q > p)) {
		small = p; p = q; q = small;
		apart = f - e;
		e = f;
		if (c.minus != minus) {
			minus = c.minus;
			c.minus = !minus;
		}
	} else
		apart = e - f;
	p >>= 1;
	q >>= 1;
	e++;
	if (apart > 127) {
		more = true;
		q = 0;
	} else if (apart) {
		more = (q & (((lx_u128)1 << apart) - 1)) != 0;
		q >>= apart;
	}
	if (c.minus == minus)
		p += q;
	else {
		p -= q;
		p -= more; /* and then a little is left over again */
		if (!p && !more)
			return lx_special(mode == 2, false, twice);
	}
	return lx_close(minus, e, p, more, twice, mode);
}

static u64 lx_divide(struct lx_real a, struct lx_real b, bool twice, int mode)
{
	bool minus = a.minus ^ b.minus;
	lx_u128 left = a.m, q = 0;
	int i;

	if (a.kind == LX_NAN || b.kind == LX_NAN || (a.kind == b.kind && a.kind != LX_FINITE))
		return lx_nan(twice);
	if (a.kind == LX_INF || b.kind == LX_ZERO)
		return lx_special(minus, true, twice);
	if (a.kind == LX_ZERO || b.kind == LX_INF)
		return lx_special(minus, false, twice);
	for (i = 0; i < 60; i++) {
		q <<= 1;
		if (left >= b.m) {
			left -= b.m;
			q |= 1;
		}
		left <<= 1;
	}
	return lx_close(minus, a.e - b.e - 59, q, left != 0, twice, mode);
}

static u64 lx_root(struct lx_real a, bool twice, int mode)
{
	lx_u128 left, root = 0, bit;

	if (a.kind == LX_ZERO)
		return lx_special(a.minus, false, twice);
	if (a.kind == LX_NAN || a.minus)
		return lx_nan(twice);
	if (a.kind == LX_INF)
		return lx_special(false, true, twice);
	left = (lx_u128)a.m << (a.e & 1 ? 63 : 64);
	for (bit = (lx_u128)1 << 126; bit; bit >>= 2)
		if (left >= root + bit) {
			left -= root + bit;
			root = (root >> 1) + bit;
		} else
			root >>= 1;
	return lx_close(false, (a.e - (a.e & 1 ? 63 : 64)) / 2, root, left != 0, twice, mode);
}

/* kind 0 w, 1 wu, 2 l, 3 lu. Too large becomes the largest, and so does a NaN. */
static u64 lx_whole(struct lx_real a, int kind, int mode)
{
	u64 most = kind == 0 ? 0x7fffffff : kind == 1 ? 0xffffffff : kind == 2 ? ~0ull >> 1 : ~0ull, v = 0, least = kind & 1 ? 0 : most + 1;
	bool half = false, more = false, large = a.kind == LX_INF || (a.kind == LX_FINITE && a.e > 0);

	if (a.kind == LX_NAN)
		a.minus = false, large = true;
	if (a.kind == LX_FINITE && !large) {
		if (a.e < -64)
			more = true;
		else {
			v = a.e == -64 ? 0 : a.m >> -a.e;
			half = a.e && (a.m >> (-a.e - 1) & 1);
			more = a.e && (a.m & ((1ull << (-a.e - 1)) - 1));
		}
		if (lx_up(mode, a.minus, v & 1, half, more))
			large = !++v;
	}
	if (large || v > (a.minus ? least : most))
		v = a.minus ? least : most;
	if (a.minus)
		v = -v;
	return kind < 2 ? (u64)(s64)(s32)v : v;
}

static bool lx_less(struct lx_real a, struct lx_real b, bool equal)
{
	int side;

	if (a.kind == LX_NAN || b.kind == LX_NAN)
		return false;
	if (a.kind == LX_ZERO && b.kind == LX_ZERO)
		return equal;
	if (a.kind == LX_ZERO)
		return !b.minus;
	if (b.kind == LX_ZERO)
		return a.minus;
	if (a.minus != b.minus)
		return a.minus;
	if (a.kind != b.kind)
		side = a.kind == LX_INF ? 1 : -1;
	else if (a.kind == LX_INF)
		side = 0;
	else
		side = a.e != b.e ? (a.e > b.e ? 1 : -1) : a.m != b.m ? (a.m > b.m ? 1 : -1) : 0;
	return side ? (side < 0) != a.minus : equal;
}

/*
 * One instruction of the opcodes OP-FP and F(N)MADD/SUB. f are the float
 * registers, x is integer register rs1. False: there is no such instruction.
 * *whole: the result belongs into an integer register.
 */
static bool lx_float(u32 ins, const u64 *f, u64 x, int frm, u64 *out, bool *whole)
{
	bool twice = ins >> 25 & 3, fused = (ins & 0x73) == 0x43;
	u64 ra = f[ins >> 15 & 31], rb = f[ins >> 20 & 31];
	unsigned int op = ins >> 27, k = ins >> 20 & 31, form = ins >> 12 & 7;
	int mode = form == 7 ? frm : form;
	struct lx_real a = lx_open(ra, twice), b = lx_open(rb, twice), one = {LX_FINITE, false, -63, 1ull << 63}, none = {LX_ZERO};

	*whole = false;
	if ((ins >> 25 & 3) > 1 || (!fused && (ins & 0x7f) != 0x53))
		return false;
	if ((fused || op < 4 || op == 11 || op == 8 || op == 24 || op == 26) && mode > 4)
		return false;
	if (fused) { /* fmadd, fmsub, fnmsub, fnmadd */
		struct lx_real c = lx_open(f[ins >> 27], twice);

		a.minus ^= ins >> 3 & 1;
		c.minus ^= ins >> 2 & 1;
		*out = lx_fused(a, b, c, twice, mode);
		return true;
	}
	switch (op) {
	case 1:
		b.minus = !b.minus;
		fallthrough;
	case 0:
		*out = lx_fused(a, one, b, twice, mode);
		return true;
	case 2:
		none.minus = a.minus ^ b.minus;
		*out = lx_fused(a, b, none, twice, mode);
		return true;
	case 3:
		*out = lx_divide(a, b, twice, mode);
		return true;
	case 11:
		*out = lx_root(a, twice, mode);
		return k == 0;
	case 4: { /* sign of the other, its opposite, or both together */
		u64 sign = twice ? 1ull << 63 : 1ull << 31;

		if (!twice)
			ra = lx_single(ra), rb = lx_single(rb);
		rb = form == 0 ? rb : form == 1 ? ~rb : ra ^ rb;
		*out = (ra & ~sign) | (rb & sign) | (twice ? 0 : 0xffffffff00000000ull);
		return form < 3;
	}
	case 5: { /* min, max */
		bool less = a.kind == LX_ZERO && b.kind == LX_ZERO ? a.minus && !b.minus : lx_less(a, b, false);

		if (a.kind == LX_NAN && b.kind == LX_NAN)
			*out = lx_nan(twice);
		else
			*out = a.kind == LX_NAN || (b.kind != LX_NAN && less != (form == 0)) ? rb : ra;
		return form < 2;
	}
	case 8: /* between single and double */
		a = lx_open(ra, k == 1);
		if (k > 1 || k == twice)
			return false;
		*out = a.kind == LX_NAN ? lx_nan(twice) : a.kind == LX_FINITE ? lx_close(a.minus, a.e, a.m, false, twice, mode) :
			lx_special(a.minus, a.kind == LX_INF, twice);
		return true;
	case 20:
		*whole = true;
		*out = form == 2 ? lx_less(a, b, true) && lx_less(b, a, true) : lx_less(a, b, form == 0);
		return form < 3;
	case 24:
		*whole = true;
		*out = lx_whole(a, k, mode);
		return k < 4;
	case 26: {
		bool minus = !(k & 1) && (s64)(k < 2 ? (u64)(s64)(s32)x : x) < 0;

		if (k < 2)
			x = k ? (u32)x : (u64)(s64)(s32)x;
		*out = lx_close(minus, 0, minus ? -x : x, false, twice, mode);
		return k < 4;
	}
	case 28:
		*whole = true;
		if (form == 0)
			*out = twice ? ra : (u64)(s64)(s32)ra;
		else { /* class */
			bool quiet = twice ? ra >> 51 & 1 : lx_single(ra) >> 22 & 1;
			bool small = a.kind == LX_FINITE && a.e + 63 < (twice ? -1022 : -126);

			*out = a.kind == LX_NAN ? (quiet ? 512 : 256) : a.kind == LX_INF ? (a.minus ? 1 : 128) :
				a.kind == LX_ZERO ? (a.minus ? 8 : 16) : small ? (a.minus ? 4 : 32) : (a.minus ? 2 : 64);
		}
		return form < 2 && k == 0;
	case 30:
		*out = twice ? x : x | 0xffffffff00000000ull;
		return form == 0 && k == 0;
	}
	return false;
}
