#include "os.h"
#include "xm6.h"
#include "starcpu.h"
#include "core_asm.h"
#include "m68k_internal.h"

extern "C" {
DWORD s68000iocycle = 0;
}


int32_t  g_m68k_io_cycle_counter = -1;
uint32_t g_m68k_cycles_needed = 0;
uint32_t g_m68k_cycles_leftover = 0;
bool     g_m68k_buserr_flag = false;
bool     g_m68k_in_exec = false;

static bool     s_reset_boot_map = true;
static uint32_t s_buserr_addr = 0;
static uint32_t s_buserr_stat = 0;

extern "C" {

struct S68000CONTEXT s68000context;

void s68000intack(void);
void s68000buserrlog(DWORD addr, DWORD stat);
void s68000addrerrlog(DWORD addr, DWORD stat);

DWORD s68000getcounter(void) { return (DWORD)g_m68k_io_cycle_counter; }
void s68000setcounter(DWORD c) { g_m68k_io_cycle_counter = (int32_t)c; }

unsigned s68000wait(unsigned cycle)
{
	if (g_m68k_io_cycle_counter != -1) {
		g_m68k_io_cycle_counter -= (int32_t)cycle;
	}
	return (unsigned)(g_m68k_io_cycle_counter + 1);
}

void s68000buserr(DWORD addr, DWORD param)
{
	s_buserr_addr = addr & 0xffffff;
	s_buserr_stat = param;
	g_m68k_buserr_flag = true;
}

int s68000GetContextSize(void) { return (int)sizeof(struct S68000CONTEXT); }
void s68000GetContext(void *context) { if (context) memcpy(context, &s68000context, sizeof(s68000context)); }
void s68000SetContext(void *context) { if (context) memcpy(&s68000context, context, sizeof(s68000context)); }

unsigned s68000readPC(void) { return s68000context.pc & 0xffffff; }

unsigned s68000readOdometer(void)
{
	if (!g_m68k_in_exec) return s68000context.odometer;
	int32_t elapsed = (int32_t)g_m68k_cycles_needed - g_m68k_io_cycle_counter - 1 - (int32_t)g_m68k_cycles_leftover;
	if (elapsed < 0) elapsed = 0;
	return s68000context.odometer + (unsigned)elapsed;
}

unsigned s68000tripOdometer(void)
{
	unsigned val = s68000readOdometer();
	s68000context.odometer = 0;
	if (g_m68k_in_exec) g_m68k_cycles_needed = (uint32_t)(g_m68k_io_cycle_counter + 1);
	return val;
}

unsigned s68000controlOdometer(int n)
{
	return n ? s68000tripOdometer() : s68000readOdometer();
}

void s68000releaseTimeslice(void)
{
	g_m68k_io_cycle_counter -= (int32_t)g_m68k_cycles_needed;
	g_m68k_cycles_needed = 0;
}

int s68000interrupt(int level, int vector)
{
	if (level < 1 || level > 7 || vector > 255 || vector < -2) return 2;
	if (vector == -2) vector = 0x18;
	else if (vector < 0) vector = level + 0x18;

	uint8_t bit = (uint8_t)(1 << level);
	if (s68000context.interrupts[0] & bit) return 1;

	s68000context.interrupts[0] |= bit;
	s68000context.interrupts[level] = (uint8_t)vector;
	s68000context.interrupts[0] &= 0xfe;

	if (g_m68k_in_exec && g_m68k_io_cycle_counter >= 0) {
		g_m68k_cycles_leftover += (uint32_t)(g_m68k_io_cycle_counter + 1);
		g_m68k_io_cycle_counter = -1;
	}
	return 0;
}

int s68000init(void)
{
	memset(&s68000context, 0, sizeof(s68000context));
	g_m68k_buserr_flag = false;
	return 0;
}

unsigned s68000reset(void)
{
	for (int i = 0; i < 8; i++) {
		s68000context.dreg[i] = 0;
		s68000context.areg[i] = 0;
		s68000context.interrupts[i] = 0;
	}
	s68000context.asp = 0;
	s68000context.sr = 0x2700;
	s68000context.odometer = 0;
	s_reset_boot_map = true;
	g_m68k_buserr_flag = false;

	s68000context.areg[7] = m68k_read32(0x000000);
	s68000context.pc      = m68k_read32(0x000004) & 0xffffff;
	return 0;
}

void s68000flushInterrupts(void)
{
	if (!g_m68k_in_exec) {
		int cyc = m68k_check_interrupts();
		s68000context.odometer += (unsigned)cyc;
	}
}

int s68000fetch(unsigned address)
{
	return (int)m68k_read16(address);
}

} // extern "C"

uint8_t m68k_read8(uint32_t addr)
{
	addr &= 0xffffff;
	if (s_reset_boot_map && addr < 0x10000) {
		return (uint8_t)ReadByteC(0xff0000 | addr);
	}
	return (uint8_t)ReadByteC(addr);
}

uint16_t m68k_read16(uint32_t addr)
{
	addr &= 0xffffff;
	if (addr & 1) {
		s68000buserr(addr, 0x801d);
		return 0xffff;
	}
	if (s_reset_boot_map && addr < 0x10000) {
		return (uint16_t)ReadWordC(0xff0000 | addr);
	}
	return (uint16_t)ReadWordC(addr);
}

uint32_t m68k_read32(uint32_t addr)
{
	uint32_t hi = m68k_read16(addr);
	if (g_m68k_buserr_flag) return 0xffffffff;
	uint32_t lo = m68k_read16(addr + 2);
	return (hi << 16) | lo;
}

void m68k_write8(uint32_t addr, uint8_t val)
{
	addr &= 0xffffff;
	if (s_reset_boot_map && addr < 0x10000) {
		s_reset_boot_map = false;
	}
	WriteByteC(addr, val);
}

void m68k_write16(uint32_t addr, uint16_t val)
{
	addr &= 0xffffff;
	if (addr & 1) {
		s68000buserr(addr, 0x800d);
		return;
	}
	if (s_reset_boot_map && addr < 0x10000) {
		s_reset_boot_map = false;
	}
	WriteWordC(addr, val);
}

void m68k_write32(uint32_t addr, uint32_t val)
{
	m68k_write16(addr, (uint16_t)(val >> 16));
	if (g_m68k_buserr_flag) return;
	m68k_write16(addr + 2, (uint16_t)(val & 0xffff));
}

uint16_t m68k_fetch16(void)
{
	if (s_reset_boot_map && (s68000context.pc & 0xff0000) >= 0xfc0000) {
		s_reset_boot_map = false;
	}
	uint16_t w = m68k_read16(s68000context.pc);
	s68000context.pc = (s68000context.pc + 2) & 0xffffff;
	return w;
}

uint32_t m68k_fetch32(void)
{
	uint32_t hi = m68k_fetch16();
	uint32_t lo = m68k_fetch16();
	return (hi << 16) | lo;
}

void m68k_set_sr(uint16_t new_sr)
{
	bool old_s = (s68000context.sr & 0x2000) != 0;
	bool new_s = (new_sr & 0x2000) != 0;
	if (old_s != new_s) {
		uint32_t tmp = s68000context.areg[7];
		s68000context.areg[7] = s68000context.asp;
		s68000context.asp = tmp;
	}
	s68000context.sr = new_sr & 0xa71f;
	if (new_s) s_reset_boot_map = false;
}

void m68k_exception(int vector_num)
{
	s68000context.interrupts[0] &= 0xfe;
	uint16_t old_sr = s68000context.sr;
	uint32_t old_pc = s68000context.pc & 0xffffff;
	if (vector_num == 4 || vector_num == 8 || vector_num == 10 || vector_num == 11) {
		old_pc = (old_pc - 2) & 0xffffff;
	}

	if (!(s68000context.sr & 0x2000)) {
		uint32_t tmp = s68000context.areg[7];
		s68000context.areg[7] = s68000context.asp;
		s68000context.asp = tmp;
		s68000context.sr |= 0x2000;
	}
	s68000context.sr &= ~0x8000;

	uint32_t dest_pc = m68k_read32((uint32_t)vector_num * 4);

	s68000context.areg[7] -= 4;
	m68k_write32(s68000context.areg[7], old_pc);
	s68000context.areg[7] -= 2;
	m68k_write16(s68000context.areg[7], old_sr);

	s68000context.pc = dest_pc & 0xffffff;
}

void m68k_process_buserr(void)
{
	g_m68k_buserr_flag = false;
	bool is_addr = (s_buserr_stat & 0x8000) != 0;
	uint32_t stat = s_buserr_stat & 0x7fff;
	if (is_addr) s68000addrerrlog(s_buserr_addr, stat);
	else         s68000buserrlog(s_buserr_addr, stat);

	uint16_t old_sr = s68000context.sr;
	uint32_t old_pc = s68000context.pc & 0xffffff;
	if (!(s68000context.sr & 0x2000)) {
		uint32_t tmp = s68000context.areg[7];
		s68000context.areg[7] = s68000context.asp;
		s68000context.asp = tmp;
		s68000context.sr |= 0x2000;
	}
	s68000context.sr &= ~0x8000;

	uint32_t dest_pc = m68k_read32(is_addr ? 0x0c : 0x08);
	s68000context.areg[7] -= 4;
	m68k_write32(s68000context.areg[7], old_pc);
	s68000context.areg[7] -= 2;
	m68k_write16(s68000context.areg[7], old_sr);
	s68000context.areg[7] -= 2;
	m68k_write16(s68000context.areg[7], (uint16_t)(stat >> 16));
	s68000context.areg[7] -= 4;
	m68k_write32(s68000context.areg[7], s_buserr_addr);
	s68000context.areg[7] -= 2;
	m68k_write16(s68000context.areg[7], (uint16_t)(stat & 0xffff));

	s68000context.pc = dest_pc & 0xffffff;
}

int m68k_check_interrupts(void)
{
	uint8_t mask = (uint8_t)((s68000context.sr >> 8) & 7);
	for (int lv = 7; lv >= 1; lv--) {
		if (lv <= mask && lv != 7) break;
		uint8_t bit = (uint8_t)(1 << lv);
		if (s68000context.interrupts[0] & bit) {
			uint8_t vec = s68000context.interrupts[lv];
			s68000context.interrupts[0] &= (uint8_t)(~bit);
			m68k_exception(vec);
			s68000context.sr = (s68000context.sr & 0xf8ff) | (uint16_t)(lv << 8);
			s68000intack();
			return 44;
		}
	}
	return 0;
}
