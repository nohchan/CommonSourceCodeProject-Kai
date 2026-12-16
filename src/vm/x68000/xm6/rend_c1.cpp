#include "os.h"
#include "xm6.h"
#include "rend_asm.h"

#define REND_COLOR0 0x80000000
#define REND_EX_PRIO 0x40000000

extern "C" {

BOOL IsCMOV(void)
{
	return FALSE;
}

void RendTextMem(const BYTE *tvrm, BOOL *flag, BYTE *buf)
{
	const BYTE *p0 = tvrm;
	const BYTE *p1 = tvrm + 0x20000;
	const BYTE *p2 = tvrm + 0x40000;
	const BYTE *p3 = tvrm + 0x60000;

	for (int blk = 0; blk < 32; blk++) {
		if (!flag[blk]) continue;
		int base_byte = blk * 4;
		int base_dot  = blk * 32;
		for (int b = 0; b < 4; b++) {
			int idx = (base_byte + b) ^ 1;
			BYTE b0 = p0[idx];
			BYTE b1 = p1[idx];
			BYTE b2 = p2[idx];
			BYTE b3 = p3[idx];
			for (int bit = 7; bit >= 0; bit--) {
				BYTE c = ((b0 >> bit) & 1)
				       | (((b1 >> bit) & 1) << 1)
				       | (((b2 >> bit) & 1) << 2)
				       | (((b3 >> bit) & 1) << 3);
				buf[base_dot + b * 8 + (7 - bit)] = c;
			}
		}
	}
}

void RendTextPal(const BYTE *buf, DWORD *out, BOOL *flag, const DWORD *pal)
{
	for (int blk = 0; blk < 32; blk++) {
		if (!flag[blk]) continue;
		flag[blk] = FALSE;
		int base = blk * 32;
		for (int i = 0; i < 32; i++) {
			out[base + i] = pal[buf[base + i] & 0x0f];
		}
	}
}

void RendTextAll(const BYTE *buf, DWORD *out, const DWORD *pal)
{
	for (int i = 0; i < 1024; i++) {
		out[i] = pal[buf[i] & 0x0f];
	}
}

void RendTextCopy(const BYTE *src, const BYTE *dst, DWORD plane, BOOL *textmem, BOOL *textflag)
{
	BYTE *d = const_cast<BYTE*>(dst);
	for (int p = 0; p < 4; p++) {
		if (plane & (1 << p)) {
			memcpy(d + p * 0x20000, src + p * 0x20000, 0x200);
		}
	}
	for (int i = 0; i < 128; i++) textmem[i] = TRUE;
	for (int i = 0; i < 4; i++) textflag[i] = TRUE;
}

static inline int rend1024_all(const BYTE *gvrm, DWORD *buf, const DWORD *pal, int half, int page)
{
	int diff = 0;
	int shift = page * 4;
	const WORD *w = (const WORD*)gvrm;
	DWORD *dst = buf + (half ? 512 : 0);
	for (int x = 0; x < 512; x++) {
		WORD v = w[x];
		BYTE c = (v >> shift) & 0x0f;
		DWORD col = pal[c];
		if (dst[x] != col) { dst[x] = col; diff = 1; }
	}
	return diff;
}

static inline void rend1024_part(const BYTE *gvrm, DWORD *buf, BOOL *flag, const DWORD *pal, int half, int page)
{
	int shift = page * 4;
	const WORD *w = (const WORD*)gvrm;
	DWORD *dst = buf + (half ? 512 : 0);
	for (int blk = 0; blk < 32; blk++) {
		if (!flag[blk]) continue;
		flag[blk] = FALSE;
		int base = blk * 16;
		for (int i = 0; i < 16; i++) {
			WORD v = w[base + i];
			BYTE c = (v >> shift) & 0x0f;
			dst[base + i] = pal[c];
		}
	}
}

int Rend1024A(const BYTE *gvrm, DWORD *buf, const DWORD *pal) { return rend1024_all(gvrm, buf, pal, 0, 0) | rend1024_all(gvrm, buf, pal, 1, 1); }
int Rend1024B(const BYTE *gvrm, DWORD *buf, const DWORD *pal) { return rend1024_all(gvrm, buf, pal, 0, 2) | rend1024_all(gvrm, buf, pal, 1, 3); }
void Rend1024C(const BYTE *gvrm, DWORD *buf, BOOL *flag, const DWORD *pal) { rend1024_part(gvrm, buf, flag, pal, 0, 0); }
void Rend1024D(const BYTE *gvrm, DWORD *buf, BOOL *flag, const DWORD *pal) { rend1024_part(gvrm, buf, flag, pal, 1, 1); }
void Rend1024E(const BYTE *gvrm, DWORD *buf, BOOL *flag, const DWORD *pal) { rend1024_part(gvrm, buf, flag, pal, 0, 2); }
void Rend1024F(const BYTE *gvrm, DWORD *buf, BOOL *flag, const DWORD *pal) { rend1024_part(gvrm, buf, flag, pal, 1, 3); }

static inline int rend16_all(const BYTE *gvrm, DWORD *buf, const DWORD *pal, int page)
{
	int diff = 0;
	int shift = page * 4;
	const WORD *w = (const WORD*)gvrm;
	for (int x = 0; x < 512; x++) {
		BYTE c = (w[x] >> shift) & 0x0f;
		// X68000 VIPS仕様: 16色モードでもパレット下位ビット(bit0=1)は特殊プライオリティ対象(REND_EX_PRIO)
		DWORD col = pal[c] | ((c & 1) ? REND_EX_PRIO : 0);
		if (buf[x] != col) { buf[x] = col; diff = 1; }
	}
	return diff;
}

static inline int rend16_part(const BYTE *gvrm, DWORD *buf, BOOL *flag, const DWORD *pal, int page)
{
	int shift = page * 4;
	const WORD *w = (const WORD*)gvrm;
	for (int blk = 0; blk < 32; blk++) {
		if (!flag[blk]) continue;
		flag[blk] = FALSE;
		int base = blk * 16;
		for (int i = 0; i < 16; i++) {
			BYTE c = (w[base + i] >> shift) & 0x0f;
			// X68000 VIPS仕様: 16色モードでもパレット下位ビット(bit0=1)は特殊プライオリティ対象(REND_EX_PRIO)
			buf[base + i] = pal[c] | ((c & 1) ? REND_EX_PRIO : 0);
		}
	}
	return 1;
}

int Rend16A(const BYTE *gvrm, DWORD *buf, const DWORD *pal) { return rend16_all(gvrm, buf, pal, 0); }
int Rend16B(const BYTE *gvrm, DWORD *buf, BOOL *flag, const DWORD *pal) { return rend16_part(gvrm, buf, flag, pal, 0); }
int Rend16C(const BYTE *gvrm, DWORD *buf, const DWORD *pal) { return rend16_all(gvrm, buf, pal, 1); }
int Rend16D(const BYTE *gvrm, DWORD *buf, BOOL *flag, const DWORD *pal) { return rend16_part(gvrm, buf, flag, pal, 1); }
int Rend16E(const BYTE *gvrm, DWORD *buf, const DWORD *pal) { return rend16_all(gvrm, buf, pal, 2); }
int Rend16F(const BYTE *gvrm, DWORD *buf, BOOL *flag, const DWORD *pal) { return rend16_part(gvrm, buf, flag, pal, 2); }
int Rend16G(const BYTE *gvrm, DWORD *buf, const DWORD *pal) { return rend16_all(gvrm, buf, pal, 3); }
int Rend16H(const BYTE *gvrm, DWORD *buf, BOOL *flag, const DWORD *pal) { return rend16_part(gvrm, buf, flag, pal, 3); }

// X68000 VIPS仕様: 256色モードで EXON=1 かつ B/P=1 のとき、パレットインデックスのbit0は
// 特殊フラグ(REND_EX_PRIO)として消費され、パレットRAMは (c & 0xfe) の偶数エントリから読み出される。
extern int g_vips_bp256_mask;

static inline DWORD eval256(BYTE c, const DWORD *pal)
{
	// X68000 VIPS仕様: パレット0番(pal[0]にREND_COLOR0付与済み)のみ透明扱い。
	// パレット1番以降の$0000(黒)は不透明の黒として描画し、背面ページのゴミが透けるのを防ぐ。
	BYTE idx = g_vips_bp256_mask ? (c & 0xfe) : c;
	DWORD col = pal[idx];
	if (c & 1) col |= REND_EX_PRIO;
	return col;
}

void Rend256A(const BYTE *gvrm, DWORD *buf, BOOL *flag, const DWORD *pal)
{
	const WORD *w = (const WORD*)gvrm;
	for (int blk = 0; blk < 32; blk++) {
		if (!flag[blk]) continue;
		flag[blk] = FALSE;
		for (int i = 0; i < 16; i++) { buf[blk * 16 + i] = eval256(w[blk * 16 + i] & 0xff, pal); }
	}
}

void Rend256B(const BYTE *gvrm, DWORD *buf, BOOL *flag, const DWORD *pal)
{
	const WORD *w = (const WORD*)gvrm;
	for (int blk = 0; blk < 32; blk++) {
		if (!flag[blk]) continue;
		flag[blk] = FALSE;
		for (int i = 0; i < 16; i++) { buf[blk * 16 + i] = eval256((w[blk * 16 + i] >> 8) & 0xff, pal); }
	}
}

int Rend256C(const BYTE *gvrm, DWORD *buf, const DWORD *pal)
{
	int diff = 0;
	const WORD *w = (const WORD*)gvrm;
	for (int x = 0; x < 512; x++) {
		DWORD col = eval256(w[x] & 0xff, pal);
		if (buf[x] != col) { buf[x] = col; diff = 1; }
	}
	return diff;
}

int Rend256D(const BYTE *gvrm, DWORD *buf, const DWORD *pal)
{
	int diff = 0;
	const WORD *w = (const WORD*)gvrm;
	for (int x = 0; x < 512; x++) {
		DWORD col = eval256((w[x] >> 8) & 0xff, pal);
		if (buf[x] != col) { buf[x] = col; diff = 1; }
	}
	return diff;
}

static inline DWORD lookup64k(WORD v, const BYTE *plt, const DWORD *pal)
{
	// X68000 VIPS 65536色モード: 下位バイト=偶数パレット(0..127), 上位バイト=奇数パレット(128..255)
	int even_idx = ((v & 0xff) >> 1);
	int odd_idx  = 128 + (((v >> 8) & 0xff) >> 1);
	BYTE lo = plt[even_idx * 2 + 1];
	BYTE hi = plt[odd_idx * 2 + 0];
	WORD idx = ((WORD)hi << 8) | lo;
	DWORD col = pal[idx];
	if (v == 0) col |= REND_COLOR0;
	return col;
}

void Rend64KA(const BYTE *gvrm, DWORD *buf, BOOL *flag, BYTE *plt, DWORD *pal)
{
	const WORD *w = (const WORD*)gvrm;
	for (int blk = 0; blk < 32; blk++) {
		if (!flag[blk]) continue;
		flag[blk] = FALSE;
		for (int i = 0; i < 16; i++) buf[blk * 16 + i] = lookup64k(w[blk * 16 + i], plt, pal);
	}
}

int Rend64KB(const BYTE *gvrm, DWORD *buf, BYTE *plt, DWORD *pal)
{
	int diff = 0;
	const WORD *w = (const WORD*)gvrm;
	for (int x = 0; x < 512; x++) {
		DWORD col = lookup64k(w[x], plt, pal);
		if (buf[x] != col) { buf[x] = col; diff = 1; }
	}
	return diff;
}

void RendClrSprite(DWORD *buf, DWORD color, int len)
{
	for (int i = 0; i < len; i++) buf[i] = color;
}

void RendSprite(const DWORD *line, DWORD *buf, DWORD x, DWORD flag)
{
	int sx = (int)x - 16;
	BOOL hrev = (flag != 0);
	for (int i = 0; i < 16; i++) {
		int dx = sx + i;
		if (dx < 0 || dx >= 512) continue;
		DWORD col = line[hrev ? (15 - i) : i];
		if (!(col & REND_COLOR0)) buf[dx] = col;
	}
}

void RendSpriteC(const DWORD *line, DWORD *buf, DWORD x, DWORD flag)
{
	RendSprite(line, buf, x, flag);
}

void RendPCGNew(DWORD index, const BYTE *mem, DWORD *buf, DWORD *pal)
{
	DWORD pcg_id = index & 0xff;
	DWORD pal_bank = (index >> 8) & 0x0f;
	const DWORD *p = pal + 0x100 + (pal_bank << 4);
	const BYTE *src = mem + 0x8000 + (pcg_id << 7);
	DWORD *dst = buf + (index << 8);

	for (int y = 0; y < 16; y++) {
		for (int half = 0; half < 2; half++) {
			const BYTE *row = src + half * 64 + y * 4;
			for (int b = 0; b < 4; b++) {
				BYTE v = row[b ^ 1];
				dst[y * 16 + half * 8 + b * 2 + 0] = p[(v >> 4) & 0x0f];
				dst[y * 16 + half * 8 + b * 2 + 1] = p[v & 0x0f];
			}
		}
	}
}

} // extern "C"
