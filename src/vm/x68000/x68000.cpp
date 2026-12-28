#include <stdint.h>
void xm6_set_joy(void* handle, int port, uint32_t joy_bits);
#include "x68000.h"
#include "xm6/xm6_bridge.h"
#include "../../emu.h"
#include "../../config.h"
#include <vector>
#include <deque>
#include <cstdio>

static std::deque<int16_t> s_snd_fifo;
static bool s_snd_primed = false;
static void* s_active_xm6 = nullptr;
extern "C" void* x68k_get_active_xm6() { return s_active_xm6; }

VM::VM(EMU* parent_emu) : VM_TEMPLATE(parent_emu)
{
	sound_rate = 44100;
	sound_samples = 735;
	s_sound_ptr = 0;
	cur_w = SCREEN_WIDTH;
	cur_h = SCREEN_HEIGHT;
	const _TCHAR* app_path = get_application_path();
	xm6 = xm6_create(app_path, sound_rate);
	s_active_xm6 = xm6;
}

VM::~VM()
{
	if (xm6) {
		if (s_active_xm6 == xm6) s_active_xm6 = nullptr;
		xm6_destroy(xm6);
		xm6 = nullptr;
	}
}

void VM::reset()
{
	s_snd_fifo.clear();
	s_snd_primed = false;
	if (xm6) xm6_reset(xm6);
}

void VM::run()
{
	if (!xm6) return;
	int16_t tmp[2048 * 2];
	int got = 0;
	if (emu && emu->get_osd()) {
		const uint32_t* jb = emu->get_osd()->get_joy_buffer();
		if (jb) { xm6_set_joy(xm6, 0, jb[0]); xm6_set_joy(xm6, 1, jb[1]); }
	}
	xm6_run_frame(xm6, sound_rate, tmp, 2048, &got);
	if (got > 0) {
		size_t max_q = (size_t)(sound_rate * 2);
		if (s_snd_fifo.size() > max_q) {
			size_t drop = (s_snd_fifo.size() - max_q / 2) & ~1u;
			s_snd_fifo.erase(s_snd_fifo.begin(), s_snd_fifo.begin() + drop);
		}
		s_snd_fifo.insert(s_snd_fifo.end(), tmp, tmp + got * 2);
	}
}

double VM::get_frame_rate()
{
	return xm6 ? xm6_get_fps(xm6) : FRAMES_PER_SEC;
}

static uint8_t vk_to_x68k(int vk)
{
	switch (vk) {
		case 0x1B: return 0x01;
		case '1': return 0x02; case '2': return 0x03; case '3': return 0x04; case '4': return 0x05;
		case '5': return 0x06; case '6': return 0x07; case '7': return 0x08; case '8': return 0x09;
		case '9': return 0x0A; case '0': return 0x0B;
		case 0xBD: return 0x0C; case 0xDE: return 0x0D; case 0xDC: return 0x0E;
		case 0x08: return 0x0F; case 0x09: return 0x10;
		case 'Q': return 0x11; case 'W': return 0x12; case 'E': return 0x13; case 'R': return 0x14;
		case 'T': return 0x15; case 'Y': return 0x16; case 'U': return 0x17; case 'I': return 0x18;
		case 'O': return 0x19; case 'P': return 0x1A;
		case 0xC0: return 0x1B; case 0xDB: return 0x1C; case 0x0D: return 0x1D;
		case 'A': return 0x1E; case 'S': return 0x1F; case 'D': return 0x20; case 'F': return 0x21;
		case 'G': return 0x22; case 'H': return 0x23; case 'J': return 0x24; case 'K': return 0x25;
		case 'L': return 0x26; case 0xBB: return 0x27; case 0xBA: return 0x28; case 0xDD: return 0x29;
		case 'Z': return 0x2A; case 'X': return 0x2B; case 'C': return 0x2C; case 'V': return 0x2D;
		case 'B': return 0x2E; case 'N': return 0x2F; case 'M': return 0x30;
		case 0xBC: return 0x31; case 0xBE: return 0x32; case 0xBF: return 0x33; case 0xE2: return 0x34;
		case 0x20: return 0x35; case 0x24: return 0x36; case 0x2E: return 0x37;
		case 0x22: return 0x38; case 0x21: return 0x39; case 0x23: return 0x3A;
		case 0x25: return 0x3B; case 0x26: return 0x3C; case 0x27: return 0x3D; case 0x28: return 0x3E;
		case 0x90: return 0x3F; case 0x6F: return 0x40; case 0x6A: return 0x41; case 0x6D: return 0x42;
		case 0x67: return 0x43; case 0x68: return 0x44; case 0x69: return 0x45; case 0x6B: return 0x46;
		case 0x64: return 0x47; case 0x65: return 0x48; case 0x66: return 0x49; case 0x92: return 0x4A;
		case 0x61: return 0x4B; case 0x62: return 0x4C; case 0x63: return 0x4D;
		case 0x60: return 0x4F; case 0x93: return 0x50; case 0x6E: return 0x51;
		case 0x7C: return 0x52; case 0x7D: return 0x53; case 0x7B: return 0x54;
		case 0x80: return 0x55; case 0x81: return 0x56; case 0x82: return 0x57;
		case 0x83: return 0x58; case 0x84: return 0x59;
		case 0x15: return 0x5A; case 0x86: return 0x5B; case 0x87: return 0x5C;
		case 0x85: return 0x5F; case 0x19: return 0x60;
		case 0x13: return 0x61; case 0x2C: return 0x62;
		case 0x70: return 0x63; case 0x71: return 0x64; case 0x72: return 0x65; case 0x73: return 0x66; case 0x74: return 0x67;
		case 0x75: return 0x68; case 0x76: return 0x69; case 0x77: return 0x6A; case 0x78: return 0x6B; case 0x79: return 0x6C;
		case 0x14: return 0x5D; case 0x2D: return 0x5E;
		case 0x10: return 0x70; case 0x11: return 0x71; case 0x12: return 0x72; case 0xA5: return 0x73;
		default: return 0;
	}
}

void VM::key_down(int code, bool repeat)
{
	uint8_t sc = vk_to_x68k(code);
	if (!repeat && xm6 && sc >= 0x01 && sc <= 0x73) {
		if ((sc >= 0x63 && sc <= 0x6C) || (sc >= 0x52 && sc <= 0x62) || sc == 0x21 || sc == 0x2D) {
			xm6_key_up(xm6, 0x70);
			xm6_key_up(xm6, 0x71);
			xm6_key_up(xm6, 0x72);
			xm6_key_up(xm6, 0x73);
		}
		xm6_key_down(xm6, sc);
	}
}

void VM::key_up(int code)
{
	uint8_t sc = vk_to_x68k(code);
	if (xm6 && sc >= 0x01 && sc <= 0x73) xm6_key_up(xm6, sc);
}

void VM::draw_screen()
{
	if (!emu || !xm6) return;
	static std::vector<uint32_t> argb_buf(1024 * 1024, 0);
	int w = 768, h = 512, h_scale = 1, v_scale = 1;
	// CRTCの実際の水平・垂直倍率(h_mul, v_mul)を取得してスケーリングする
	// (以前は w<=384 で無条件2倍化していたため、HD=1(512クロック)で横384ドット表示する
	//  ソフトのタイトル画面等で横だけ2倍に引き伸ばされ右側キャラが画面外へ切れていた)
	xm6_render_screen_ex(xm6, argb_buf.data(), &w, &h, &h_scale, &v_scale);

	int out_w = w * h_scale;
	if (out_w > SCREEN_WIDTH) out_w = SCREEN_WIDTH;
	int out_h = h * v_scale;
	if (out_h > SCREEN_HEIGHT) out_h = SCREEN_HEIGHT;

	if (out_w != cur_w || out_h != cur_h) {
		cur_w = out_w;
		cur_h = out_h;
		// 解像度切替時に古い画面サイズの残像が残らないようバッファ全体を黒クリア
		for (int cy = 0; cy < SCREEN_HEIGHT; cy++) {
			scrntype_t* cdst = emu->get_screen_buffer(cy);
			if (cdst) memset(cdst, 0, sizeof(scrntype_t) * SCREEN_WIDTH);
		}
		// X68000実機モニターの4:3アスペクト比を維持しつつ、横長モード(768x512等)でも全領域を表示
		int asp_h = (out_h < 512) ? 512 : out_h;
		int asp_w = (out_w > (asp_h * 4 / 3)) ? out_w : (asp_h * 4 / 3);
		emu->set_vm_screen_size(out_w, out_h, out_w, out_h, asp_w, asp_h);
	}

	for (int y = 0; y < out_h; y++) {
		scrntype_t* dst = emu->get_screen_buffer(y);
		if (!dst) continue;
		int src_y = y / v_scale;
		const uint32_t* src = &argb_buf[src_y * w];
		for (int x = 0; x < out_w; x++) {
			uint32_t c = src[x / h_scale];
			uint8_t r = (c >> 16) & 0xff;
			uint8_t g = (c >> 8) & 0xff;
			uint8_t b = c & 0xff;
			dst[x] = RGB_COLOR(r, g, b);
		}
	}
}

void VM::initialize_sound(int rate, int samples)
{
	// 【修正理由】FM音源(YM2151)およびADPCMの内部生成レート(44.1kHz)と一致させ、
	// 不要なダウンサンプリングによる折り返し歪み・位相誤差を排除する。
	sound_rate = (rate >= 44100) ? rate : 44100;
	sound_samples = (samples > 0 && samples <= 1024) ? samples : 1024;
	if (xm6) xm6_set_sound_rate(xm6, sound_rate);
}

uint16_t* VM::create_sound(int* extra_frames)
{
	static std::vector<uint16_t> out_buf;
	if (extra_frames) *extra_frames = 0;
	int n = sound_samples;
	if (n <= 0) return nullptr;
	// 【根本修正】オーディオ出力が要求するサンプル数(n)に対してFIFO残量が不足している場合、
	// nullptrで諦めずその場でVMを追加駆動(run)してサンプルを補充し、extra_framesを返す。
	// これによりオーディオDACの実クロック(44.1kHz)にVMが自動追従し、時間経過によるキュー枯渇(音切れ)を根絶する。
	int guard = 0;
	while ((int)(s_snd_fifo.size() / 2) < n && guard < 4) {
		run();
		if (extra_frames) (*extra_frames)++;
		guard++;
	}
	if ((int)(s_snd_fifo.size() / 2) < n) {
		return nullptr;
	}
	out_buf.resize(n * 2);
	for (int i = 0; i < n; i++) {
		out_buf[i * 2 + 0] = (uint16_t)s_snd_fifo.front(); s_snd_fifo.pop_front();
		out_buf[i * 2 + 1] = (uint16_t)s_snd_fifo.front(); s_snd_fifo.pop_front();
	}
	return out_buf.data();
}

int VM::get_sound_buffer_ptr()
{
	return (int)(s_snd_fifo.size() / 2);
}

void VM::set_sound_device_volume(int ch, int decibel_l, int decibel_r) {}

void VM::open_floppy_disk(int drv, const _TCHAR* file_path, int bank) { if (xm6) xm6_open_fdd(xm6, drv, file_path, bank); }
void VM::close_floppy_disk(int drv) { if (xm6) xm6_close_fdd(xm6, drv); }
bool VM::is_floppy_disk_inserted(int drv) { return xm6 ? xm6_is_fdd_inserted(xm6, drv) : false; }
void VM::is_floppy_disk_protected(int drv, bool value) { if (xm6) xm6_set_fdd_protect(xm6, drv, value); }
bool VM::is_floppy_disk_protected(int drv) { return xm6 ? xm6_is_fdd_protect(xm6, drv) : false; }
uint32_t VM::is_floppy_disk_accessed() { return xm6 ? xm6_get_fdd_access(xm6) : 0; }

void VM::open_hard_disk(int drv, const _TCHAR* file_path) { if (xm6) xm6_open_hdd(xm6, drv, file_path); }
void VM::close_hard_disk(int drv) { if (xm6) xm6_close_hdd(xm6, drv); }
bool VM::is_hard_disk_inserted(int drv) { return xm6 ? xm6_is_hdd_inserted(xm6, drv) : false; }
uint32_t VM::is_hard_disk_accessed() { return xm6 ? xm6_get_hdd_access(xm6) : 0; }

void VM::open_compact_disc(int drv, const _TCHAR* file_path) { if (xm6 && drv == 0) xm6_open_cd(xm6, file_path); }
void VM::close_compact_disc(int drv) { if (xm6 && drv == 0) xm6_close_cd(xm6); }
bool VM::is_compact_disc_inserted(int drv) { return (xm6 && drv == 0) ? xm6_is_cd_inserted(xm6) : false; }
uint32_t VM::is_compact_disc_accessed() { return 0; }

bool VM::is_frame_skippable() { return false; }
void VM::update_config() {}
bool VM::process_state(FILEIO* state_fio, bool loading) { return true; }
