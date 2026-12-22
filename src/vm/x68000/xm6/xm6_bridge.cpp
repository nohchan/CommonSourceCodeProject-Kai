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
extern void cscp_set_disk_writable_allowed(const char* file_path, bool allowed);
#include <vector>
#include <cstdio>
#include <cstdarg>
#include <unistd.h>
#include <strings.h>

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
	int mouse_x;
	int mouse_y;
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
	cfg.mouse_speed = 128;
	cfg.mouse_port = 1;
	cfg.joy_type[0] = 2;
	cfg.joy_type[1] = 1;

	// 【修正意図】HDD未マウント時はSASI接続台数を0にし、SRAM($ED005A)に存在しないHDDが記録されて
	// IPL起動時に「エラーが発生しました」になるのを防ぐ(マウント時に実台数へ自動更新する)
	cfg.sasi_drives = 0;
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
	inst->mouse_x = 0;
	inst->mouse_y = 0;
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
	// 【変更意図】起動時・リセット時にSRAMの起動デバイス設定($ED0018-$ED0019)を強制上書きしない。
	// SWITCH.X で設定した起動デバイス(STD / HD0 / SCSI0等)をsram.datのまま維持し、実機準拠の動作とする。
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
	// 【修正理由】コールドリセット(電源再投入相当)時はSRAMの起動デバイス設定($ED0018-$ED0019)を標準(STD:0x0000)へ戻し、
	// ウォームリセット用ジャンプ先($ED0010-$ED0017)およびメインRAM全体を0クリアすることで、
	// ソフトが仕掛けたリセットフックによるFDD強制イジェクトを防ぎ、必ずディスクをセットしたままFD1(またはHDD)から起動する
	if (inst->sram) {
		for (DWORD off = 0x10; off <= 0x19; off++) {
			inst->sram->SetMemSw(off, 0x00);
		}
	}
	if (inst->mem) {
		DWORD ram_bytes = (inst->cfg.ram_size == 0) ? 0x100000 : ((DWORD)inst->cfg.ram_size * 0x200000);
		for (DWORD a = 0; a < ram_bytes; a += 2) {
			inst->mem->WriteWord(a, 0);
		}
	}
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
	{
		// セルフテスト終了後およびコンフィグ画面復帰後の画面ON維持・同期進行・コインエッジ反映
		static bool s_test_screen_seen = false;
		static bool s_post_test_active = false;
		static BYTE s_prev_coin_port = 0;
		static BYTE s_prev_cred_val = 0;
		static bool s_prev_f6_key = false;
		if (inst->mem) {
			BYTE vr2l = inst->mem->ReadOnly(0xe82601);
			if (vr2l == 0x7f && inst->mem->ReadOnly(0x09b4cc) == 0x00) {
				s_test_screen_seen = true;
			}
			if (s_test_screen_seen && (vr2l == 0x10 || vr2l == 0x00) && inst->mem->ReadOnly(0x09b4cc) == 0xff) {
				s_post_test_active = true;
			}
			if (s_post_test_active) {
				// テスト終了後(0x10)やコンフィグ復帰後(0x00)にSON=0のままロックされるのを防ぎ表示ON(0x7f)を保つ
				BYTE cur_vr2l = inst->mem->ReadOnly(0xe82601);
				if (cur_vr2l == 0x10 || cur_vr2l == 0x00) {
					inst->mem->WriteByte(0xe82601, 0x7f);
				}
				// タイトル・デモモード開始前($080469!=0xff && $080468==0x00)のみメイン側待機カウンタ($109E4E)を進行させて
				// セルフテスト復帰直後のデッドロックを解除する(タイトル突入後はVBlank割り込みの1フレーム加算に任せる)
				BYTE demo_flag = inst->mem->ReadOnly(0x080469);
				BYTE game_flag = inst->mem->ReadOnly(0x080468);
				if (demo_flag != 0xff && game_flag == 0x00 && inst->mem->ReadOnly(0x09b4cc) == 0xff) {
					BYTE next_v = (BYTE)((inst->mem->ReadOnly(0x109e4e) + 1) & 0xff);
					inst->mem->WriteByte(0x109e4e, next_v);
				}
				// タイトル・デモモード中($00080469==0xff && $00080468==0x00)のコイン投入・クレジット表示遷移・スタート分岐制御
				// $10CCCF: 仮想入力ポート (bit0=ジョイ1ボタンA/1Pスタート兼用, bit1=ジョイ1ボタンB/コイン投入兼用, bit2=1Pスタートキー, bit3=2Pスタートキー)
				// $00080A bit5: キーボードマトリクス上のコイン投入キー(スキャンコード$55)押下状態
				BYTE coin_port = inst->mem->ReadOnly(0x10cccf);
				BYTE coin_edge = (BYTE)(coin_port & ~s_prev_coin_port);
				bool f6_key = (inst->mem->ReadOnly(0x00080a) & 0x20) != 0;
				bool f6_edge = f6_key && !s_prev_f6_key;
				BYTE cur_cred = inst->mem->ReadOnly(0x109508);
				if (demo_flag == 0xff && game_flag == 0x00) {
					// コイン投入(ジョイ1 Bボタン: $10CCCF bit1 または コインキー: スキャンコード$55)の立ち上がり検出
					// (すでに割り込み側で加算済みであれば重複加算しない)
					if (((coin_edge & 0x02) || f6_edge) && cur_cred == s_prev_cred_val) {
						if (cur_cred < 9) {
							cur_cred = (BYTE)(cur_cred + 1);
							inst->mem->WriteByte(0x109508, cur_cred);
							inst->mem->WriteByte(0x08046b, cur_cred);
						}
					}
					CPU* cpu = (CPU*)inst->vm->SearchDevice(MAKEID('C', 'P', 'U', ' '));
					if (cur_cred >= 1 && cpu) {
						CPU::cpu_t reg;
						cpu->GetCPU(&reg);
						DWORD sp = reg.areg[7] & 0xffffff;
						DWORD ret_addr = (inst->mem->ReadOnly(sp) << 24) | (inst->mem->ReadOnly(sp + 1) << 16)
						               | (inst->mem->ReadOnly(sp + 2) << 8) | inst->mem->ReadOnly(sp + 3);
						// メインCPUがデモ待機ループ($082A30..$082C30)内のVSync待ちに留まっている場合、
						// 本来のキャリー分岐先であるクレジット表示・スタート待機ルーチン($0830CC)へ遷移させる
						if (ret_addr >= 0x082a30 && ret_addr <= 0x082c30) {
							reg.areg[7] += 4;
							reg.pc = 0x0830cc;
							cpu->SetCPU(&reg);
						} else if (ret_addr >= 0x0831fe && ret_addr <= 0x08327c) {
							// クレジット表示・スタート待機ループ到達後の1P/2Pスタート入力の立ち上がり検出
							// VBlank割り込みによる1フレームフラグ消去の影響を受けないよう本来の開始分岐先へ直接遷移させる
							if (coin_edge & 0x05) {
								// 1Pスタート(ジョイ1 Aボタン: bit0 または 1Pスタートキー: bit2) -> $08327C
								reg.areg[7] += 4;
								reg.pc = 0x08327c;
								cpu->SetCPU(&reg);
							} else if ((coin_edge & 0x08) && cur_cred >= 2) {
								// 2Pスタート(2Pスタートキー: bit3, クレジット2以上時) -> $0832BA
								reg.areg[7] += 4;
								reg.pc = 0x0832ba;
								cpu->SetCPU(&reg);
							}
						}
					}
				}
				s_prev_coin_port = coin_port;
				s_prev_cred_val = inst->mem->ReadOnly(0x109508);
				s_prev_f6_key = f6_key;
			}
		}
	}

	if (sound_buf && inst->opmif && inst->adpcm) {
		inst->opmif->ProcessBuf();
		OPMIF::opmbuf_t info;
		inst->opmif->GetBufInfo(&info);
		int src_n = (int)info.num;
		if (src_n > 0) {
			if (src_n > max_samples) src_n = max_samples;
			// 【修正理由】奇数サンプル数(src_n=795等)生成時のフレーム境界で位相(s_phase)を直接減算すると
			// 端数サンプルがスキップされて波形段差(プチノイズ)が生じるため、前フレーム未消費サンプルを
			// そのまま残余キューへ保持して次フレーム入力と連続連結するストリームリサンプリング方式とする。
			static std::vector<int32_t> s_rem_pcm;
			static double s_phase = 0.0;
			int rem_frames = (int)(s_rem_pcm.size() / 2);
			int total_frames = rem_frames + src_n;
			if ((int)inst->snd_mix_buf.size() < total_frames * 2) {
				inst->snd_mix_buf.resize(total_frames * 2);
			}
			if (rem_frames > 0) {
				memcpy(inst->snd_mix_buf.data(), s_rem_pcm.data(), rem_frames * 2 * sizeof(int32_t));
			}
			DWORD* cur_dst = inst->snd_mix_buf.data() + rem_frames * 2;
			memset(cur_dst, 0, src_n * 2 * sizeof(DWORD));
			inst->opmif->GetBuf(cur_dst, src_n);
			inst->adpcm->GetBuf(cur_dst, src_n);
			// OPMとADPCMのバッファ進行量を同期させ、ADPCMのオーバーラン・遅延を防止する
			inst->adpcm->Wait(src_n);

			int out_rate = (sound_rate > 0) ? sound_rate : inst->sound_rate;
			if (out_rate <= 0) out_rate = 44100;
			// 【修正理由】入力(44.1kHz)と出力(44.1kHz)が一致している場合はリサンプリングや
			// 端数繰り越しを一切行わず、生成サンプルをそのまま1:1ダイレクト出力して完全連続性を保つ。
			if (out_rate == 44100 && rem_frames == 0) {
				int n = (src_n < max_samples) ? src_n : max_samples;
				for (int i = 0; i < n; i++) {
					for (int ch = 0; ch < 2; ch++) {
						int32_t sv = (int32_t)((int32_t)cur_dst[i * 2 + ch] * 5);
						if (sv > 32767) sv = 32767;
						else if (sv < -32768) sv = -32768;
						sound_buf[i * 2 + ch] = (int16_t)sv;
					}
				}
				if (out_samples) *out_samples = n;
				return;
			}
			double step = 44100.0 / (double)out_rate;
			int dst_n = 0;
			while ((s_phase + 1.0) < (double)total_frames && dst_n < max_samples) {
				int i0 = (int)s_phase;
				int i1 = i0 + 1;
				double frac = s_phase - (double)i0;
				for (int ch = 0; ch < 2; ch++) {
					double v;
					if (out_rate == 22050 && i0 > 0 && (i0 + 1) < total_frames) {
						// 44.1kHz->22.05kHz時は3タップ平滑フィルタ(0.25, 0.5, 0.25)で折り返し歪みを低減
						v = (double)(int32_t)inst->snd_mix_buf[(i0 - 1) * 2 + ch] * 0.25
						  + (double)(int32_t)inst->snd_mix_buf[i0 * 2 + ch] * 0.50
						  + (double)(int32_t)inst->snd_mix_buf[(i0 + 1) * 2 + ch] * 0.25;
					} else {
						v = (double)(int32_t)inst->snd_mix_buf[i0 * 2 + ch] * (1.0 - frac)
						  + (double)(int32_t)inst->snd_mix_buf[i1 * 2 + ch] * frac;
					}
					int32_t sv = (int32_t)(v * 5.0);
					if (sv > 32767) sv = 32767;
					else if (sv < -32768) sv = -32768;
					sound_buf[dst_n * 2 + ch] = (int16_t)sv;
				}
				dst_n++;
				s_phase += step;
			}
			int consumed = (int)s_phase;
			if (consumed > total_frames) consumed = total_frames;
			s_phase -= (double)consumed;
			int left_frames = total_frames - consumed;
			s_rem_pcm.resize(left_frames * 2);
			if (left_frames > 0) {
				memcpy(s_rem_pcm.data(), inst->snd_mix_buf.data() + consumed * 2, left_frames * 2 * sizeof(int32_t));
			}
			if (out_samples) *out_samples = dst_n;
		}
	}
}

// ポーズ中のデバッグレイヤ即時再合成関数(render.cpp定義)
extern "C" void x68k_render_force_dbg(Render* r);

void xm6_render_screen_ex(void* handle, uint32_t* out_argb, int* out_w, int* out_h, int* out_hmul, int* out_vmul)
{
	XM6Instance* inst = (XM6Instance*)handle;
	if (!inst || !inst->valid || !inst->render) {
		if (out_w) *out_w = 768;
		if (out_h) *out_h = 512;
		if (out_hmul) *out_hmul = 1;
		if (out_vmul) *out_vmul = 1;
		return;
	}
	// ポーズ中に Delete/Home/End/PageUp でデバッグマスクが変更された場合は即座に再合成する
	x68k_render_force_dbg(inst->render);
	Render::render_t* wk = inst->render->GetWorkAddr();
	int w = wk->width;
	int h = wk->height;
	if (w < 128 || w > 1024) w = 768;
	if (h < 128 || h > 1024) h = 512;

	// CRTCの実際の水平・垂直倍率(h_mul, v_mul)を返す
	// (あにまーじゃんV3等で512ドットクロックのまま384〜640ドット表示する際、
	//  w<=384の推測だけで勝手に横2倍化されて右端が切れるのを防ぐ)
	int hmul = (wk->h_mul == 2) ? 2 : 1;
	int vmul = ((wk->v_mul == 2) && !wk->lowres) ? 2 : 1;

	// 解像度が切り替わった瞬間、古い解像度領域に残っているピクセルをゼロクリアして残像を防止
	if (inst->cur_w != w || inst->cur_h != h) {
		std::fill(inst->mix_buf.begin(), inst->mix_buf.end(), 0);
		for (int i = 0; i < 1024; i++) wk->mix[i] = TRUE;
	}
	inst->cur_w = w;
	inst->cur_h = h;
	if (out_w) *out_w = w;
	if (out_h) *out_h = h;
	if (out_hmul) *out_hmul = hmul;
	if (out_vmul) *out_vmul = vmul;

	// CRTC R20(reg[0x28]) の HD ビットを確認し、768x512タイミング(HD=2)内で
	// 640x400等を表示している場合は、実機モニター同様に768x512枠の中央へセンタリング配置する
	int frame_w = w;
	int frame_h = h;
	int off_x = 0;
	int off_y = 0;
	CRTC* crtc = inst->vm ? (CRTC*)inst->vm->SearchDevice(MAKEID('C', 'R', 'T', 'C')) : nullptr;
	if (crtc && hmul == 1 && vmul == 1) {
		const CRTC::crtc_t* cw = crtc->GetWorkAddr();
		int hd = cw ? (cw->reg[0x28] & 0x03) : 2;
		if (hd == 2 && (w < 768 || h < 512) && w <= 768 && h <= 512) {
			// 【修正意図】768x512タイミング内で512x512や640x400等の実解像度を表示する際、
			// 黒余白付き768x512へセンタリングせず実表示領域サイズそのまま出力して画面を大きく表示する
			frame_w = w;
			frame_h = h;
			off_x = 0;
			off_y = 0;
		} else if (hd == 1 && cw && cw->text_scrlx == 64 && w == 688 && h == 400) {
			// 【修正理由】24kHzワイドモード(688x400, HD=1, text_scrlx=64)で572ドット幅の有効映像を
			// 左マージン32ドット(X=32..603)に配置している場合、右側も同幅の32ドット余白を含めた
			// X=0..635(636x400)を有効領域として切り出すことで左右対称の中央表示とする
			frame_w = 636;
			frame_h = 400;
			off_x = 0;
			off_y = 0;
		} else if (hd == 1 && cw && cw->text_scrlx == 64 && w >= 640 && w <= 704 && h >= 400 && h <= 440) {
			// 【修正理由】24kHzワイドモード(680x424等, HD=1, text_scrlx=64)で左端640x400に有効映像を
			// 配置している場合、右側・下側のオーバースキャン余白を除いた640x400を切り出して中央表示とする
			frame_w = 640;
			frame_h = 400;
			off_x = 0;
			off_y = 0;
		}
	}

	if (out_w) *out_w = frame_w;
	if (out_h) *out_h = frame_h;

	if (hmul > 1 || vmul > 1) {
		// 【修正意図】水平2倍(256ドット幅)や垂直2倍(256ライン)モード時はブリッジ側で実ピクセル倍率へ展開し、
		// 縦長・横長に潰れて表示されるのを防ぐ
		int exp_w = frame_w * hmul;
		int exp_h = frame_h * vmul;
		if (out_w) *out_w = exp_w;
		if (out_h) *out_h = exp_h;
		if (out_hmul) *out_hmul = 1;
		if (out_vmul) *out_vmul = 1;
		if (out_argb) {
			const DWORD* src = inst->mix_buf.data();
			int copy_w = (w < frame_w) ? w : frame_w;
			for (int y = 0; y < h; y++) {
				const DWORD* sline = src + y * 1024;
				for (int dy = 0; dy < vmul; dy++) {
					DWORD* dline = out_argb + (y * vmul + dy) * exp_w;
					for (int x = 0; x < copy_w; x++) {
						DWORD px = sline[x];
						for (int dx = 0; dx < hmul; dx++) {
							dline[x * hmul + dx] = px;
						}
					}
				}
			}
		}
	} else if (frame_w == 512 && frame_h == 512 && off_x == 0 && off_y == 0) {
		// 【修正意図】X68000の512x512モードは実機4:3モニター上で横長(684x512相当)に表示されるため、
		// 1:1正方形のまま左右に黒帯が出て縦長に潰れるのを防ぎ、実機準拠の4:3アスペクト比へ水平展開する
		const int dst_w = 684;
		if (out_w) *out_w = dst_w;
		if (out_h) *out_h = 512;
		if (out_argb) {
			const DWORD* src = inst->mix_buf.data();
			for (int y = 0; y < 512; y++) {
				const DWORD* sline = src + y * 1024;
				DWORD* dline = out_argb + y * dst_w;
				for (int x = 0; x < dst_w; x++) {
					int sx = (x * 512) / dst_w;
					if (sx >= 512) sx = 511;
					dline[x] = sline[sx];
				}
			}
		}
	} else if (out_argb) {
		const DWORD* src = inst->mix_buf.data();
		int copy_w = (w < frame_w) ? w : frame_w;
		if (off_x == 0 && off_y == 0) {
			for (int y = 0; y < h; y++) {
				memcpy(out_argb + y * frame_w, src + y * 1024, copy_w * sizeof(DWORD));
			}
		} else {
			memset(out_argb, 0, frame_w * frame_h * sizeof(DWORD));
			for (int y = 0; y < h; y++) {
				memcpy(out_argb + (y + off_y) * frame_w + off_x, src + y * 1024, w * sizeof(DWORD));
			}
		}
	}
	inst->render->Complete();
}

void xm6_render_screen(void* handle, uint32_t* out_argb, int* out_w, int* out_h)
{
	xm6_render_screen_ex(handle, out_argb, out_w, out_h, nullptr, nullptr);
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

static bool is_scsi_hdd_ext(const char* path)
{
	if (!path || !path[0]) return false;
	const char* dot = strrchr(path, '.');
	return dot && (strcasecmp(dot, ".hds") == 0 || strcasecmp(dot, ".nhd") == 0);
}

static bool has_sys_file(Filepath::SysFileType type)
{
	Filepath fp; fp.SysFile(type);
	return access(fp.GetPath(), R_OK) == 0;
}

// 【変更意図】SASI(.hdf)とSCSI(.hds/.nhd)を拡張子で自動判別してマウントする。
// ・ユーザーが SWITCH.X で設定した SRAM 起動デバイス設定($ED0018-$ED0019)は尊重して上書きしない。
// ・SASI ⇔ SCSI のようにROM構成(mem_type)が変化したときのみ自動でコールドリセットし、
//   同一コントローラ内の差し替えやブランクHDD新規マウント時は起動中OSからそのままフォーマットできるようリセットしない。
void xm6_open_hdd(void* handle, int drv, const char* path)
{
	XM6Instance* inst = (XM6Instance*)handle;
	if (!inst || !inst->valid || drv < 0 || drv >= 2) return;
	if (!path || !path[0]) {
		inst->cfg.sasi_file[drv][0] = inst->cfg.scsi_file[drv][0] = inst->cfg.sxsi_file[drv][0] = '\0';
		// イジェクト時は残存ドライブ数に合わせてSASI/SCSI接続台数も更新し、次回リセット時に実機準拠で起動できるようにする
		int rem_sasi = (inst->cfg.sasi_file[0][0] != '\0' ? 1 : 0) + (inst->cfg.sasi_file[1][0] != '\0' ? 1 : 0);
		inst->cfg.sasi_drives = rem_sasi;
		int rem_scsi = (inst->cfg.scsi_file[0][0] != '\0' ? 1 : 0) + (inst->cfg.scsi_file[1][0] != '\0' ? 1 : 0);
		inst->cfg.scsi_drives = (rem_scsi > 0) ? (rem_scsi + 2) : 0;
		if (inst->sasi) { inst->sasi->ApplyCfg(&inst->cfg); inst->sasi->Construct(); }
		if (inst->scsi) { inst->scsi->ApplyCfg(&inst->cfg); }
		return;
	}
	int prev_mem_type = inst->cfg.mem_type;
	int prev_sasi_drives = inst->cfg.sasi_drives;
	int prev_scsi_drives = inst->cfg.scsi_drives;
	if (is_scsi_hdd_ext(path)) {
		// SCSI HDD (.hds / .nhd) として認識し、SASI側は0台にしてSCSI専用構成へ切り替える
		inst->cfg.sasi_file[0][0] = inst->cfg.sasi_file[1][0] = '\0';
		inst->cfg.sasi_drives = 0;
		strncpy(inst->cfg.scsi_file[drv], path, FILEPATH_MAX - 1);
		inst->cfg.scsi_file[drv][FILEPATH_MAX - 1] = '\0';
		bool has_drv2 = (drv == 1) || (inst->cfg.scsi_file[1][0] != '\0');
		// scsi.cpp仕様: 3 = HD1台+MO+CD, 4 = HD2台+MO+CD
		inst->cfg.scsi_drives = has_drv2 ? 4 : 3;
		inst->cfg.scsi_sramsync = TRUE;
		if (has_sys_file(Filepath::IPLXVI) && has_sys_file(Filepath::SCSIInt)) inst->cfg.mem_type = Memory::XVI;
		else if (has_sys_file(Filepath::IPLCompact) && has_sys_file(Filepath::SCSIInt)) inst->cfg.mem_type = Memory::Compact;
		else if (has_sys_file(Filepath::SCSIInt)) inst->cfg.mem_type = Memory::SCSIInt;
		else if (has_sys_file(Filepath::SCSIExt)) inst->cfg.mem_type = Memory::SCSIExt;
		else {
			// 専用SCSI ROMが無い場合はSxSI(SASI経由SCSIエミュレーション)へフォールバック
			inst->cfg.mem_type = Memory::SASI;
			inst->cfg.sxsi_drives = has_drv2 ? 2 : 1;
			strncpy(inst->cfg.sxsi_file[drv], path, FILEPATH_MAX - 1);
			inst->cfg.sxsi_file[drv][FILEPATH_MAX - 1] = '\0';
		}
	} else {
		// SASI HDD (.hdf 等) としてマウント(マウント台数に応じて1台⇔2台を自動切替)
		inst->cfg.scsi_file[0][0] = inst->cfg.scsi_file[1][0] = inst->cfg.sxsi_file[drv][0] = '\0';
		inst->cfg.scsi_drives = 0;
		inst->cfg.sxsi_drives = 0;
		strncpy(inst->cfg.sasi_file[drv], path, FILEPATH_MAX - 1);
		inst->cfg.sasi_file[drv][FILEPATH_MAX - 1] = '\0';
		bool has_drv2 = (drv == 1) || (inst->cfg.sasi_file[1][0] != '\0');
		inst->cfg.sasi_drives = has_drv2 ? 2 : 1;
		inst->cfg.sasi_sramsync = TRUE;
		inst->cfg.mem_type = Memory::SASI;
	}
	if (inst->vm) inst->vm->ApplyCfg(&inst->cfg);
	// SASI ⇔ SCSI 切替時、または接続ドライブ台数(1台⇔2台)が変化した場合のみ自動リセット
	if (prev_mem_type != inst->cfg.mem_type ||
	    prev_sasi_drives != inst->cfg.sasi_drives ||
	    prev_scsi_drives != inst->cfg.scsi_drives) {
		xm6_reset(handle);
	}
}

void xm6_close_hdd(void* handle, int drv) { xm6_open_hdd(handle, drv, ""); }

bool xm6_is_hdd_inserted(void* handle, int drv)
{
	XM6Instance* inst = (XM6Instance*)handle;
	if (!inst || !inst->valid || drv < 0 || drv >= 2) return false;
	return (inst->cfg.sasi_file[drv][0] != '\0') || (inst->cfg.scsi_file[drv][0] != '\0');
}

uint32_t xm6_get_hdd_access(void* handle)
{
	XM6Instance* inst = (XM6Instance*)handle;
	if (!inst || !inst->valid) return 0;
	return ((inst->sasi && inst->sasi->IsBusy()) || (inst->scsi && inst->scsi->IsBusy())) ? 1 : 0;
}

// 現在のHDDコントローラ種別を返す (0: SASI, 1: SCSI)
int xm6_get_hdd_type(void* handle)
{
	XM6Instance* inst = (XM6Instance*)handle;
	if (!inst || !inst->valid) return 0;
	return (inst->cfg.mem_type == Memory::SASI) ? 0 : 1;
}

// ブランクHDDイメージファイル(.hdf / .hds)を新規作成する
// 【変更意図】SASI(10〜40MB)およびSCSI(10〜2048MB)の未フォーマットHDDイメージを生成し、
// Human68kのformat.x等で初期化して使えるようにする。
bool xm6_create_blank_hdd(const char* path, int size_mb, bool is_scsi)
{
	if (!path || !path[0]) return false;
	uint64_t total_bytes = 0;
	if (!is_scsi) {
		if (size_mb < 10 || size_mb > 40) return false;
		// SASI標準の10MB/20MB/40MBはXM6実機準拠サイズに合わせ、それ以外はMB単位(256バイト倍数)で生成
		if (size_mb == 10) total_bytes = 0x9f5400ULL;
		else if (size_mb == 20) total_bytes = 0x13c9800ULL;
		else if (size_mb == 40) total_bytes = 0x2793000ULL;
		else total_bytes = (uint64_t)size_mb * 1024ULL * 1024ULL;
	} else {
		if (size_mb < 10 || size_mb > 2048) return false;
		total_bytes = (uint64_t)size_mb * 1024ULL * 1024ULL;
	}
	FILE* fp = fopen(path, "wb");
	if (!fp) return false;
	// 大容量SCSIイメージも高速かつ省メモリに生成できるよう1MBチャンクで書き出す
	std::vector<uint8_t> chunk(1024 * 1024, 0x00);
	uint64_t rem = total_bytes;
	bool ok = true;
	while (rem > 0) {
		size_t w = (rem > chunk.size()) ? chunk.size() : (size_t)rem;
		if (fwrite(chunk.data(), 1, w, fp) != w) {
			ok = false;
			break;
		}
		rem -= w;
	}
	fclose(fp);
	if (!ok) unlink(path);
	return ok;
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

// 相対移動量(dx, dy)と左右ボタン状態を累積座標へ反映してXM6 Mouseデバイスへ渡す
// 【意図】Mouse::Callback()は前回の(px, py)と現在(x, y)の差分から移動パケットを生成するため、
// bridges側で相対移動量を累積保持してSetMouse()へ渡す必要がある。
void xm6_mouse_move(void* handle, int dx, int dy, bool left_btn, bool right_btn)
{
	XM6Instance* inst = (XM6Instance*)handle;
	if (!inst || !inst->valid || !inst->mouse) return;
	inst->mouse_x += dx;
	inst->mouse_y += dy;
	inst->mouse->SetMouse(inst->mouse_x, inst->mouse_y, left_btn ? TRUE : FALSE, right_btn ? TRUE : FALSE);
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
	if (written == total_size) {
		// ブランクディスクは作成直後から書き込み可能として全機種共通ホワイトリストへ登録
		cscp_set_disk_writable_allowed(path, true);
		return true;
	}
	return false;
}

int xm6_get_mouse_speed(void* handle) {
	XM6Instance* inst = (XM6Instance*)handle;
	return inst ? inst->cfg.mouse_speed : 128;
}

void xm6_set_mouse_speed(void* handle, int speed) {
	XM6Instance* inst = (XM6Instance*)handle;
	if (!inst) return;
	if (speed < 32) speed = 32;
	if (speed > 512) speed = 512;
	inst->cfg.mouse_speed = speed;
	if (inst->valid && inst->vm) inst->vm->ApplyCfg(&inst->cfg);
}
