#include "os.h"
#include "xm6.h"
#include "vm.h"
#include "config.h"
#include "filepath.h"
#include "render.h"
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
	int cur_w;
	int cur_h;
	bool valid;
};

static void init_default_config(Config& cfg, int sound_rate)
{
	memset(&cfg, 0, sizeof(cfg));
	cfg.system_clock = 0;      // 10MHz
	cfg.ram_size = 2;          // 2MB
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
	if (inst->vm) {
		inst->vm->Cleanup();
		delete inst->vm;
	}
	if (inst->opm_engine) {
		delete inst->opm_engine;
	}
	delete inst;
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

	// 60Hz (16,667us = 33,334 half-us) 基準で正確に1フレーム実行し、レンダラ同期を保つ
	inst->vm->Exec(33334);

	if (sound_buf && inst->opmif && inst->adpcm) {
		inst->opmif->ProcessBuf();
		OPMIF::opmbuf_t info;
		inst->opmif->GetBufInfo(&info);
		int src_n = (int)info.num;
		if (src_n > 0) {
			inst->snd_mix_buf.assign(src_n * 2, 0);
			inst->opmif->GetBuf(inst->snd_mix_buf.data(), src_n);
			inst->adpcm->GetBuf(inst->snd_mix_buf.data(), src_n);
			int out_rate = (sound_rate > 0) ? sound_rate : 22050;
			int dst_n = (int)((int64_t)src_n * out_rate / 44100);
			if (dst_n > max_samples) dst_n = max_samples;
			for (int i = 0; i < dst_n; i++) {
				int si = (int)((int64_t)i * src_n / dst_n);
				for (int ch = 0; ch < 2; ch++) {
					int32_t s = (int32_t)inst->snd_mix_buf[si * 2 + ch] * 5;
					if (s > 32767) s = 32767;
					else if (s < -32768) s = -32768;
					sound_buf[i * 2 + ch] = (int16_t)s;
				}
			}
			if (out_samples) *out_samples = dst_n;
		}
	}
}

void xm6_render_screen(void* handle, uint32_t* out_argb, int* out_w, int* out_h)
{
	XM6Instance* inst = (XM6Instance*)handle;
	if (!inst || !inst->valid || !inst->render) {
		if (out_w) *out_w = 768;
		if (out_h) *out_h = 512;
		return;
	}

	Render::render_t* wk = inst->render->GetWorkAddr();
	int w = wk->width;
	int h = wk->height;
	{ static int lw=0, lh=0, lhm=0; if (w!=lw || h!=lh || wk->h_mul!=lhm) { lw=w; lh=h; lhm=wk->h_mul; printf("[XM6 CRTC] w=%d h=%d h_mul=%d v_mul=%d lowres=%d mixtype=%d\n", w, h, wk->h_mul, wk->v_mul, wk->lowres, wk->mixtype);
		{
			static int fc = 0;
			if (w == 640 && wk->texttv && (++fc % 120 == 0)) {
				for (int row = 350; row < 380; row++) {
					int off = row * 128;
					bool nonzero = false;
					for (int b = 0; b < 128; b++) if (wk->texttv[off + b]) { nonzero = true; break; }
					if (nonzero) {
						printf("[TVRAM row=%d] ", row);
						for (int col = 0; col < 128; col += 8) printf("%02X%02X ", wk->texttv[off + col + 1], wk->texttv[off + col]);
						printf("\n");
						fflush(stdout);
						break;
					}
				}
			}
		} fflush(stdout); } }
	if (w < 128 || w > 1024) w = 768;
	if (h < 128 || h > 1024) h = 512;
	inst->cur_w = w;
	inst->cur_h = h;
	if (out_w) *out_w = w;
	if (out_h) *out_h = h;

	if (out_argb) {
		const DWORD* src = inst->mix_buf.data();
		for (int y = 0; y < h; y++) {
			memcpy(out_argb + y * w, src + y * 1024, w * sizeof(DWORD));
		}
	}
		inst->render->Complete();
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
	if (inst->vm) {
		inst->vm->Cleanup();
		delete inst->vm;
	}
	if (inst->opm_engine) {
		delete inst->opm_engine;
	}
	delete inst;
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

	// 60Hz (16,667us = 33,334 half-us) 基準で正確に1フレーム実行し、レンダラ同期を保つ
	inst->vm->Exec(33334);

	if (sound_buf && inst->opmif && inst->adpcm) {
		inst->opmif->ProcessBuf();
		OPMIF::opmbuf_t info;
		inst->opmif->GetBufInfo(&info);
		int src_n = (int)info.num;
		if (src_n > 0) {
			inst->snd_mix_buf.assign(src_n * 2, 0);
			inst->opmif->GetBuf(inst->snd_mix_buf.data(), src_n);
			inst->adpcm->GetBuf(inst->snd_mix_buf.data(), src_n);
			int out_rate = (sound_rate > 0) ? sound_rate : 22050;
			int dst_n = (int)((int64_t)src_n * out_rate / 44100);
			if (dst_n > max_samples) dst_n = max_samples;
			for (int i = 0; i < dst_n; i++) {
				int si = (int)((int64_t)i * src_n / dst_n);
				for (int ch = 0; ch < 2; ch++) {
					int32_t s = (int32_t)inst->snd_mix_buf[si * 2 + ch] * 5;
					if (s > 32767) s = 32767;
					else if (s < -32768) s = -32768;
					sound_buf[i * 2 + ch] = (int16_t)s;
				}
			}
			if (out_samples) *out_samples = dst_n;
		}
	}
}

void xm6_render_screen(void* handle, uint32_t* out_argb, int* out_w, int* out_h)
{
	XM6Instance* inst = (XM6Instance*)handle;
	if (!inst || !inst->valid || !inst->render) {
		if (out_w) *out_w = 768;
		if (out_h) *out_h = 512;
		return;
	}

	Render::render_t* wk = inst->render->GetWorkAddr();
	int w = wk->width;
	int h = wk->height;
	{ static int lw=0, lh=0, lhm=0; if (w!=lw || h!=lh || wk->h_mul!=lhm) { lw=w; lh=h; lhm=wk->h_mul; printf("[XM6 CRTC] w=%d h=%d h_mul=%d v_mul=%d lowres=%d mixtype=%d grptype=%d texten=%d grpen=%d%d%d%d\n", w, h, wk->h_mul, wk->v_mul, wk->lowres, wk->mixtype, wk->grptype, wk->texten, wk->grpen[0], wk->grpen[1], wk->grpen[2], wk->grpen[3]);
		{
			static int fc = 0;
			if (w == 640 && wk->texttv && (++fc % 120 == 0)) {
				for (int row = 350; row < 380; row++) {
					int off = row * 128;
					bool nonzero = false;
					for (int b = 0; b < 128; b++) if (wk->texttv[off + b]) { nonzero = true; break; }
					if (nonzero) {
						printf("[TVRAM row=%d] ", row);
						for (int col = 0; col < 128; col += 8) printf("%02X%02X ", wk->texttv[off + col + 1], wk->texttv[off + col]);
						printf("\n");
						fflush(stdout);
						break;
					}
				}
			}
		} fflush(stdout); } }
	if (w < 128 || w > 1024) w = 768;
	if (h < 128 || h > 1024) h = 512;
	inst->cur_w = w;
	inst->cur_h = h;
	if (out_w) *out_w = w;
	if (out_h) *out_h = h;

	if (out_argb) {
		const DWORD* src = inst->mix_buf.data();
		// HD=1(512モード)でCRTC表示幅が640に広がっている場合、512超の右端折り返し領域を黒マスク
		bool mask_over512 = (w == 640 && h == 400 && wk->h_mul == 1 && wk->v_mul == 1);
		for (int y = 0; y < h; y++) {
			uint32_t* dst = out_argb + y * w;
			if (mask_over512) {
				memcpy(dst, src + y * 1024, 512 * sizeof(DWORD));
				memset(dst + 512, 0, (w - 512) * sizeof(DWORD));
			} else {
				memcpy(dst, src + y * 1024, w * sizeof(DWORD));
			}
		}
	}
	{
		static DWORD ltx = 0xffffffff, lty = 0xffffffff;
		if (wk->textx != ltx || wk->texty != lty) {
			ltx = wk->textx; lty = wk->texty;
			printf("[TEXT SCRL CHANGED] w=%d h=%d textx=%u texty=%u\n", w, h, ltx, lty);
			fflush(stdout);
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

void xm6_clear_sram(void* handle)
{
	XM6Instance* inst = (XM6Instance*)handle;
	if (!inst || !inst->valid || !inst->sram) return;
	// SRAMファイルを削除して Init() を呼ぶことで標準値に再初期化
	if (inst->sram) {
    	// 既存の sram.dat がある場合は消去してから再初期化
    	inst->sram->WriteEnable(TRUE);
    	for (DWORD addr = 0xed0000; addr < 0xed0000 + (DWORD)(inst->sram->GetSize() * 1024); addr += 2) {
        	inst->sram->WriteWord(addr, 0x0000);
    	}
    	inst->sram->WriteEnable(FALSE);
    	inst->sram->Init();
	}
}
