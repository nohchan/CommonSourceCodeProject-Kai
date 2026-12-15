#include "os.h"
#include "xm6.h"
#include "vm.h"
#include "config.h"
#include "filepath.h"
#include "render.h"
#include "crtc.h"
#include "opmif.h"
#include "opm.h"
#include "adpcm.h"
#include "fdd.h"
#include "sasi.h"
#include "scsi.h"
#include "keyboard.h"
#include "mouse.h"
#include "ppi.h"
#include "sram.h"
#include "memory.h"
#include "xm6_bridge.h"
#include <vector>
#include <cstdio>
#include <cstdarg>
#include <unistd.h>

static char s_log_path[512] = {0};

static void boot_log(const char* fmt, ...)
{
	if (!s_log_path[0]) return;
	FILE* fp = fopen(s_log_path, "a");
	if (!fp) return;
	va_list ap;
	va_start(ap, fmt);
	vfprintf(fp, fmt, ap);
	va_end(ap);
	fprintf(fp, "\n");
	fflush(fp);
	fclose(fp);
}

struct XM6Instance {
	VM* vm;
	Config cfg;
	FM::OPM* opm_engine;
	Render* render;
	OPMIF* opmif;
	ADPCM* adpcm;
	FDD* fdd;
	SASI* sasi;
	SCSI* scsi;
	Keyboard* kbd;
	Mouse* mouse;
	PPI* ppi;
	SRAM* sram;
	Memory* mem;
	std::vector<DWORD> mix_buf;
	std::vector<DWORD> snd_mix_buf;
	int sound_rate;
	int cur_w;
	int cur_h;
	bool valid;
};

static void init_default_config(Config& cfg, int sound_rate)
{
	memset(&cfg, 0, sizeof(cfg));
	cfg.system_clock = 0;      // 10MHz
	cfg.ram_size = 1;          // 1: 2MB (0:1MB, 1:2MB, 2:4MB, 6:12MB)
	cfg.ram_sramsync = TRUE;
	cfg.mpu_fullspeed = FALSE;
	cfg.vm_fullspeed = FALSE;

	cfg.sound_device = 1;
	cfg.sample_rate = (sound_rate == 48000) ? 2 : 1; // 1:44.1kHz, 2:48kHz
	cfg.primary_buffer = 100;
	cfg.polling_buffer = 20;
	cfg.adpcm_interp = TRUE;
	cfg.aspect_stretch = TRUE;

	cfg.master_volume = 100;
	cfg.fm_enable = TRUE;
	cfg.fm_volume = 80;
	cfg.adpcm_enable = TRUE;
	cfg.adpcm_volume = 80;

	cfg.kbd_connect = TRUE;
	cfg.mouse_speed = 5;
	cfg.mouse_port = 0;
	cfg.joy_type[0] = 2;
	cfg.joy_type[1] = 1;

	cfg.sasi_drives = 2;
	cfg.sasi_sramsync = TRUE;
	cfg.sasi_parity = TRUE;
	cfg.sxsi_drives = 0;

	cfg.mem_type = Memory::SASI;
	cfg.scsi_ilevel = 2;
	cfg.scsi_drives = 2;
	cfg.scsi_sramsync = TRUE;

	cfg.floppy_speed = FALSE;
	cfg.floppy_led = TRUE;
	cfg.rend_thres = 1;
	cfg.rend_refresh = FALSE;
	cfg.update_boot = TRUE;
}

void* xm6_create(const char* rom_dir, int sound_rate)
{
	if (rom_dir && rom_dir[0]) {
		snprintf(s_log_path, sizeof(s_log_path), "%s%sboot_log.txt",
			rom_dir, (rom_dir[strlen(rom_dir) - 1] == '/') ? "" : "/");
		FILE* fp = fopen(s_log_path, "w");
		if (fp) {
			fprintf(fp, "=== X68000 Boot Log ===\n");
			fclose(fp);
		}
	}
	boot_log("[1] xm6_create start: rom_dir=%s, sound_rate=%d", rom_dir ? rom_dir : "NULL", sound_rate);

	XM6Instance* inst = new XM6Instance();
	inst->valid = false;
	inst->vm = nullptr;
	inst->opm_engine = nullptr;
	inst->render = nullptr;
	inst->opmif = nullptr;
	inst->adpcm = nullptr;
	inst->fdd = nullptr;
	inst->sasi = nullptr;
	inst->scsi = nullptr;
	inst->kbd = nullptr;
	inst->mouse = nullptr;
	inst->ppi = nullptr;
	inst->sram = nullptr;
	inst->mem = nullptr;
	inst->sound_rate = (sound_rate > 0) ? sound_rate : 44100;
	inst->cur_w = 768;
	inst->cur_h = 512;
	inst->mix_buf.assign(1024 * 1024, 0);
	boot_log("[2] XM6Instance allocated");

	if (rom_dir && rom_dir[0]) {
		Filepath::SetSystemDir(rom_dir);
		Filepath::SetDefaultDir(rom_dir);
	}
	boot_log("[3] Filepath dirs set");

	init_default_config(inst->cfg, sound_rate);
	boot_log("[4] init_default_config done");

	inst->vm = new VM();
	boot_log("[5] new VM() done");

	inst->vm->SetVersion(2, 5);
	BOOL init_ok = inst->vm->Init();
	boot_log("[6] vm->Init() returned %d", (int)init_ok);

	if (!init_ok) {
		boot_log("[6a] vm->Init() failed (missing ROM?), waiting safely");
		return inst;
	}

	inst->render = (Render*)inst->vm->SearchDevice(MAKEID('R', 'E', 'N', 'D'));
	inst->opmif  = (OPMIF*)inst->vm->SearchDevice(MAKEID('O', 'P', 'M', ' '));
	inst->adpcm  = (ADPCM*)inst->vm->SearchDevice(MAKEID('A', 'P', 'C', 'M'));
	inst->fdd    = (FDD*)inst->vm->SearchDevice(MAKEID('F', 'D', 'D', ' '));
	inst->sasi   = (SASI*)inst->vm->SearchDevice(MAKEID('S', 'A', 'S', 'I'));
	inst->scsi   = (SCSI*)inst->vm->SearchDevice(MAKEID('S', 'C', 'S', 'I'));
	inst->kbd    = (Keyboard*)inst->vm->SearchDevice(MAKEID('K', 'E', 'Y', 'B'));
	inst->mouse  = (Mouse*)inst->vm->SearchDevice(MAKEID('M', 'O', 'U', 'S'));
	inst->ppi    = (PPI*)inst->vm->SearchDevice(MAKEID('P', 'P', 'I', ' '));
	inst->sram   = (SRAM*)inst->vm->SearchDevice(MAKEID('S', 'R', 'A', 'M'));
	inst->mem    = (Memory*)inst->vm->SearchDevice(MAKEID('M', 'E', 'M', ' '));
	boot_log("[7] SearchDevice done: render=%p opmif=%p adpcm=%p mem=%p",
		inst->render, inst->opmif, inst->adpcm, inst->mem);

	inst->opm_engine = new FM::OPM();
	DWORD rate = (sound_rate > 0) ? (DWORD)sound_rate : 44100;
	inst->opm_engine->Init(4000000, rate, TRUE);
	inst->opm_engine->Reset();
	if (inst->opmif) {
		inst->opm_engine->SetVolume(0);
		inst->opmif->SetEngine(inst->opm_engine);
		inst->opmif->InitBuf(rate);
		inst->opmif->EnableFM(TRUE);
	}
	if (inst->adpcm) {
		inst->adpcm->InitBuf(rate);
		inst->adpcm->SetVolume(52);
		inst->adpcm->EnableADPCM(TRUE);
	}
	if (inst->render) {
		inst->render->SetMixBuf(inst->mix_buf.data(), 1024, 1024);
		inst->render->EnableAct(TRUE);
		inst->render->Complete();
	}

	// 既存の sram.dat が存在する場合、$ED0008-$ED000B に記録されている前回のRAM容量を読み取り
	// cfg.ram_size (0:1MB, 1:2MB, 2:4MB, 3:6MB, 4:8MB, 5:10MB, 6:12MB) へ自動復元する
	if (inst->sram) {
		DWORD ram_bytes = (inst->sram->GetMemSw(0x08) << 24)
		                | (inst->sram->GetMemSw(0x09) << 16)
		                | (inst->sram->GetMemSw(0x0a) << 8)
		                | (inst->sram->GetMemSw(0x0b));
		int saved_mb = (int)(ram_bytes >> 20);
		if (saved_mb == 1) inst->cfg.ram_size = 0;
		else if (saved_mb == 2) inst->cfg.ram_size = 1;
		else if (saved_mb == 4) inst->cfg.ram_size = 2;
		else if (saved_mb == 6) inst->cfg.ram_size = 3;
		else if (saved_mb == 8) inst->cfg.ram_size = 4;
		else if (saved_mb == 10) inst->cfg.ram_size = 5;
		else if (saved_mb == 12) inst->cfg.ram_size = 6;
	}

	inst->vm->ApplyCfg(&inst->cfg);
	inst->vm->Reset();
	inst->valid = true;
	boot_log("[10] xm6_create complete");
	return inst;
}

void xm6_destroy(void* handle)
{
	XM6Instance* inst = (XM6Instance*)handle;
	if (!inst) return;
	// 終了時にFD1/FD2の書き込みキャッシュをディスクイメージ(.xdf/.dim等)へ確実に書き戻す
	if (inst->valid && inst->fdd) {
		inst->fdd->Eject(0, TRUE);
		inst->fdd->Eject(1, TRUE);
	}
	if (inst->vm) {
		inst->vm->Cleanup();
		delete inst->vm;
	}
	if (inst->opm_engine) {
		delete inst->opm_engine;
	}
	delete inst;
}

void xm6_set_sound_rate(void* handle, int sound_rate)
{
	XM6Instance* inst = (XM6Instance*)handle;
	if (!inst || sound_rate <= 0) return;
	inst->sound_rate = sound_rate;
}

double xm6_get_fps(void* handle)
{
	XM6Instance* inst = (XM6Instance*)handle;
	if (!inst || !inst->valid || !inst->vm) return 55.46;
	CRTC* crtc = (CRTC*)inst->vm->SearchDevice(MAKEID('C', 'R', 'T', 'C'));
	if (crtc) {
		DWORD h_hz = 0, v_hz = 0;
		crtc->GetHVHz(&h_hz, &v_hz);
		if (v_hz >= 2000 && v_hz <= 12000) return (double)v_hz / 100.0;
	}
	return 55.46;
}

void xm6_reset(void* handle)
{
	XM6Instance* inst = (XM6Instance*)handle;
	if (!inst || !inst->valid) return;
	inst->vm->ApplyCfg(&inst->cfg);
	inst->vm->Reset();
	if (inst->render) inst->render->Complete();
}

void xm6_run_frame(void* handle, int sound_rate, int16_t* sound_buf, int max_samples, int* out_samples)
{
	if (out_samples) *out_samples = 0;
	XM6Instance* inst = (XM6Instance*)handle;
	if (!inst || !inst->valid || !inst->vm) return;

	// 現在のCRTC垂直同期周波数(55.46Hz等)に厳密に一致する半マイクロ秒(hus)だけVMを実行する
	// (固定値33334=60Hzのままだと55.46Hz時に毎フレーム約8%音声が不足してプチノイズ・引っかかりの原因になる)
	double fps = xm6_get_fps(handle);
	if (fps < 20.0 || fps > 120.0) fps = 55.46;
	DWORD hus = (DWORD)(2000000.0 / fps + 0.5);
	inst->vm->Exec(hus);

	if (sound_buf && inst->opmif && inst->adpcm) {
		inst->opmif->ProcessBuf();
		OPMIF::opmbuf_t info;
		inst->opmif->GetBufInfo(&info);
		int src_n = (int)info.num;
		if (src_n > 0) {
			if (src_n > max_samples) src_n = max_samples;
			// 前フレーム末尾の1サンプルを先頭([0])に保持し、今回分を[1..src_n]へ格納することで
			// フレーム境界をまたぐ線形補間でも1サンプルも欠落させず位相を完全連続にする
			if ((int)inst->snd_mix_buf.size() < (src_n + 1) * 2) {
				inst->snd_mix_buf.resize((src_n + 1) * 2);
			}
			static int32_t s_prev_sample[2] = { 0, 0 };
			inst->snd_mix_buf[0] = (DWORD)s_prev_sample[0];
			inst->snd_mix_buf[1] = (DWORD)s_prev_sample[1];
			memset(inst->snd_mix_buf.data() + 2, 0, src_n * 2 * sizeof(DWORD));
			inst->opmif->GetBuf(inst->snd_mix_buf.data() + 2, src_n);
			inst->adpcm->GetBuf(inst->snd_mix_buf.data() + 2, src_n);
			// OPMとADPCMのバッファ進行量を同期させ、ADPCMのオーバーラン・遅延を防止する
			inst->adpcm->Wait(src_n);

			int out_rate = (sound_rate > 0) ? sound_rate : inst->sound_rate;
			if (out_rate <= 0) out_rate = 22050;
			static double s_phase = 0.0;
			double step = 44100.0 / (double)out_rate;
			int dst_n = 0;
			while (s_phase < (double)src_n && dst_n < max_samples) {
				int i0 = (int)s_phase;
				int i1 = i0 + 1;
				double frac = s_phase - (double)i0;
				for (int ch = 0; ch < 2; ch++) {
					double v = (double)(int32_t)inst->snd_mix_buf[i0 * 2 + ch] * (1.0 - frac)
					         + (double)(int32_t)inst->snd_mix_buf[i1 * 2 + ch] * frac;
					int32_t sv = (int32_t)(v * 5.0);
					if (sv > 32767) sv = 32767;
					else if (sv < -32768) sv = -32768;
					sound_buf[dst_n * 2 + ch] = (int16_t)sv;
				}
				dst_n++;
				s_phase += step;
			}
			s_phase -= (double)src_n;
			if (s_phase < 0.0) s_phase = 0.0;
			s_prev_sample[0] = (int32_t)inst->snd_mix_buf[src_n * 2 + 0];
			s_prev_sample[1] = (int32_t)inst->snd_mix_buf[src_n * 2 + 1];
			if (out_samples) *out_samples = dst_n;
		}
	}
}

// ポーズ中のデバッグレイヤ即時再合成関数(render.cpp定義)
extern "C" void x68k_render_force_dbg(Render* r);

void xm6_render_screen(void* handle, uint32_t* out_argb, int* out_w, int* out_h)
{
	XM6Instance* inst = (XM6Instance*)handle;
	if (!inst || !inst->valid || !inst->render) {
		if (out_w) *out_w = 768;
		if (out_h) *out_h = 512;
		return;
	}
	// ポーズ中に Delete/Home/End/PageUp でデバッグマスクが変更された場合は即座に再合成する
	x68k_render_force_dbg(inst->render);
	Render::render_t* wk = inst->render->GetWorkAddr();
	int w = wk->width;
	int h = wk->height;
	if (w < 128 || w > 1024) w = 768;
	if (h < 128 || h > 1024) h = 512;
	inst->cur_w = w;
	inst->cur_h = h;
	if (out_w) *out_w = w;
	if (out_h) *out_h = h;

	if (out_argb) {
		const DWORD* src = inst->mix_buf.data();
		int x_off = 0;
		if (w == 640 && h == 400 && wk->h_mul == 1 && wk->v_mul == 1) {
			int min_x = 1024, max_x = -1;
			for (int y = 0; y < h; y += 2) {
				const DWORD* row = src + y * 1024;
				for (int x = 0; x < 768; x++) {
					if ((row[x] & 0x00ffffff) != 0) {
						if (x < min_x) min_x = x;
						if (x > max_x) max_x = x;
					}
				}
			}
			if (max_x >= min_x) {
				int cx = (min_x + max_x + 1) / 2;
				x_off = cx - (w / 2);
				if (x_off < 0) x_off = 0;
				if (x_off > 128) x_off = 128;
			}
		}
		for (int y = 0; y < h; y++) {
			memcpy(out_argb + y * w, src + y * 1024 + x_off, w * sizeof(DWORD));
		}
	}
	inst->render->Complete();
}

void xm6_open_fdd(void* handle, int drv, const char* path, int bank)
{
	XM6Instance* inst = (XM6Instance*)handle;
	if (!inst || !inst->valid || !inst->fdd || drv < 0 || drv >= 2) return;
	if (inst->fdd->GetStatus(drv) & FDST_INSERT) {
		inst->fdd->Eject(drv, TRUE);
	}
	Filepath fp;
	fp.SetPath(path);
	inst->fdd->Open(drv, fp, bank);
}

void xm6_close_fdd(void* handle, int drv)
{
	XM6Instance* inst = (XM6Instance*)handle;
	if (!inst || !inst->valid || !inst->fdd || drv < 0 || drv >= 2) return;
	inst->fdd->Eject(drv, TRUE);
}

bool xm6_is_fdd_inserted(void* handle, int drv)
{
	XM6Instance* inst = (XM6Instance*)handle;
	if (!inst || !inst->valid || !inst->fdd || drv < 0 || drv >= 2) return false;
	return (inst->fdd->GetStatus(drv) & FDST_INSERT) != 0;
}

void xm6_set_fdd_protect(void* handle, int drv, bool protect)
{
	XM6Instance* inst = (XM6Instance*)handle;
	if (!inst || !inst->valid || !inst->fdd || drv < 0 || drv >= 2) return;
	inst->fdd->WriteP(drv, protect ? TRUE : FALSE);
}

bool xm6_is_fdd_protect(void* handle, int drv)
{
	XM6Instance* inst = (XM6Instance*)handle;
	if (!inst || !inst->valid || !inst->fdd || drv < 0 || drv >= 2) return false;
	return inst->fdd->IsWriteP(drv) != FALSE;
}

uint32_t xm6_get_fdd_access(void* handle)
{
	XM6Instance* inst = (XM6Instance*)handle;
	if (!inst || !inst->valid || !inst->fdd) return 0;
	uint32_t mask = 0;
	if (inst->fdd->GetStatus(0) & FDST_ACCESS) mask |= 1;
	if (inst->fdd->GetStatus(1) & FDST_ACCESS) mask |= 2;
	return mask;
}

void xm6_open_hdd(void* handle, int drv, const char* path)
{
	XM6Instance* inst = (XM6Instance*)handle;
	if (!inst || !inst->valid || !inst->sasi || drv < 0 || drv >= 2) return;
	strncpy(inst->cfg.sasi_file[drv], path ? path : "", FILEPATH_MAX - 1);
	inst->cfg.sasi_file[drv][FILEPATH_MAX - 1] = '\0';
	inst->sasi->ApplyCfg(&inst->cfg);
	inst->sasi->Construct();
}

void xm6_close_hdd(void* handle, int drv)
{
	xm6_open_hdd(handle, drv, "");
}

bool xm6_is_hdd_inserted(void* handle, int drv)
{
	XM6Instance* inst = (XM6Instance*)handle;
	if (!inst || !inst->valid || drv < 0 || drv >= 2) return false;
	return inst->cfg.sasi_file[drv][0] != '\0';
}

uint32_t xm6_get_hdd_access(void* handle)
{
	XM6Instance* inst = (XM6Instance*)handle;
	if (!inst || !inst->valid || !inst->sasi) return 0;
	return inst->sasi->IsBusy() ? 1 : 0;
}

void xm6_open_cd(void* handle, const char* path)
{
	XM6Instance* inst = (XM6Instance*)handle;
	if (!inst || !inst->valid || !inst->scsi) return;
	Filepath fp;
	fp.SetPath(path);
	inst->scsi->Open(fp, FALSE);
}

void xm6_close_cd(void* handle)
{
	XM6Instance* inst = (XM6Instance*)handle;
	if (!inst || !inst->valid || !inst->scsi) return;
	inst->scsi->Eject(TRUE, FALSE);
}

bool xm6_is_cd_inserted(void* handle)
{
	XM6Instance* inst = (XM6Instance*)handle;
	if (!inst || !inst->valid || !inst->scsi) return false;
	return inst->scsi->IsValid(FALSE) != FALSE;
}

void xm6_key_down(void* handle, int scancode)
{
	XM6Instance* inst = (XM6Instance*)handle;
	if (!inst || !inst->valid || !inst->kbd) return;
	inst->kbd->MakeKey((DWORD)scancode);
}

void xm6_key_up(void* handle, int scancode)
{
	XM6Instance* inst = (XM6Instance*)handle;
	if (!inst || !inst->valid || !inst->kbd) return;
	inst->kbd->BreakKey((DWORD)scancode);
}

void xm6_set_joy(void* handle, int port, uint32_t joy_bits)
{
	XM6Instance* inst = (XM6Instance*)handle;
	if (!inst || !inst->valid || !inst->ppi || port < 0 || port >= 2) return;
	PPI::joyinfo_t info;
	memset(&info, 0, sizeof(info));
	info.axis[0] = 0x00000000;
	info.axis[1] = 0x00000000;
	info.axis[2] = 0x00000000;
	info.axis[3] = 0x00000000;
	if (joy_bits & 0x04) info.axis[0] = 0xfffff800; // LEFT (-2048)
	if (joy_bits & 0x08) info.axis[0] = 0x000007ff; // RIGHT (+2047)
	if (joy_bits & 0x01) info.axis[1] = 0xfffff800; // UP (-2048)
	if (joy_bits & 0x02) info.axis[1] = 0x000007ff; // DOWN (+2047)
	info.button[0] = (joy_bits & 0x20) ? TRUE : FALSE; // X -> ~0x40 (Trigger B / Cancel)
	info.button[1] = (joy_bits & 0x10) ? TRUE : FALSE; // Z/Space -> ~0x20 (Trigger A / Fire / Decide)
	for (int b = 2; b < 8; b++) {
		info.button[b] = (joy_bits & (1u << (4 + b))) ? TRUE : FALSE;
	}
	inst->ppi->SetJoyInfo(port, &info);
}

void xm6_mouse_move(void* handle, int dx, int dy, bool left_btn, bool right_btn)
{
	XM6Instance* inst = (XM6Instance*)handle;
	if (!inst || !inst->valid || !inst->mouse) return;
	inst->mouse->SetMouse(dx, dy, left_btn ? TRUE : FALSE, right_btn ? TRUE : FALSE);
}

static void sync_sram_ram_size(XM6Instance* inst)
{
	if (!inst || !inst->sram) return;
	int idx = (inst->cfg.ram_size < 0) ? 0 : ((inst->cfg.ram_size > 6) ? 6 : inst->cfg.ram_size);
	int mb = (idx == 0) ? 1 : (idx * 2);
	inst->sram->SetMemSw(0x08, 0x00);
	inst->sram->SetMemSw(0x09, (DWORD)(mb << 4));
	inst->sram->SetMemSw(0x0a, 0x00);
	inst->sram->SetMemSw(0x0b, 0x00);
}

void xm6_clear_sram(void* handle)
{
	XM6Instance* inst = (XM6Instance*)handle;
	if (!inst || !inst->valid || !inst->sram) return;
	Filepath fp; fp.SysFile(Filepath::SRAM); unlink(fp.GetPath());
	inst->sram->WriteEnable(TRUE);
	for (DWORD addr = 0xed0000; addr < 0xed0000 + (DWORD)(inst->sram->GetSize() * 1024); addr += 2) {
		inst->sram->WriteWord(addr, 0xffff);
	}
	inst->sram->WriteEnable(FALSE);
	sync_sram_ram_size(inst);
}

int xm6_get_ram_size(void* handle) {
	XM6Instance* inst = (XM6Instance*)handle;
	return inst ? inst->cfg.ram_size : 1;
}

void xm6_set_ram_size(void* handle, int ram_idx) {
	XM6Instance* inst = (XM6Instance*)handle;
	if (!inst) return;
	inst->cfg.ram_size = (ram_idx < 0) ? 0 : ((ram_idx > 6) ? 6 : ram_idx);
	if (inst->valid && inst->vm) { inst->vm->ApplyCfg(&inst->cfg); sync_sram_ram_size(inst); }
}

bool xm6_get_floppy_speed(void* handle) {
	XM6Instance* inst = (XM6Instance*)handle;
	return inst ? (inst->cfg.floppy_speed != FALSE) : false;
}

void xm6_set_floppy_speed(void* handle, bool fast) {
	XM6Instance* inst = (XM6Instance*)handle;
	if (!inst) return;
	inst->cfg.floppy_speed = fast ? TRUE : FALSE;
	if (inst->valid && inst->vm) inst->vm->ApplyCfg(&inst->cfg);
}

int xm6_get_joy_type(void* handle, int port) {
	XM6Instance* inst = (XM6Instance*)handle;
	return (inst && port >= 0 && port < 2) ? inst->cfg.joy_type[port] : 1;
}

void xm6_set_joy_type(void* handle, int port, int joy_type) {
	XM6Instance* inst = (XM6Instance*)handle;
	if (!inst || port < 0 || port >= 2) return;
	inst->cfg.joy_type[port] = joy_type;
	if (inst->valid && inst->vm) inst->vm->ApplyCfg(&inst->cfg);
}

bool xm6_create_blank_xdf(const char* path) {
	if (!path || !path[0]) return false;
	FILE* fp = fopen(path, "wb");
	if (!fp) return false;
	const size_t total_size = 77 * 2 * 8 * 1024;
	std::vector<uint8_t> buf(total_size, 0xe5);
	size_t written = fwrite(buf.data(), 1, total_size, fp);
	fclose(fp);
	return written == total_size;
}
