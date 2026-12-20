#include "os.h"
#include "xm6.h"
#include "starcpu.h"
#include "m68k_internal.h"

#define DREG(n) (s68000context.dreg[(n)&7])
#define AREG(n) (s68000context.areg[(n)&7])
#define SR      (s68000context.sr)
#define PC      (s68000context.pc)

enum { FLG_C=0x01, FLG_V=0x02, FLG_Z=0x04, FLG_N=0x08, FLG_X=0x10 };

static inline uint32_t size_mask(int sz) { return sz == 1 ? 0xff : (sz == 2 ? 0xffff : 0xffffffff); }
static inline uint32_t sign_bit(int sz)  { return sz == 1 ? 0x80 : (sz == 2 ? 0x8000 : 0x80000000); }
static inline int32_t  sext(uint32_t v, int sz) {
	if (sz == 1) return (int8_t)(v & 0xff);
	if (sz == 2) return (int16_t)(v & 0xffff);
	return (int32_t)v;
}

static inline void set_nz_v0_c0(uint32_t res, int sz)
{
	uint32_t m = size_mask(sz), s = sign_bit(sz);
	res &= m;
	SR &= ~(FLG_N | FLG_Z | FLG_V | FLG_C);
	if (res == 0) SR |= FLG_Z;
	if (res & s)  SR |= FLG_N;
}

static inline uint32_t do_add(uint32_t dst, uint32_t src, int sz, bool ext, bool affect_x)
{
	uint32_t m = size_mask(sz), s = sign_bit(sz);
	uint32_t x = (ext && (SR & FLG_X)) ? 1 : 0;
	dst &= m; src &= m;
	uint64_t r64 = (uint64_t)dst + src + x;
	uint32_t r = (uint32_t)r64 & m;
	bool c = (r64 > m);
	bool v = ((~(dst ^ src) & (dst ^ r)) & s) != 0;
	SR &= ~(FLG_N | FLG_Z | FLG_V | FLG_C);
	if (c) SR |= FLG_C;
	if (v) SR |= FLG_V;
	if (r & s) SR |= FLG_N;
	if (ext) { if (r != 0) SR &= ~FLG_Z; }
	else     { if (r == 0) SR |= FLG_Z; }
	if (affect_x) { if (c) SR |= FLG_X; else SR &= ~FLG_X; }
	return r;
}

static inline uint32_t do_sub(uint32_t dst, uint32_t src, int sz, bool ext, bool affect_x)
{
	uint32_t m = size_mask(sz), s = sign_bit(sz);
	uint32_t x = (ext && (SR & FLG_X)) ? 1 : 0;
	dst &= m; src &= m;
	uint64_t r64 = (uint64_t)dst - src - x;
	uint32_t r = (uint32_t)r64 & m;
	bool c = ((uint64_t)dst < (uint64_t)src + x);
	bool v = (((dst ^ src) & (dst ^ r)) & s) != 0;
	SR &= ~(FLG_N | FLG_Z | FLG_V | FLG_C);
	if (c) SR |= FLG_C;
	if (v) SR |= FLG_V;
	if (r & s) SR |= FLG_N;
	if (ext) { if (r != 0) SR &= ~FLG_Z; }
	else     { if (r == 0) SR |= FLG_Z; }
	if (affect_x) { if (c) SR |= FLG_X; else SR &= ~FLG_X; }
	return r;
}

static inline bool check_cc(int cc)
{
	bool c = (SR & FLG_C) != 0, v = (SR & FLG_V) != 0;
	bool z = (SR & FLG_Z) != 0, n = (SR & FLG_N) != 0;
	switch (cc & 0xf) {
		case 0x0: return true;
		case 0x1: return false;
		case 0x2: return !c && !z;
		case 0x3: return c || z;
		case 0x4: return !c;
		case 0x5: return c;
		case 0x6: return !z;
		case 0x7: return z;
		case 0x8: return !v;
		case 0x9: return v;
		case 0xa: return !n;
		case 0xb: return n;
		case 0xc: return n == v;
		case 0xd: return n != v;
		case 0xe: return !z && (n == v);
		case 0xf: return z || (n != v);
	}
	return false;
}

// ============================================================================
// 実効アドレス拡張ワード計算 (インデックス付きアドレッシング用)
// 【修正理由】
// MC68000実機内部のアドレス演算器(AGU)およびアドレスレジスタは32ビット幅であり、
// 外部アドレスバスへ出力するメモリアクセス時のみ下位24ビット(& 0xffffff)となる。
// LEA/PEA命令のように計算結果そのものを32ビット値としてレジスタやスタックへ格納する
// 命令では上位8ビットを切り捨ててはならないため、mask24引数で切り分けられるようにする。
// ============================================================================
static uint32_t calc_ext_word(uint32_t base, bool mask24 = true)
{
	uint16_t ext = m68k_fetch16();
	int reg = (ext >> 12) & 7;
	uint32_t idx = (ext & 0x8000) ? AREG(reg) : DREG(reg);
	if (!(ext & 0x0800)) idx = (uint32_t)(int16_t)(idx & 0xffff);
	int8_t disp = (int8_t)(ext & 0xff);
	uint32_t res = base + idx + disp;
	// メモリアクセス用(mask24=true)なら24bitアドレスバス幅へ制限、LEA/PEA用(mask24=false)なら32bit値を保持
	return mask24 ? (res & 0xffffff) : res;
}

struct EA {
	int mode, reg, sz;
	uint32_t addr;
};

// ============================================================================
// 実効アドレス(EA)デコード
// 【修正理由】
// X68000のCコンパイラ(Sharp XC / GCC等)は、関数に32ビット負定数(-1 = 0xFFFFFFFF等)を
// 引数として渡す際の最適化として「pea -1.w」(オペコード 0x4878 0xFFFF: 絶対ショート
// アドレス指定)を多用する。MC68000実機では16ビット即値 0xFFFF が32ビットへ符号拡張
// されて 0xFFFFFFFF となり、そのままスタックにプッシュされる。
// 従来の実装では無条件に & 0xffffff していたため pea -1.w が 0x00FFFFFF となってしまい、
// 呼び出し先関数で cmp.l #-1, d0 等の負数比較判定が偽になる不具合を生じていた。
// ============================================================================
static EA decode_ea(int mode, int reg, int sz, bool predec_now = true, bool mask24 = true)
{
	EA ea = { mode, reg, sz, 0 };
	int step = (sz == 1 && reg == 7) ? 2 : sz;
	// メモリアクセス命令では24ビットアドレス空間にマスクし、LEA/PEA命令では32ビット演算結果を維持する
	uint32_t m = mask24 ? 0xffffff : 0xffffffff;
	switch (mode) {
		case 0: case 1: break;
		case 2: ea.addr = AREG(reg) & m; break;
		case 3: ea.addr = AREG(reg) & m; AREG(reg) += step; break;
		case 4: if (predec_now) AREG(reg) -= step; ea.addr = AREG(reg) & m; break;
		case 5: { int16_t d = (int16_t)m68k_fetch16(); ea.addr = (AREG(reg) + d) & m; break; }
		case 6: ea.addr = calc_ext_word(AREG(reg), mask24); break;
		case 7:
			switch (reg) {
				// 絶対ショートアドレス(xxx.W): 16ビット符号拡張後の32ビット値をmask24に応じて保持
				case 0: ea.addr = (uint32_t)(int16_t)m68k_fetch16() & m; break;
				case 1: ea.addr = m68k_fetch32() & m; break;
				case 2: { uint32_t p = PC; int16_t d = (int16_t)m68k_fetch16(); ea.addr = (p + d) & m; break; }
				case 3: { uint32_t p = PC; ea.addr = calc_ext_word(p, mask24); break; }
				case 4: break;
			}
			break;
	}
	return ea;
}

static uint32_t read_ea(const EA& ea)
{
	if (ea.mode == 0) return DREG(ea.reg) & size_mask(ea.sz);
	if (ea.mode == 1) return AREG(ea.reg) & size_mask(ea.sz);
	if (ea.mode == 7 && ea.reg == 4) {
		if (ea.sz == 1) return m68k_fetch16() & 0xff;
		if (ea.sz == 2) return m68k_fetch16();
		return m68k_fetch32();
	}
	if (ea.sz == 1) return m68k_read8(ea.addr);
	if (ea.sz == 2) return m68k_read16(ea.addr);
	return m68k_read32(ea.addr);
}

static void write_ea(const EA& ea, uint32_t val)
{
	if (ea.mode == 0) {
		uint32_t m = size_mask(ea.sz);
		DREG(ea.reg) = (DREG(ea.reg) & ~m) | (val & m);
		return;
	}
	if (ea.mode == 1) {
		AREG(ea.reg) = (ea.sz == 2) ? (uint32_t)(int16_t)(val & 0xffff) : val;
		return;
	}
	if (ea.sz == 1) m68k_write8(ea.addr, (uint8_t)val);
	else if (ea.sz == 2) m68k_write16(ea.addr, (uint16_t)val);
	else m68k_write32(ea.addr, val);
}

static int exec_one(void)
{
	uint16_t op = m68k_fetch16();
	if (g_m68k_buserr_flag) return 50;

	int grp = (op >> 12) & 0xf;
	int reg_hi = (op >> 9) & 7;
	int opmode = (op >> 6) & 7;
	int ea_m = (op >> 3) & 7;
	int ea_r = op & 7;

	switch (grp) {
		case 0x0: {
			// Bit ops & Immediate ops
			if ((op & 0x0100) && ea_m != 1) {
				// Dynamic BTST/BCHG/BCLR/BSET Dn,<ea>
				int bit = DREG(reg_hi) & ((ea_m == 0) ? 31 : 7);
				int sz = (ea_m == 0) ? 4 : 1;
				EA ea = decode_ea(ea_m, ea_r, sz);
				uint32_t v = read_ea(ea);
				if (v & (1u << bit)) SR &= ~FLG_Z; else SR |= FLG_Z;
				int btype = (op >> 6) & 3;
				if (btype == 1) write_ea(ea, v ^ (1u << bit));
				else if (btype == 2) write_ea(ea, v & ~(1u << bit));
				else if (btype == 3) write_ea(ea, v | (1u << bit));
				return 8;
			}
			if ((op & 0xff00) == 0x0800) {
				// Static BTST/BCHG/BCLR/BSET #imm,<ea>
				uint16_t imm = m68k_fetch16();
				int bit = imm & ((ea_m == 0) ? 31 : 7);
				int sz = (ea_m == 0) ? 4 : 1;
				EA ea = decode_ea(ea_m, ea_r, sz);
				uint32_t v = read_ea(ea);
				if (v & (1u << bit)) SR &= ~FLG_Z; else SR |= FLG_Z;
				int btype = (op >> 6) & 3;
				if (btype == 1) write_ea(ea, v ^ (1u << bit));
				else if (btype == 2) write_ea(ea, v & ~(1u << bit));
				else if (btype == 3) write_ea(ea, v | (1u << bit));
				return 12;
			}
			if ((op & 0x0138) == 0x0108) {
				// MOVEP
				int16_t disp = (int16_t)m68k_fetch16();
				uint32_t addr = (AREG(ea_r) + disp) & 0xffffff;
				bool to_mem = (op & 0x0080) != 0;
				bool is_long = (op & 0x0040) != 0;
				if (to_mem) {
					uint32_t d = DREG(reg_hi);
					if (is_long) {
						m68k_write8(addr, d >> 24); m68k_write8(addr+2, d >> 16);
						m68k_write8(addr+4, d >> 8); m68k_write8(addr+6, d);
						return 24;
					} else {
						m68k_write8(addr, d >> 8); m68k_write8(addr+2, d);
						return 16;
					}
				} else {
					if (is_long) {
						uint32_t d = ((uint32_t)m68k_read8(addr)<<24) | ((uint32_t)m68k_read8(addr+2)<<16)

						           | ((uint32_t)m68k_read8(addr+4)<<8)  | m68k_read8(addr+6);
						DREG(reg_hi) = d;
						return 24;
					} else {
						uint16_t d = ((uint16_t)m68k_read8(addr)<<8) | m68k_read8(addr+2);
						DREG(reg_hi) = (DREG(reg_hi) & 0xffff0000) | d;
						return 16;
					}
				}
			}
			// ORI/ANDI/SUBI/ADDI/EORI/CMPI
			int sz = 1 << ((op >> 6) & 3);
			if (sz > 4) { m68k_exception(4); return 34; }
			uint32_t imm = (sz == 4) ? m68k_fetch32() : (m68k_fetch16() & size_mask(sz));
			if (ea_m == 7 && ea_r == 4) {
				// CCR / SR
				if (sz == 2 && !(SR & 0x2000)) { m68k_exception(8); return 34; }
				uint16_t cur = (sz == 1) ? (SR & 0xff) : SR;
				uint16_t res = cur;
				switch ((op >> 9) & 7) {
					case 0: res = cur | imm; break;
					case 1: res = cur & imm; break;
					case 5: res = cur ^ imm; break;
				}
				if (sz == 1) SR = (SR & 0xff00) | (res & 0x1f);
				else m68k_set_sr(res);
				return 20;
			}
			EA ea = decode_ea(ea_m, ea_r, sz);
			uint32_t dst = read_ea(ea), res = dst;
			switch ((op >> 9) & 7) {
				case 0: res = dst | imm; set_nz_v0_c0(res, sz); write_ea(ea, res); break;
				case 1: res = dst & imm; set_nz_v0_c0(res, sz); write_ea(ea, res); break;
				case 2: res = do_sub(dst, imm, sz, false, true); write_ea(ea, res); break;
				case 3: res = do_add(dst, imm, sz, false, true); write_ea(ea, res); break;
				case 5: res = dst ^ imm; set_nz_v0_c0(res, sz); write_ea(ea, res); break;
				case 6: do_sub(dst, imm, sz, false, false); break;
			}
			return 12;
		}
		case 0x1: case 0x2: case 0x3: {
			// MOVE / MOVEA
			int sz = (grp == 1) ? 1 : ((grp == 3) ? 2 : 4);
			EA src = decode_ea(ea_m, ea_r, sz);
			uint32_t v = read_ea(src);
			if (g_m68k_buserr_flag) return 50;
			int dm = (op >> 6) & 7;
			EA dst = decode_ea(dm, reg_hi, sz);
			write_ea(dst, v);
			if (dm != 1) set_nz_v0_c0(v, sz);
			return 8;
		}
		case 0x4: {
			if (op == 0x4e71) return 4; // NOP
			if (op == 0x4e70) { if (!(SR & 0x2000)) { m68k_exception(8); return 34; } if (s68000context.resethandler) s68000context.resethandler(); return 132; }
			if (op == 0x4e72) { if (!(SR & 0x2000)) { m68k_exception(8); return 34; } uint16_t s = m68k_fetch16(); m68k_set_sr(s); s68000context.interrupts[0] |= 1; return 4; }
			if (op == 0x4e73) { // RTE
				if (!(SR & 0x2000)) { m68k_exception(8); return 34; }
				uint16_t nsr = m68k_read16(AREG(7)); AREG(7) += 2;
				uint32_t npc = m68k_read32(AREG(7)); AREG(7) += 4;
				m68k_set_sr(nsr); PC = npc & 0xffffff; return 20;
			}
			if (op == 0x4e75) { PC = m68k_read32(AREG(7)) & 0xffffff; AREG(7) += 4; return 16; } // RTS
			if (op == 0x4e76) { if (SR & FLG_V) { m68k_exception(7); return 34; } return 4; } // TRAPV
			if (op == 0x4e77) { // RTR
				uint16_t ccr = m68k_read16(AREG(7)); AREG(7) += 2;
				SR = (SR & 0xff00) | (ccr & 0x1f);
				PC = m68k_read32(AREG(7)) & 0xffffff; AREG(7) += 4; return 20;
			}
			if ((op & 0xfff0) == 0x4e40) { m68k_exception(32 + (op & 0xf)); return 34; } // TRAP
			if ((op & 0xfff8) == 0x4e50) { // LINK
				uint32_t old_a = AREG(ea_r);
				AREG(7) -= 4; m68k_write32(AREG(7), old_a);
				AREG(ea_r) = AREG(7);
				AREG(7) += (int16_t)m68k_fetch16();
				return 16;
			}
			if ((op & 0xfff8) == 0x4e58) { // UNLK
				AREG(7) = AREG(ea_r);
				AREG(ea_r) = m68k_read32(AREG(7)); AREG(7) += 4;
				return 12;
			}
			if ((op & 0xfff0) == 0x4e60) { // MOVE USP
				if (!(SR & 0x2000)) { m68k_exception(8); return 34; }
				if (op & 8) AREG(ea_r) = s68000context.asp;
				else s68000context.asp = AREG(ea_r);
				return 4;
			}
			if ((op & 0xffc0) == 0x4ec0) { EA ea = decode_ea(ea_m, ea_r, 4); PC = ea.addr; return 8; } // JMP
			if ((op & 0xffc0) == 0x4e80) { EA ea = decode_ea(ea_m, ea_r, 4); AREG(7) -= 4; m68k_write32(AREG(7), PC); PC = ea.addr; return 16; } // JSR
			// ====================================================================
			// LEA / PEA 命令の実効アドレス計算
			// 【修正理由】
			// LEA と PEA はバスアクセスを行わず、内部の32ビットアドレス演算器で算出した
			// 32ビット値(例: pea -1.w -> 0xFFFFFFFF)をそのままレジスタ／スタックへ書き込む。
			// そのため mask24=false を指定して上位8ビット(bit31..24)の符号拡張を保持する。
			// ====================================================================
			if ((op & 0xf1c0) == 0x41c0) { EA ea = decode_ea(ea_m, ea_r, 4, true, false); AREG(reg_hi) = ea.addr; return 8; } // LEA
			if ((op & 0xffc0) == 0x4840 && ea_m != 0) { EA ea = decode_ea(ea_m, ea_r, 4, true, false); AREG(7) -= 4; m68k_write32(AREG(7), ea.addr); return 12; } // PEA
			if ((op & 0xfff8) == 0x4840) { uint32_t d = DREG(ea_r); DREG(ea_r) = (d >> 16) | (d << 16); set_nz_v0_c0(DREG(ea_r), 4); return 4; } // SWAP
			if ((op & 0xfff8) == 0x4880) { int16_t v = (int8_t)(DREG(ea_r)&0xff); DREG(ea_r) = (DREG(ea_r)&0xffff0000)|(uint16_t)v; set_nz_v0_c0(v, 2); return 4; } // EXT.W
			if ((op & 0xfff8) == 0x48c0) { int32_t v = (int16_t)(DREG(ea_r)&0xffff); DREG(ea_r) = (uint32_t)v; set_nz_v0_c0(v, 4); return 4; } // EXT.L
			if ((op & 0xffc0) == 0x40c0) { EA ea = decode_ea(ea_m, ea_r, 2); write_ea(ea, SR); return 8; } // MOVE from SR
			if ((op & 0xffc0) == 0x44c0) { EA ea = decode_ea(ea_m, ea_r, 2); uint16_t v = read_ea(ea); SR = (SR & 0xff00) | (v & 0x1f); return 12; } // MOVE to CCR
			if ((op & 0xffc0) == 0x46c0) { if (!(SR & 0x2000)) { m68k_exception(8); return 34; } EA ea = decode_ea(ea_m, ea_r, 2); m68k_set_sr(read_ea(ea)); return 12; } // MOVE to SR
			if ((op & 0xfb80) == 0x4880 && ea_m >= 2) {
				// MOVEM
				bool to_reg = (op & 0x0400) != 0;
				int sz = (op & 0x0040) ? 4 : 2;
				uint16_t mask = m68k_fetch16();
				int cnt = 0;
				if (!to_reg && ea_m == 4) {
					uint32_t addr = AREG(ea_r);
					for (int i = 0; i < 16; i++) {
						if (mask & (1 << i)) {
							int r = 15 - i;
							uint32_t val = (r < 8) ? DREG(r) : AREG(r - 8);
							addr -= sz;
							if (sz == 2) m68k_write16(addr, val); else m68k_write32(addr, val);
							cnt++;
						}
					}
					AREG(ea_r) = addr;
				} else {
					EA ea = decode_ea(ea_m, ea_r, sz);
					uint32_t addr = ea.addr;
					for (int i = 0; i < 16; i++) {
						if (mask & (1 << i)) {
							if (to_reg) {
								uint32_t val = (sz == 2) ? (uint32_t)(int16_t)m68k_read16(addr) : m68k_read32(addr);
								if (i < 8) DREG(i) = val; else AREG(i - 8) = val;
							} else {
								uint32_t val = (i < 8) ? DREG(i) : AREG(i - 8);
								if (sz == 2) m68k_write16(addr, val); else m68k_write32(addr, val);
							}
							addr += sz;
							cnt++;
						}
					}
					if (to_reg && ea_m == 3) AREG(ea_r) = addr;
				}
				return 12 + cnt * sz * 2;
			}
			if ((op & 0xf1c0) == 0x4180) {
				// CHK
				EA ea = decode_ea(ea_m, ea_r, 2);
				int16_t bound = (int16_t)read_ea(ea);
				int16_t val = (int16_t)(DREG(reg_hi) & 0xffff);
				if (val < 0) { SR |= FLG_N; m68k_exception(6); return 40; }
				if (val > bound) { SR &= ~FLG_N; m68k_exception(6); return 40; }
				return 10;
			}
			if ((op & 0xffc0) == 0x4ac0) {
				// TAS
				EA ea = decode_ea(ea_m, ea_r, 1);
				uint8_t v = (uint8_t)read_ea(ea);
				set_nz_v0_c0(v, 1);
				write_ea(ea, v | 0x80);
				return 14;
			}
			if ((op & 0xffc0) == 0x4800) {
				// NBCD
				EA ea = decode_ea(ea_m, ea_r, 1);
				uint8_t v = (uint8_t)read_ea(ea);
				uint8_t x = (SR & FLG_X) ? 1 : 0;
				int lo = 0 - (v & 0xf) - x;
				int borrow = 0;
				if (lo < 0) { lo += 10; borrow = 1; }
				int hi = 0 - (v >> 4) - borrow;
				bool c = false;
				if (hi < 0) { hi += 10; c = true; }
				uint8_t r = (uint8_t)((hi << 4) | (lo & 0xf));
				if (c) SR |= (FLG_C | FLG_X); else SR &= ~(FLG_C | FLG_X);
				if (r != 0) SR &= ~FLG_Z;
				write_ea(ea, r);
				return 8;
			}
			// NEGX / CLR / NEG / NOT / TST
			int sz = 1 << ((op >> 6) & 3);
			if (sz > 4) { m68k_exception(4); return 34; }
			EA ea = decode_ea(ea_m, ea_r, sz);
			int subop = (op >> 9) & 7;
			if (subop == 0) { uint32_t v = read_ea(ea); write_ea(ea, do_sub(0, v, sz, true, true)); return 8; }
			if (subop == 1) { write_ea(ea, 0); SR = (SR & ~(FLG_N | FLG_V | FLG_C)) | FLG_Z; return 8; }
			if (subop == 2) { uint32_t v = read_ea(ea); write_ea(ea, do_sub(0, v, sz, false, true)); return 8; }
			if (subop == 3) { uint32_t v = ~read_ea(ea); set_nz_v0_c0(v, sz); write_ea(ea, v); return 8; }
			if (subop == 5) { uint32_t v = read_ea(ea); set_nz_v0_c0(v, sz); return 4; }
			m68k_exception(4); return 34;
		}
		case 0x5: {
			if ((op & 0xf8) == 0xc8) {
				// DBcc
				int16_t disp = (int16_t)m68k_fetch16();
				if (!check_cc((op >> 8) & 0xf)) {
					uint16_t cnt = (uint16_t)(DREG(ea_r) & 0xffff) - 1;
					DREG(ea_r) = (DREG(ea_r) & 0xffff0000) | cnt;
					if (cnt != 0xffff) { PC = (PC - 2 + disp) & 0xffffff; return 10; }
					return 14;
				}
				return 12;
			}
			if ((op & 0xc0) == 0xc0) {
				// Scc
				EA ea = decode_ea(ea_m, ea_r, 1);
				bool t = check_cc((op >> 8) & 0xf);
				write_ea(ea, t ? 0xff : 0x00);
				return t ? 6 : 4;
			}
			// ADDQ / SUBQ
			int sz = 1 << ((op >> 6) & 3);
			uint32_t q = reg_hi ? reg_hi : 8;
			bool is_sub = (op & 0x0100) != 0;
			if (ea_m == 1) {
				AREG(ea_r) = is_sub ? (AREG(ea_r) - q) : (AREG(ea_r) + q);
				return 8;
			}
			EA ea = decode_ea(ea_m, ea_r, sz);
			uint32_t dst = read_ea(ea);
			uint32_t res = is_sub ? do_sub(dst, q, sz, false, true) : do_add(dst, q, sz, false, true);
			write_ea(ea, res);
			return 8;
		}
		case 0x6: {
			// BRA / BSR / Bcc
			int cc = (op >> 8) & 0xf;
			uint32_t base_pc = PC;
			int32_t disp = (int8_t)(op & 0xff);
			if (disp == 0) disp = (int16_t)m68k_fetch16();
			if (cc == 1) { // BSR
				AREG(7) -= 4; m68k_write32(AREG(7), PC);
				PC = (base_pc + disp) & 0xffffff;
				return 18;
			}
			if (check_cc(cc)) { PC = (base_pc + disp) & 0xffffff; return 10; }
			return 8;
		}
		case 0x7: {
			// MOVEQ
			int32_t v = (int8_t)(op & 0xff);
			DREG(reg_hi) = (uint32_t)v;
			set_nz_v0_c0((uint32_t)v, 4);
			return 4;
		}
		case 0x8: case 0xc: {
			bool is_and = (grp == 0xc);
			if ((op & 0x00c0) == 0x00c0) {
				// DIVU/DIVS (grp 8) or MULU/MULS (grp C)
				bool is_signed = (op & 0x0100) != 0;
				EA ea = decode_ea(ea_m, ea_r, 2);
				uint16_t src = (uint16_t)read_ea(ea);
				if (is_and) {
					uint32_t res = is_signed ? (uint32_t)((int32_t)(int16_t)(DREG(reg_hi)&0xffff) * (int16_t)src)
					                         : ((DREG(reg_hi)&0xffff) * (uint32_t)src);
					DREG(reg_hi) = res;
					set_nz_v0_c0(res, 4);
					return 54;
				} else {
					if (src == 0) { m68k_exception(5); return 38; }
					if (is_signed) {
						int32_t num = (int32_t)DREG(reg_hi), den = (int16_t)src;
						int32_t q = num / den, r = num % den;
						if (q < -32768 || q > 32767) { SR |= FLG_V; return 140; }
						DREG(reg_hi) = ((uint32_t)(uint16_t)r << 16) | (uint16_t)q;
						set_nz_v0_c0((uint16_t)q, 2);
					} else {
						uint32_t num = DREG(reg_hi), den = src;
						uint32_t q = num / den, r = num % den;
						if (q > 0xffff) { SR |= FLG_V; return 140; }
						DREG(reg_hi) = ((r & 0xffff) << 16) | (q & 0xffff);
						set_nz_v0_c0(q, 2);
					}
					return 140;
				}
			}
			if (is_and && (op & 0x0130) == 0x0100 && (opmode == 5 || opmode == 6 || (opmode == 4 && ea_m <= 1))) {
				// EXG / ABCD
				if (opmode == 4 && ea_m <= 1) {
					uint8_t a = (ea_m == 0) ? (DREG(ea_r)&0xff) : m68k_read8(--AREG(ea_r));
					uint8_t b = (ea_m == 0) ? (DREG(reg_hi)&0xff) : m68k_read8(--AREG(reg_hi));
					uint8_t x = (SR & FLG_X) ? 1 : 0;
					int lo = (a & 0xf) + (b & 0xf) + x, carry = 0;
					if (lo > 9) { lo -= 10; carry = 1; }
					int hi = (a >> 4) + (b >> 4) + carry;
					bool c = false;
					if (hi > 9) { hi -= 10; c = true; }
					uint8_t r = (uint8_t)((hi << 4) | (lo & 0xf));
					if (c) SR |= (FLG_C | FLG_X); else SR &= ~(FLG_C | FLG_X);
					if (r != 0) SR &= ~FLG_Z;
					if (ea_m == 0) DREG(reg_hi) = (DREG(reg_hi)&0xffffff00) | r;
					else m68k_write8(AREG(reg_hi), r);
					return 6;
				}
				uint32_t *r1 = (opmode == 6) ? &DREG(reg_hi) : ((op & 8) ? &AREG(reg_hi) : &DREG(reg_hi));
				uint32_t *r2 = (op & 8) ? &AREG(ea_r) : &DREG(ea_r);
				uint32_t t = *r1; *r1 = *r2; *r2 = t;
				return 6;
			}
			if (!is_and && (op & 0x01f0) == 0x0100) {
				// SBCD
				uint8_t src = (ea_m == 0) ? (DREG(ea_r)&0xff) : m68k_read8(--AREG(ea_r));
				uint8_t dst = (ea_m == 0) ? (DREG(reg_hi)&0xff) : m68k_read8(--AREG(reg_hi));
				uint8_t x = (SR & FLG_X) ? 1 : 0;
				int lo = (dst & 0xf) - (src & 0xf) - x, borrow = 0;
				if (lo < 0) { lo += 10; borrow = 1; }
				int hi = (dst >> 4) - (src >> 4) - borrow;
				bool c = false;
				if (hi < 0) { hi += 10; c = true; }
				uint8_t r = (uint8_t)((hi << 4) | (lo & 0xf));
				if (c) SR |= (FLG_C | FLG_X); else SR &= ~(FLG_C | FLG_X);
				if (r != 0) SR &= ~FLG_Z;
				if (ea_m == 0) DREG(reg_hi) = (DREG(reg_hi)&0xffffff00) | r;
				else m68k_write8(AREG(reg_hi), r);
				return 6;
			}
			// OR / AND
			int sz = 1 << (opmode & 3);
			bool to_mem = (opmode & 4) != 0;
			EA ea = decode_ea(ea_m, ea_r, sz);
			uint32_t v = read_ea(ea);
			uint32_t res = is_and ? (DREG(reg_hi) & v) : (DREG(reg_hi) | v);
			set_nz_v0_c0(res, sz);
			if (to_mem) write_ea(ea, res);
			else { uint32_t m = size_mask(sz); DREG(reg_hi) = (DREG(reg_hi)&~m) | (res&m); }
			return 8;
		}
		case 0x9: case 0xd: {
			// SUB / SUBA / SUBX or ADD / ADDA / ADDX
			bool is_add = (grp == 0xd);
			if ((opmode & 3) == 3) {
				int sz = (opmode == 7) ? 4 : 2;
				EA ea = decode_ea(ea_m, ea_r, sz);
				int32_t v = sext(read_ea(ea), sz);
				AREG(reg_hi) = is_add ? (AREG(reg_hi) + v) : (AREG(reg_hi) - v);
				return 8;
			}
			if ((op & 0x0130) == 0x0100 && ea_m <= 1) {
				// ADDX / SUBX
				int sz = 1 << (opmode & 3);
				uint32_t src, dst;
				if (ea_m == 0) {
					src = DREG(ea_r); dst = DREG(reg_hi);
					uint32_t r = is_add ? do_add(dst, src, sz, true, true) : do_sub(dst, src, sz, true, true);
					uint32_t m = size_mask(sz);
					DREG(reg_hi) = (DREG(reg_hi)&~m) | (r&m);
					return 4;
				} else {
					EA es = decode_ea(4, ea_r, sz); src = read_ea(es);
					EA ed = decode_ea(4, reg_hi, sz); dst = read_ea(ed);
					uint32_t r = is_add ? do_add(dst, src, sz, true, true) : do_sub(dst, src, sz, true, true);
					write_ea(ed, r);
					return 18;
				}
			}
			int sz = 1 << (opmode & 3);
			bool to_mem = (opmode & 4) != 0;
			EA ea = decode_ea(ea_m, ea_r, sz);
			uint32_t v = read_ea(ea);
			if (to_mem) {
				uint32_t r = is_add ? do_add(v, DREG(reg_hi), sz, false, true) : do_sub(v, DREG(reg_hi), sz, false, true);
				write_ea(ea, r);
			} else {
				uint32_t r = is_add ? do_add(DREG(reg_hi), v, sz, false, true) : do_sub(DREG(reg_hi), v, sz, false, true);
				uint32_t m = size_mask(sz);
				DREG(reg_hi) = (DREG(reg_hi)&~m) | (r&m);
			}
			return 8;
		}
		case 0xa: m68k_exception(10); return 34; // A-Line
		case 0xb: {
			// CMP / CMPA / CMPM / EOR
			if ((opmode & 3) == 3) {
				int sz = (opmode == 7) ? 4 : 2;
				EA ea = decode_ea(ea_m, ea_r, sz);
				int32_t v = sext(read_ea(ea), sz);
				do_sub(AREG(reg_hi), (uint32_t)v, 4, false, false);
				return 6;
			}
			if ((op & 0x0138) == 0x0108) {
				// CMPM
				int sz = 1 << (opmode & 3);
				EA es = decode_ea(3, ea_r, sz); uint32_t s = read_ea(es);
				EA ed = decode_ea(3, reg_hi, sz); uint32_t d = read_ea(ed);
				do_sub(d, s, sz, false, false);
				return 12;
			}
			int sz = 1 << (opmode & 3);
			EA ea = decode_ea(ea_m, ea_r, sz);
			uint32_t v = read_ea(ea);
			if (opmode & 4) { // EOR
				uint32_t r = v ^ DREG(reg_hi);
				set_nz_v0_c0(r, sz);
				write_ea(ea, r);
			} else { // CMP
				do_sub(DREG(reg_hi), v, sz, false, false);
			}
			return 6;
		}
		case 0xe: {
			// Shift / Rotate
			bool left = (op & 0x0100) != 0;
			int sz, type, cnt;
			EA ea = {0, ea_r, 2, 0};
			bool mem_shift = ((op & 0x00c0) == 0x00c0);
			if (mem_shift) {
				sz = 2; type = (op >> 9) & 3; cnt = 1;
				ea = decode_ea(ea_m, ea_r, 2);
			} else {
				sz = 1 << ((op >> 6) & 3);
				type = (op >> 3) & 3;
				cnt = (op & 0x0020) ? (DREG(reg_hi) & 63) : (reg_hi ? reg_hi : 8);
			}
			uint32_t m = size_mask(sz), sb = sign_bit(sz);
			uint32_t val = mem_shift ? read_ea(ea) : (DREG(ea_r) & m);
			bool c = false, v = false;
			if (cnt == 0) {
				if (type == 2) c = (SR & FLG_X) != 0;
			} else {
				for (int i = 0; i < cnt; i++) {
					if (left) {
						c = (val & sb) != 0;
						uint32_t next = (val << 1) & m;
						if (type == 0 && ((val ^ next) & sb)) v = true;
						if (type == 2 && (SR & FLG_X)) next |= 1;
						if (type == 3 && c) next |= 1;
						val = next;
					} else {
						c = (val & 1) != 0;
						uint32_t msb = val & sb;
						uint32_t next = val >> 1;
						if (type == 0) next |= msb;
						if (type == 2 && (SR & FLG_X)) next |= sb;
						if (type == 3 && c) next |= sb;
						val = next & m;
					}
					if (type != 3) {
						if (c) SR |= FLG_X; else SR &= ~FLG_X;
					}
				}
			}
			SR &= ~(FLG_N | FLG_Z | FLG_V | FLG_C);
			if (c) SR |= FLG_C;
			if (v) SR |= FLG_V;
			if (val == 0) SR |= FLG_Z;
			if (val & sb) SR |= FLG_N;
			if (mem_shift) write_ea(ea, val);
			else DREG(ea_r) = (DREG(ea_r) & ~m) | val;
			return 6 + cnt * 2;
		}
		case 0xf: m68k_exception(11); return 34; // F-Line
	}
	return 4;
}

extern "C" {

unsigned s68000exec(int cycle)
{
	if (s68000context.interrupts[0] & 1) {
		if (s68000context.pc & 1) return 0xffffffff;
		s68000context.odometer += (unsigned)cycle;
		return 0x80000000;
	}

	g_m68k_in_exec = true;
	g_m68k_cycles_needed = (uint32_t)cycle;
	g_m68k_cycles_leftover = 0;
	g_m68k_io_cycle_counter = cycle - 1;

	while (g_m68k_io_cycle_counter >= 0) {
		int icyc = m68k_check_interrupts();
		if (icyc > 0) {
			g_m68k_io_cycle_counter -= icyc;
			if (g_m68k_io_cycle_counter < 0) break;
		}
		if (s68000context.interrupts[0] & 1) {
			g_m68k_io_cycle_counter = -1;
			break;
		}
		int used = exec_one();
		if (g_m68k_buserr_flag) {
			m68k_process_buserr();
			used += 50;
		}
		g_m68k_io_cycle_counter -= used;
	}

	int32_t elapsed = (int32_t)g_m68k_cycles_needed - (g_m68k_io_cycle_counter + 1);
	if (elapsed < 0) elapsed = 0;
	s68000context.odometer += (unsigned)elapsed;

	g_m68k_cycles_needed = 0;
	g_m68k_io_cycle_counter = -1;
	g_m68k_in_exec = false;
	return 0x80000000;
}

} // extern "C"
