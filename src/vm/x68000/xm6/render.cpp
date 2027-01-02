#include <cstdio>
//---------------------------------------------------------------------------
//
//	X68000 EMULATOR "XM6"
//
//	Copyright (C) 2001-2005 ＰＩ．(ytanaka@ipc-tokai.or.jp)
//	[ レンダラ ]
//
//---------------------------------------------------------------------------

#include "os.h"
#include "xm6.h"
#include "vm.h"
#include "crtc.h"
#include "vc.h"
#include "tvram.h"
#include "gvram.h"
#include "sprite.h"
#include "rend_asm.h"
#include "render.h"

//===========================================================================
//
//	レンダラ
//
//===========================================================================
//#define REND_LOG

//---------------------------------------------------------------------------
//
//	定数定義
//
//---------------------------------------------------------------------------
// デバッグ用レイヤ表示マスク (ポーズ中でも Delete / Home / End / PageUp で即座に切替可能)
// bit0:Text, bit1:BG/SP, bit2:Graphic, bit3:BG0単独OFF(0=有効, 1=BG0のみ非表示)
int g_dbg_layer_mask = 0x07;
int g_dbg_grp_page = -1; // -1:通常, 0..3:ポーズ中に指定Graphicページを強制表示
int g_vips_bp256_mask = 0;
static bool g_dbg_layer_dirty = false;

// ラスタ割り込みで画面途中にVCレジスタが変わるゲーム(パロディウスだ！等)でも、
// ポーズ中にレイヤON/OFFを完璧に再現できるよう、各ラスタの合成パラメータを記録する
struct DbgRasterState {
	int vips_mode;
	DWORD grpen_mask;
	int mixtype;
	int mixpage;
	int mixmap[4];
	BOOL ex_prio;
	DWORD *mixptr[8];
	DWORD mixshift[8];
	DWORD mixand[8];
	DWORD mixx_val[8];
	DWORD mixy_val[8];
	DWORD bgx_val[2];
	DWORD bgy_val[2];
	BOOL bgdisp_val[2];
};
static DbgRasterState s_dbg_raster[1024];
static bool s_dbg_replaying = false;

// デバッグレイヤ表示トグル (戻り値: 切替後にそのレイヤが ON=true / OFF=false のどちらになったか)
extern "C" bool x68k_toggle_dbg_layer(int m) {
	bool is_on = true;
	if (m == 0) {
		g_dbg_layer_mask ^= 0x02;      // Delete(⌦) : BG/SP ON/OFF
		is_on = ((g_dbg_layer_mask & 0x02) != 0);
	} else if (m == 1) {
		g_dbg_layer_mask ^= 0x04; // Home      : Graphic ON/OFF
		is_on = ((g_dbg_layer_mask & 0x04) != 0);
	} else if (m == 2) {
		g_dbg_layer_mask ^= 0x08; // End       : BG0 ON/OFF (bit3=1が非表示なので反転)
		is_on = ((g_dbg_layer_mask & 0x08) == 0);
	} else if (m == 3) {
		g_dbg_layer_mask ^= 0x01; // PageUp    : Text ON/OFF
		is_on = ((g_dbg_layer_mask & 0x01) != 0);
	}
	g_dbg_layer_dirty = true;
	return is_on;
}

// ポーズ中にテンキー0〜3で指定されたGraphicページ(0..3)をトグル表示する (同番号再押下で通常復帰)
extern "C" int x68k_toggle_dbg_grp_page(int page) {
	if (page < 0 || page > 3) return g_dbg_grp_page;
	if (g_dbg_grp_page == page) {
		g_dbg_grp_page = -1;
	} else {
		g_dbg_grp_page = page;
		g_dbg_layer_mask |= 0x04; // Graphicレイヤ自体がOFFなら自動でONにする
	}
	g_dbg_layer_dirty = true;
	return g_dbg_grp_page;
}

// ポーズ解除時に全デバッグレイヤを初期状態(全ON: 0x07, ページ強制なし: -1)へリセットする
extern "C" void x68k_reset_dbg_layer() {
	if (g_dbg_layer_mask != 0x07 || g_dbg_grp_page != -1) {
		g_dbg_layer_mask = 0x07;
		g_dbg_grp_page = -1;
		g_dbg_layer_dirty = true;
	}
}

// ポーズ中にレイヤ切替キーが押されたとき、Text/Grpには触れず保存済みラスタ状態でMix(必要時のみBGSprite)だけを再実行する

extern "C" void x68k_on_render_endframe(Render* r) __attribute__((weak));

extern "C" void x68k_render_force_dbg(Render* r) {
	if (!r || !g_dbg_layer_dirty) return;
	g_dbg_layer_dirty = false;
	Render::render_t* wk = r->GetWorkAddr();
	if (!wk || !wk->mixbuf) return;

	// 実際の有効ラスタ数(mixheight上限)のみでループする
	int lines = wk->height;
	if (lines > wk->mixheight) lines = wk->mixheight;
	if (lines > 1024) lines = 1024;


	// ポーズ中に指定Graphicページ(0..3)が強制選択されている場合、非表示だった裏ページも含め最新GVRAMから展開する
	BOOL saved_grpen[4] = { wk->grpen[0], wk->grpen[1], wk->grpen[2], wk->grpen[3] };
	int target_blk = -1;
	if (g_dbg_grp_page >= 0 && g_dbg_grp_page <= 3) {
		target_blk = g_dbg_grp_page;
		if (wk->grptype == 2) {
			// 256色x2面モードではブロック0(Page0)とブロック2(Page2)が実体
			target_blk = (g_dbg_grp_page & 2);
		} else if (wk->grptype == 0 || wk->grptype == 3 || wk->grptype == 4) {
			target_blk = 0;
		}
		for (int b = 0; b < 4; b++) {
			wk->grpen[b] = (b == target_blk) ? TRUE : FALSE;
		}
		for (int l = 0; l < 512; l++) {
			wk->grppal[target_blk * 512 + l] = TRUE;
		}
	}

	s_dbg_replaying = true;
	for (int y = 0; y < lines; y++) {
		if (target_blk >= 0 && y < 512) {
			r->Grp(target_blk, y);
		}
		if (y < 512) {
			wk->bgspmod[y] = TRUE;
			r->BGSprite(y);
		}
		wk->mix[y] = TRUE;
		r->Mix(y);
	}
	s_dbg_replaying = false;

	if (target_blk >= 0) {
		for (int b = 0; b < 4; b++) {
			wk->grpen[b] = saved_grpen[b];
		}
	}
}
#define REND_COLOR0		0x80000000		// カラー0フラグ(rend_asm.asmで使用)
#define REND_EX_PRIO	0x40000000		// 特殊プライオリティフラグ

//---------------------------------------------------------------------------
//
//	コンストラクタ
//
//---------------------------------------------------------------------------
Render::Render(VM *p) : Device(p)
{
	// デバイスIDを初期化
	dev.id = MAKEID('R', 'E', 'N', 'D');
	dev.desc = "Renderer";

	// デバイスポインタ
	crtc = NULL;
	vc = NULL;
	sprite = NULL;

	// ワークエリア初期化(CRTC)
	render.crtc = FALSE;
	render.width = 768;
	render.h_mul = 1;
	render.height = 512;
	render.v_mul = 1;

	// ワークエリア初期化(パレット)
	render.palbuf = NULL;
	render.palptr = NULL;
	render.palvc = NULL;

	// ワークエリア初期化(テキスト)
	render.textflag = NULL;
	render.texttv = NULL;
	render.textbuf = NULL;
	render.textout = NULL;

	// ワークエリア初期化(グラフィック)
	render.grpflag = NULL;
	render.grpgv = NULL;
	render.grpbuf[0] = NULL;
	render.grpbuf[1] = NULL;
	render.grpbuf[2] = NULL;
	render.grpbuf[3] = NULL;

	// ワークエリア初期化(PCG,スプライト,BG)
	render.pcgbuf = NULL;
	render.spptr = NULL;
	render.bgspbuf = NULL;
	render.zero = NULL;
	render.bgptr[0] = NULL;
	render.bgptr[1] = NULL;

	// ワークエリア初期化(合成)
	render.mixbuf = NULL;
	render.mixwidth = 0;
	render.mixheight = 0;
	render.mixlen = 0;
	render.mixtype = 0;
	memset(render.mixptr, 0, sizeof(render.mixptr));
	memset(render.mixshift, 0, sizeof(render.mixshift));
	memset(render.mixx, 0, sizeof(render.mixx));
	memset(render.mixy, 0, sizeof(render.mixy));
	memset(render.mixand, 0, sizeof(render.mixand));
	memset(render.mixmap, 0, sizeof(render.mixmap));

	// ワークエリア初期化(描画)
	render.drawflag = NULL;

	// その他
	cmov = FALSE;
}

//---------------------------------------------------------------------------
//
//	初期化
//
//---------------------------------------------------------------------------
BOOL FASTCALL Render::Init()
{
	int i;

	ASSERT(this);

	// 基本クラス
	if (!Device::Init()) {
		return FALSE;
	}

	// CRTC取得
	crtc = (CRTC*)vm->SearchDevice(MAKEID('C', 'R', 'T', 'C'));
	ASSERT(crtc);

	// VC取得
	vc = (VC*)vm->SearchDevice(MAKEID('V', 'C', ' ', ' '));
	ASSERT(vc);

	// パレットバッファ確保(4MB)
	try {
		render.palbuf = new DWORD[0x10000 * 16];
	}
	catch (...) {
		return FALSE;
	}
	if (!render.palbuf) {
		return FALSE;
	}

	// テキストVRAMバッファ確保(全1024ライン対応: texty=512スクロール時のヒープ破壊を防止)
	// 【修正理由】従来は textbuf が 1024*512 バイトしか確保されておらず、
	// texty=512(下半ページ表示)時に y=512..1023 への書き込みがヒープ上の隣接領域である
	// textout の先頭(Y=0..127)を破壊し、画面上部に3つの黒い塊(0x070E070E)を生じさせていた。
	try {
		render.textflag = new BOOL[1024 * 32];
		render.textbuf = new BYTE[1024 * 1024];
		render.textout = new DWORD[1024 * (1024 + 1)];
	}
	catch (...) {
		return FALSE;
	}
	if (!render.textflag) {
		return FALSE;
	}
	if (!render.textbuf) {
		return FALSE;
	}
	if (!render.textout) {
		return FALSE;
	}
	memset(render.textbuf, 0, 1024 * 1024);
	memset(render.textout, 0, sizeof(DWORD) * 1024 * (1024 + 1));
	for (i=0; i<1024*32; i++) {
		render.textflag[i] = TRUE;
	}
	for (i=0; i<1024; i++) {
		render.textmod[i] = TRUE;
	}

	// グラフィックVRAMバッファ確保(8.2MB)
	try {
		render.grpflag = new BOOL[512 * 32 * 4];
		render.grpbuf[0] = new DWORD[512 * 1024 * 4];
	}
	catch (...) {
		return FALSE;
	}
	if (!render.grpflag) {
		return FALSE;
	}
	if (!render.grpbuf[0]) {
		return FALSE;
	}
	for (i = 0; i < 512 * 1024 * 4; i++) {
		render.grpbuf[0][i] = REND_COLOR0;
	}
	render.grpbuf[1] = render.grpbuf[0] + 512 * 1024;
	render.grpbuf[2] = render.grpbuf[1] + 512 * 1024;
	render.grpbuf[3] = render.grpbuf[2] + 512 * 1024;
	memset(render.grpflag, 0, sizeof(BOOL) * 32 * 512 * 4);
	for (i=0; i<512*4; i++) {
		render.grpmod[i] = FALSE;
		render.grppal[i] = TRUE;
	}

	// PCGバッファ確保(4MB)
	try {
		render.pcgbuf = new DWORD[ 16 * 256 * 16 * 16 ];
	}
	catch (...) {
		return FALSE;
	}
	if (!render.pcgbuf) {
		return FALSE;
	}

	// スプライトポインタ確保(256KB)
	try {
		render.spptr = new DWORD*[ 128 * 512 ];
	}
	catch (...) {
		return FALSE;
	}
	if (!render.spptr) {
		return FALSE;
	}

	// BGポインタ確保(768KB)
	try {
		render.bgptr[0] = new DWORD*[ (64 * 2) * 1024 ];
		memset(render.bgptr[0], 0, sizeof(DWORD*) * (64 * 2 * 1024));
		render.bgptr[1] = new DWORD*[ (64 * 2) * 1024 ];	// from 512 to 1024 since version2.04
		memset(render.bgptr[1], 0, sizeof(DWORD*) * (64 * 2 * 1024));
	}
	catch (...) {
		return FALSE;
	}
	if (!render.bgptr[0]) {
		return FALSE;
	}
	if (!render.bgptr[1]) {
		return FALSE;
	}
	memset(render.bgall, 0, sizeof(render.bgall));
	memset(render.bgmod, 0, sizeof(render.bgmod));

	// BG/スプライトバッファ確保(1MB)
	try {
		render.bgspbuf = new DWORD[ 512 * 512 + 16];	// +16は暫定措置
	}
	catch (...) {
		return FALSE;
	}
	if (!render.bgspbuf) {
		return FALSE;
	}
	for (i = 0; i < 512 * 512 + 16; i++) {
		render.bgspbuf[i] = REND_COLOR0;
	}

	// 描画フラグバッファ確保(256KB)
	try {
		render.drawflag = new BOOL[64 * 1024];
	}
	catch (...) {
		return FALSE;
	}
	if (!render.drawflag) {
		return FALSE;
	}
	memset(render.drawflag, 0, sizeof(BOOL) * 64 * 1024);

	// パレット作成
	MakePalette();

	// その他ワークエリア
	render.contlevel = 0;
	cmov = ::IsCMOV();

	return TRUE;
}

//---------------------------------------------------------------------------
//
//	クリーンアップ
//
//---------------------------------------------------------------------------
void FASTCALL Render::Cleanup()
{
	int i;

	ASSERT(this);

	// 描画フラグ
	if (render.drawflag) {
		delete[] render.drawflag;
		render.drawflag = NULL;
	}

	// BG/スプライトバッファ
	if (render.bgspbuf) {
		delete[] render.bgspbuf;
		render.bgspbuf = NULL;
	}

	// BGポインタ
	if (render.bgptr[0]) {
		delete[] render.bgptr[0];
		render.bgptr[0] = NULL;
	}
	if (render.bgptr[1]) {
		delete[] render.bgptr[1];
		render.bgptr[1] = NULL;
	}

	// スプライトポインタ
	if (render.spptr) {
		delete[] render.spptr;
		render.spptr = NULL;
	}

	// PCGバッファ
	if (render.pcgbuf) {
		delete[] render.pcgbuf;
		render.pcgbuf = NULL;
	}

	// グラフィックVRAMバッファ
	if (render.grpflag) {
		delete[] render.grpflag;
		render.grpflag = NULL;
	}
	if (render.grpbuf[0]) {
		delete[] render.grpbuf[0];
		for (i=0; i<4; i++) {
			render.grpbuf[i] = NULL;
		}
	}

	// テキストVRAMバッファ
	if (render.textflag) {
		delete[] render.textflag;
		render.textflag = NULL;
	}
	if (render.textbuf) {
		delete[] render.textbuf;
		render.textbuf = NULL;
	}
	if (render.textout) {
		delete[] render.textout;
		render.textout = NULL;
	}

	// パレットバッファ
	if (render.palbuf) {
		delete[] render.palbuf;
		render.palbuf = NULL;
	}

	// 基本クラスへ
	Device::Cleanup();
}

//---------------------------------------------------------------------------
//
//	リセット
//
//---------------------------------------------------------------------------
void FASTCALL Render::Reset()
{
	TVRAM *tvram;
	GVRAM *gvram;
	int i;
	int j;
	int k;
	DWORD **ptr;

	ASSERT(this);
	LOG0(Log::Normal, "リセット");

	// ビデオコントローラよりポインタ取得
	ASSERT(vc);
	render.palvc = (const WORD*)vc->GetPalette();

	// テキストVRAMよりポインタ取得
	tvram = (TVRAM*)vm->SearchDevice(MAKEID('T', 'V', 'R', 'M'));
	ASSERT(tvram);
	render.texttv = tvram->GetTVRAM();

	// グラフィックVRAMよりポインタ取得
	gvram = (GVRAM*)vm->SearchDevice(MAKEID('G', 'V', 'R', 'M'));
	ASSERT(gvram);
	render.grpgv = gvram->GetGVRAM();

	// スプライトコントローラよりポインタ取得
	sprite = (Sprite*)vm->SearchDevice(MAKEID('S', 'P', 'R', ' '));
	ASSERT(sprite);
	render.sprmem = sprite->GetPCG() - 0x8000;

	// ワークエリア初期化
	render.first = 0;
	render.last = 0;
	render.enable = TRUE;
	render.act = TRUE;
	render.count = 2;

	// ワークエリア初期化(crtc, vc)
	render.crtc = FALSE;
	render.vc = FALSE;

	// ワークエリア初期化(コントラスト)
	// SysPort::Reset()のsysport.contrast=0と一致させ、リセット直後にcontrast=0書込が
	// 同値スキップされても確実にコントラスト0(消灯)テーブルを参照するようにする
	render.contlevel = 0;
	render.contrast = FALSE;

	// ワークエリア初期化(パレット)
	render.palette = FALSE;
	render.palptr = render.palbuf;

	// ワークエリア初期化(テキスト)
	render.texten = FALSE;
	render.textx = 0;
	render.texty = 0;

	// ワークエリア初期化(グラフィック)
	for (i=0; i<4; i++) {
		render.grpen[i] = FALSE;
		render.grpx[i] = 0;
		render.grpy[i] = 0;
	}
	render.grptype = 4;

	// ワークエリア初期化(PCG)
	// リセット直後はBG,Spriteともすべて表示しない→PCGは未使用
	memset(render.pcgready, 0, sizeof(render.pcgready));
	memset(render.pcguse, 0, sizeof(render.pcguse));
	memset(render.pcgpal, 0, sizeof(render.pcgpal));

	// ワークエリア初期化(スプライト)
	memset(render.spptr, 0, sizeof(DWORD*) * 128 * 512);
	memset(render.spreg, 0, sizeof(render.spreg));
	memset(render.spuse, 0, sizeof(render.spuse));

	// ワークエリア初期化(BG)
	memset(render.bgreg, 0, sizeof(render.bgreg));
	render.bgdisp[0] = FALSE;
	render.bgdisp[1] = FALSE;
	render.bgarea[0] = FALSE;
	render.bgarea[1] = TRUE;
	render.bgsize = FALSE;
	render.bgx[0] = 0;
	render.bgx[1] = 0;
	render.bgy[0] = 0;
	render.bgy[1] = 0;

	// ワークエリア初期化(BG/スプライト)
	render.bgspflag = FALSE;
	render.bgspdisp = FALSE;
	memset(render.bgspmod, 0, sizeof(render.bgspmod));

	// BGの初期化状態をつくる(すべて0000)
	for (i=0; i<(64*64); i++) {
		render.bgreg[0][i] = 0x10000;
		render.bgreg[1][i] = 0x10000;
	}
	render.pcgready[0] = TRUE;
	render.pcguse[0] = (64 * 64) * 2;
	render.pcgpal[0] = (64 * 64) * 2;
	memset(render.pcgbuf, 0, (16 * 16) * sizeof(DWORD));
	for (i=0; i<64; i++) {
		ptr = &render.bgptr[0][i << 3];
		for (j=0; j<64; j++) {
			for (k=0; k<8; k++) {
				ptr[(k << 7) + 0] = &render.pcgbuf[k << 4];
				ptr[(k << 7) + 1] = (DWORD*)0x10000;
			}
			ptr += 2;
		}
		ptr = &render.bgptr[0][(512 + (i << 3)) << 7];
		for (j=0; j<64; j++) {
			for (k=0; k<8; k++) {
				ptr[(k << 7) + 0] = &render.pcgbuf[k << 4];
				ptr[(k << 7) + 1] = (DWORD*)0x10000;
			}
			ptr += 2;
		}
		ptr = &render.bgptr[1][i << 10];
		for (j=0; j<64; j++) {
			for (k=0; k<8; k++) {
				ptr[(k << 7) + 0] = &render.pcgbuf[k << 4];
				ptr[(k << 7) + 1] = (DWORD*)0x10000;
			}
			ptr += 2;
		}
	}

	// ワークエリア初期化(合成)
	render.mixtype = 0;

	// =========================================================================
	// リセット時にテキスト・グラフィックのダーティフラグ(textflag/textmod/grpflag/grpmod)も初期化
	// 【修正理由】
	// TVRAM::Reset()でtvramを0クリアしても、textflag/textmodがFALSEのままだと
	// Render::Text()が古いtextbuf(X=768..1023等)を再変換せず残したままパレット適用してしまい、
	// リセット後の起動画面右側に縦帯状のゴミが発生していたため、Init()同様に全フラグを初期化する。
	// =========================================================================
	if (render.textflag) {
		for (i = 0; i < 1024 * 32; i++) render.textflag[i] = TRUE;
	}
	if (render.grpflag) {
		memset(render.grpflag, 0, sizeof(BOOL) * 32 * 512 * 4);
	}
	for (i = 0; i < 512 * 4; i++) {
		render.grpmod[i] = FALSE;
	}
	for (i = 0; i < 1024; i++) {
		render.textmod[i] = TRUE;
		render.textpal[i] = TRUE;
		render.mix[i] = TRUE;
	}
	// =========================================================================
	// リセット時にレンダラ内部の全中間キャッシュ・合成バッファを初期状態へクリア
	// 【修正理由】
	// TVRAM/GVRAM/Spriteの各デバイスがリセットで実体メモリをゼロクリアしても、
	// Render側の展開済みバッファ(textbuf/textout/grpbuf/bgspbuf/mixbuf)に
	// リセット前の描画データが残留していると、再起動後の画面に前の映像や
	// 縦線状のキャッシュ残骸が混入するため、Init()時と同様に全キャッシュを初期化する。
	// =========================================================================
	if (render.textbuf) {
		memset(render.textbuf, 0, 1024 * 1024);
	}
	if (render.textout) {
		memset(render.textout, 0, sizeof(DWORD) * 1024 * (1024 + 1));
	}
	if (render.grpbuf[0]) {
		for (i = 0; i < 512 * 1024 * 4; i++) {
			render.grpbuf[0][i] = REND_COLOR0;
		}
	}
	for (i = 0; i < 512 * 4; i++) {
		render.grppal[i] = TRUE;
	}
	if (render.bgspbuf) {
		for (i = 0; i < 512 * 512 + 16; i++) {
			render.bgspbuf[i] = REND_COLOR0;
		}
	}
	if (render.drawflag) {
		memset(render.drawflag, 0, sizeof(BOOL) * 64 * 1024);
	}
	if (render.mixbuf && render.mixwidth > 0 && render.mixheight > 0) {
		memset(render.mixbuf, 0, sizeof(DWORD) * render.mixwidth * render.mixheight);
	}
}

//---------------------------------------------------------------------------
//
//	セーブ
//
//---------------------------------------------------------------------------
BOOL FASTCALL Render::Save(Fileio *fio, int ver)
{
	ASSERT(this);
	LOG0(Log::Normal, "セーブ");

	return TRUE;
}

//---------------------------------------------------------------------------
//
//	ロード
//
//---------------------------------------------------------------------------
BOOL FASTCALL Render::Load(Fileio *fio, int ver)
{
	ASSERT(this);
	LOG0(Log::Normal, "ロード");

	return TRUE;
}

//---------------------------------------------------------------------------
//
//	設定適用
//
//---------------------------------------------------------------------------
void FASTCALL Render::ApplyCfg(const Config *config)
{
	ASSERT(config);
	LOG0(Log::Normal, "設定適用");
}

//---------------------------------------------------------------------------
//
//	フレーム開始
//
//---------------------------------------------------------------------------
void FASTCALL Render::StartFrame()
{
	CRTC::crtc_t crtcdata;
	int i;

	ASSERT(this);

	// render.enableが有効ならスキップせず毎フレーム描画する
	// (count != 0 でスキップすると1フレームおきの無敵点滅スプライトが消灯側と同期して消えるため)
	if (!render.enable) {
		render.act = FALSE;
		return;
	}

	// このフレームはレンダリングする
	render.act = TRUE;

	// ラスタをクリア
	render.first = 0;
	render.last = -1;

	// =========================================================================
	// V-BLANK(フレーム開始時)における暗転消灯(contlevel==0)時の合成バッファクリア
	// 【修正理由・X68000実機ハードウェア仕様】
	// X68000実機ではシステムポート($E8E001)のコントラストが0(contlevel==0)のとき、
	// CRT出力が完全消灯(黒)状態となる。暗転中にV-BLANKでmixbuf全体をゼロ(黒)クリアし
	// 描画更新フラグ(drawflag)を全更新状態にしておくことで、暗転明けに別解像度の
	// シーンへフェードインする際、前シーン(256x256等)の白残像が画面左半分に残る現象を防ぐ。
	// =========================================================================
	if ((render.contlevel == 0) && render.mixbuf && (render.mixwidth > 0) && (render.mixheight > 0)) {
		memset(render.mixbuf, 0, sizeof(DWORD) * render.mixwidth * render.mixheight);
		if (render.drawflag) {
			for (i = 0; i < 64 * 1024; i++) {
				render.drawflag[i] = TRUE;
			}
		}
	}

	// CRTCフラグを検査
	if (render.crtc) {
#if defined(REND_LOG)
		LOG0(Log::Normal, "CRTC処理");
#endif	// REND_LOG

		// データ取得
		crtc->GetCRTC(&crtcdata);

		// h_dots、v_dotsが0なら保留
		if ((crtcdata.h_dots == 0) || (crtcdata.v_dots == 0)) {
			return;
		}

		// 変更前の解像度を保持(画面拡大時の全クリア判定に使用)
		int prev_w = render.width;
		int prev_h = render.height;

		// 情報をコピー
		render.width = crtcdata.h_dots;
		render.h_mul = crtcdata.h_mul;
		render.height = crtcdata.v_dots;
		render.v_mul = crtcdata.v_mul;
		render.lowres = crtcdata.lowres;
		if ((render.v_mul == 2) && !render.lowres) {
			render.height >>= 1;
		}

		// 合成バッファの処理長を調整
		render.mixlen = render.width;
		if (render.mixwidth < render.width) {
			render.mixlen = render.mixwidth;
		}

		// =========================================================================
		// 解像度切替時の合成バッファクリアおよび描画更新フラグ同期
		// 【修正理由】
		// 1. 狭い解像度から広い解像度へ拡大する際(256x256 -> 512x256等)は、前解像度の
		//    白画面が左半分(X=0..255)や上半分に残像として1フレーム残るのを防ぐため、
		//    V-BLANK開始時に mixbuf 全体をゼロ(黒)クリアする。
		// 2. 逆に広い解像度から狭い解像度へ縮小する際(512x256 -> 256x256等)で明るく発光中の
		//    場合(contlevel > 0)は、既存領域を黒クリアしないことで白画面中の1フレーム黒
		//    フラッシュを防止する。
		// =========================================================================
		if (render.mixbuf && render.mixwidth > 0 && render.mixheight > 0) {
			if ((render.width > prev_w) || (render.height > prev_h) || (render.contlevel == 0)) {
				memset(render.mixbuf, 0, sizeof(DWORD) * render.mixwidth * render.mixheight);
			}
		}
		if (render.drawflag) {
			for (i = 0; i < 64 * 1024; i++) {
				render.drawflag[i] = TRUE;
			}
		}
		// スプライトリセット(mixlenに依存するため)
		SpriteReset();

		// 全ライン合成
		for (i=0; i<1024; i++) {
			render.mix[i] = TRUE;
		}

		// オフ
		render.crtc = FALSE;
	}
}

//---------------------------------------------------------------------------
//
//	フレーム終了
//
//---------------------------------------------------------------------------
void FASTCALL Render::EndFrame()
{
	ASSERT(this);

	// 無効なら何もしない
	if (!render.act) {
		return;
	}

	// =========================================================================
	// フレーム終了時の残ラスタ確定処理
	// 【修正理由・X68000実機CRTC/レンダラ同期仕様】
	// 1. 31kHz倍密256ラインモード(v_mul==2 && !lowres)では、StartFrame() で render.height が
	//    論理ライン数(256)へ半減される一方、Process() 内のループ変数(render.first / render.last)は
	//    物理走査ラスタ数(512 = render.height << 1)を基準として i >> 1 で出力ラインを決定する。
	// 2. 従来の render.last = render.height (256) では、解像度切替直後(512x256 -> 256x256)の
	//    フレームで出力ライン 0..127 (上半分)しか生成されず、下半分(Y=128..255)が StartFrame() で
	//    ゼロクリアされた真っ黒のまま残ってしまい、ホワイトアウト中に1フレーム黒くパチっと瞬いていた。
	// 3. 物理走査ラスタ終端(end_scan = (v_mul==2 && !lowres) ? (render.height << 1) : render.height)まで
	//    確実に Process() を実行し、全ライン(Y=0..255)を漏れなく合成する。
	// =========================================================================
	int end_scan = ((render.v_mul == 2) && !render.lowres) ? (render.height << 1) : render.height;
	if ((render.last > 0) || ((render.first == 0) && (end_scan > 0) && render.mix[0])) {
		render.last = end_scan;
		Process();
	}

	// カウントUp
	render.count++;

	// 無効化
	render.act = FALSE;

	// =========================================================================
	// V-BLANK開始(EndFrame完了＝全走査ラスタ描画完了)時の完成フレーム確定通知
	// 【修正理由・X68000実機V-Sync同期仕様・全機種/Android APK共通】
	// Render::EndFrame() はCRTCが全走査線(V-DISP)を描画し終えてV-BLANKに入った瞬間に呼ばれる。
	// この瞬間に完成済みの mixbuf をフロントバッファへスナップショット保存することで、
	// 次フレームのV-DISP走査途中(上1/3等)の描きかけバッファが画面出力されるのを完全に防ぐ。
	// =========================================================================
	if (x68k_on_render_endframe) {
		x68k_on_render_endframe(this);
	}
}

//---------------------------------------------------------------------------
//
//	合成バッファセット
//
//---------------------------------------------------------------------------
void FASTCALL Render::SetMixBuf(DWORD *buf, int width, int height)
{
	int i;

	ASSERT(this);
	ASSERT(width >= 0);
	ASSERT(height >= 0);

	// 設定
	render.mixbuf = buf;
	render.mixwidth = width;
	render.mixheight = height;

	// 合成バッファの処理長を調整
	render.mixlen = render.width;
	if (render.mixwidth < render.width) {
		render.mixlen = render.mixwidth;
	}

	// すべての合成を指示
	for (i=0; i<1024; i++) {
		render.mix[i] = TRUE;
	}
}

//---------------------------------------------------------------------------
//
//	CRTCセット
//
//---------------------------------------------------------------------------
void FASTCALL Render::SetCRTC()
{
	ASSERT(this);

	// フラグONのみ
	render.crtc = TRUE;
	render.vc = TRUE;
}

//---------------------------------------------------------------------------
//
//	VCセット
//
//---------------------------------------------------------------------------
void FASTCALL Render::SyncRaster()
{
	// ラスタ途中でレジスタ(VC/パレット/スクロール/BG/SP)が書き換えられる直前に、
	// 現在のCRTC走査ラスタ(v_scan)までのレンダリングを確定させる。
	// これにより FZ戦記アクシス等のラスタワイプ位置ズレ・段違いを解消する。
	if (render.act && crtc && !crtc->GetWorkAddr()->v_blank) {
		int scan = (int)crtc->GetWorkAddr()->v_scan;
		if (scan > render.last) {
			render.last = scan;
			Process();
		}
	}
}

void FASTCALL Render::SetVC()
{
	ASSERT(this);

	SyncRaster();
	// フラグONのみ
	render.vc = TRUE;
}

//---------------------------------------------------------------------------
//
//	VC処理
//
//---------------------------------------------------------------------------
void FASTCALL Render::Video()
{
	const VC::vc_t *p;
	const CRTC::crtc_t *q;
	int type;
	int i;
	int j;
	int sp;
	int gr;
	int tx;
	int map[4];
	DWORD *ptr[4];
	DWORD shift[4];
	DWORD an[4];

	// VCフラグを降ろす
	render.vc = FALSE;

	// フラグON
	for (i=0; i<1024; i++) {
		render.mix[i] = TRUE;
	}

	// VCデータ、CRTCデータを取得
	p = vc->GetWorkAddr();
	q = crtc->GetWorkAddr();

	// テキストイネーブル
	if (p->ton && !q->tmem) {
		render.texten = TRUE;
	}
	else {
		render.texten = FALSE;
	}

	// グラフィックタイプ
	type = 0;
	if (!p->siz) {
		type = (int)(p->col + 1);
	}
	if (type != render.grptype) {
		render.grptype = type;
		for (i=0; i<512*4; i++) {
			render.grppal[i] = TRUE;
		}
	}

	// グラフィックイネーブル、優先度マップ
	render.mixpage = 0;
	for (i=0; i<4; i++) {
		render.grpen[i] = FALSE;
		map[i] = -1;
		an[i] = 512 - 1;
	}
	render.mixpage = 0;
	if (!q->gmem) {
		switch (render.grptype) {
			// 1024x1024x1
			case 0:
				render.grpen[0] = p->gon;
				if (render.grpen[0]) {
					map[0] = 0;
					render.mixpage = 1;
					an[0] = 1024 - 1;
				}
				break;
			// =========================================================================
			// 512x512x4 (16色x4面モード) のページ優先順位マップ構築
			// 【修正理由・X68000実機VIPSハードウェア仕様】
			// 1. VC::VR1L($E82501)の gp[page] は「page番(0..3)の優先順位(0:最前面〜3:最背面)」を表す。
			// 2. VC::VR2L($E82600)の GS0..GS3 (p->gs[0..3]) は「物理ページ番号(0..3)」ではなく、
			//    「優先度スロット(prio=0..3)ごとの表示ON/OFFスイッチ」として機能する。
			//    (例: VR1=$121B で Page3=prio0, Page2=prio1, Page1=prio2, Page0=prio3 のとき、
			//     VR2=$004E (GS=$0E: bit0=0, bit1..3=1) を書き込むと prio=0 の Page3 が非表示となり、
			//     prio=1..3 に割り当てられた Page2 -> Page1 -> Page0 のみが前面から順に合成される)
			// 3. 以前は gs[page] と物理ページ番号で判定していたため、VR1=$121B / VR2=$004E 時に
			//    Page0(prio=3)が誤って非表示になり、本来隠すべきPage3(prio=0)が表示されていた。
			// 4. 対策として、256色モード(case 2)と同様に優先度スロット(prio=0..3)の昇順で
			//    p->gs[prio] が有効なスロットを走査し、該当優先度のページを前面から順に登録する。
			// =========================================================================
			case 1: {
				BOOL used[4] = { FALSE, FALSE, FALSE, FALSE };
				for (int prio = 0; prio < 4; prio++) {
					// この優先度スロット(prio)の表示スイッチ(GS)がOFFならスキップ
					if (!p->gs[prio]) continue;
					for (int page = 0; page < 4; page++) {
						if (!used[page] && p->gp[page] == (DWORD)prio) {
							used[page] = TRUE;
							render.grpen[page] = TRUE;
							map[render.mixpage++] = page;
						}
					}
				}
				break;
			}
			// =========================================================================
			// 512x512x2 (256色x2面モード) のページ優先順位マップ構築
			// 【修正理由・ハードウェア仕様】
			// 1. X68000実機VIPS($E82501 VR1L)では、各4bitプレーン(0..3)の優先順位(0:最前面〜3:最背面)が
			//    gp[0]..gp[3] に割り当てられる(256色モードでは Page0=Plane0+1, Page2=Plane2+3)。
			// 2. X68000実機VIPS($E82600 VR2L)の GS0..GS3 (p->gs[0..3]) は「物理ページ番号」ではなく、
			//    「優先度スロット(prio=0..3)ごとの表示ON/OFFスイッチ」として機能する。
			//    (例: VR1=$124E で Page2がprio=0/1、Page0がprio=2/3 のとき、GS=$0C(bit2,3=1)を
			//     書き込むと prio=2,3 に割り当てられた Page0 が表示ON、Page2 が表示OFFになる)
			// 3. 以前は gs[0]&&gs[1] を無条件に Page0、gs[2]&&gs[3] を Page2 と固定判定していたため、
			//    gp の優先度を入れ替えたダブルバッファ切替時に表示面と非表示面が逆転し、
			//    裏画面(黒画面)が表示されて文字画面やタイトル画面が消える不具合が発生していた。
			// 4. 対策として、優先度(prio=0..3)の昇順で gs[prio] が有効なスロットを走査し、
			//    該当優先度に割り当てられたページ(Page0 または Page2)を前面から順に登録する。
			// =========================================================================
			case 2: {
				// 特殊ケース: GON=1 かつ GS0..3 がすべて0の場合は Page0 のみ有効表示
				if (p->gon && !p->gs[0] && !p->gs[1] && !p->gs[2] && !p->gs[3]) {
					map[0] = 0;
					render.grpen[0] = TRUE;
					render.mixpage = 1;
					break;
				}
				BOOL added0 = FALSE;	// Page0(ブロック0: Plane0+1) 登録済みフラグ
				BOOL added2 = FALSE;	// Page2(ブロック2: Plane2+3) 登録済みフラグ
				for (int prio = 0; prio < 4; prio++) {
					// この優先度スロット(prio)の表示スイッチ(GS)がOFFならスキップ
					if (!p->gs[prio]) continue;
					// Plane0 または Plane1 がこの優先度(prio)なら Page0(ブロック0) を有効化
					if (!added0 && (p->gp[0] == (DWORD)prio || p->gp[1] == (DWORD)prio)) {
						added0 = TRUE;
						map[render.mixpage++] = 0;
						render.grpen[0] = TRUE;
					}
					// Plane2 または Plane3 がこの優先度(prio)なら Page2(ブロック2) を有効化
					if (!added2 && (p->gp[2] == (DWORD)prio || p->gp[3] == (DWORD)prio)) {
						added2 = TRUE;
						map[render.mixpage++] = 2;
						render.grpen[2] = TRUE;
					}
				}
				break;
			}
			// 512x512x1 (65536色モード: GON=1かつGS0..3=0000時もページ0を有効表示)
			case 3:
			case 4:
				if (p->gon && !p->gs[0] && !p->gs[1] && !p->gs[2] && !p->gs[3]) {
					render.grpen[0] = TRUE;
					render.mixpage = 1;
					map[0] = 0;
					break;
				}
				render.grpen[0] = TRUE;
				render.mixpage = 1;
				map[0] = 0;
				for (i=0; i<4; i++) {
					if (!p->gs[i]) {
						render.grpen[0] = FALSE;
						render.mixpage = 0;
						map[0] = -1;
						break;
					}
				}
				break;
			default:
				ASSERT(FALSE);
				break;
		}
	}

	// グラフィックバッファをセット
	j = 0;
	for (i=0; i<4; i++) {
		if (map[i] >= 0) {
			ASSERT((map[i] >= 0) && (map[i] <= 3));
			ptr[j] = render.grpbuf[ map[i] ];
			if (render.grptype == 0) {
				shift[j] = 11;
			}
			else {
				shift[j] = 10;
			}
			ASSERT(j <= i);
			map[j] = map[i];
			j++;
		}
	}

	// 優先順位を取得
	tx = p->tx;
	sp = p->sp;
	gr = p->gr;
	// =========================================================================
	// X68000 VIPS ($E82600 VR2) ハードウェア真理値表に基づく特殊合成モード判定
	// 【修正理由】
	// 以前は HP=1 単独でも全画素無条件に半透明ブレンドしていたため、EXON=0 や BP=1 指定の
	// ゲーム(イース1 PD版等)で画面最上端ラスタに不要な半透明加算(1ラインゴミ)が発生していた。
	// X68000 実機 VIPS 仕様通り EXON ビットを親スイッチとして以下の4モードに厳密分岐する:
	//   - vips_mode = 0 : EXON=0 (特殊機能すべて無効・通常の優先順位合成のみ)
	//   - vips_mode = 1 : EXON=1, HP=0, BP=1 (特殊プライオリティ: bit0=1画素のみ最前面へ)
	//   - vips_mode = 2 : EXON=1, HP=1, BP=1 (特殊半透明: bit0=1画素のみ直下レイヤと50%合成)
	//   - vips_mode = 3 : EXON=1, HP=1, BP=0 かつ GG/GT=1 (面単位半透明: 対象面全体を50%合成)
	// =========================================================================
	render.ex_prio = (p->exon && !p->hp && p->bp) ? TRUE : FALSE;
	// 256色モードで EXON=1 かつ B/P=1 のときパレット参照のbit0マスクを有効化し、変化時はグラフィックパレット再変換を要求
	int next_bp256 = (p->exon && p->bp && render.grptype == 2) ? 1 : 0;
	if (g_vips_bp256_mask != next_bp256) {
		g_vips_bp256_mask = next_bp256;
		for (i = 0; i < 512 * 4; i++) render.grppal[i] = TRUE;
	}
	render.vips_mode = 0;
	if (p->exon) {
		if (!p->hp && p->bp) {
			render.vips_mode = 1;
		} else if (p->hp && p->bp) {
			render.vips_mode = 2;
		} else if (p->hp && !p->bp && (p->gg || p->gt || p->ah)) {
			render.vips_mode = 3;
		}
	}

	// タイプ初期化
	render.mixtype = 0;

	// BG/スプライト表示切替か
	if ((q->hd >= 2) || (!p->son)) {
		if (render.bgspflag) {
			// BG/スプライト表示ON->OFF
			render.bgspflag = FALSE;
			for (i=0; i<512; i++) {
				render.bgspmod[i] = TRUE;
			}
			render.bgspdisp = sprite->IsDisplay();
		}
	}
	else {
		if (!render.bgspflag) {
			// BG/スプライト表示OFF->ON
			render.bgspflag = TRUE;
			for (i=0; i<512; i++) {
				render.bgspmod[i] = TRUE;
			}
			render.bgspdisp = sprite->IsDisplay();
		}
	}

	// 設定(q->hd >= 2の場合はスプライト面なし)
	if ((q->hd >= 2) || (!p->son)) {
		// スプライトなし
		if (!render.texten) {
			// テキストなし
			if (render.mixpage == 0) {
				// グラフィックなし(type=0)
				render.mixtype = 0;
				return;
			}
			if (render.mixpage == 1) {
				// グラフィック1面のみ(type=1)
				render.mixptr[0] = ptr[0];
				render.mixshift[0] = shift[0];
				render.mixx[0] = &render.grpx[ map[0] ];
				render.mixy[0] = &render.grpy[ map[0] ];
				render.mixand[0] = an[0];
				render.mixtype = 1;
				return;
			}
			if (render.mixpage == 2) {
				// グラフィック2面のみ(type=2)
				for (i=0; i<2; i++) {
					render.mixptr[i] = ptr[i];
					render.mixshift[i] = shift[i];
					render.mixx[i] = &render.grpx[ map[i] ];
					render.mixy[i] = &render.grpy[ map[i] ];
					render.mixand[i] = an[i];
				}
				render.mixtype = 2;
				return;
			}
			ASSERT((render.mixpage == 3) || (render.mixpage == 4));
			// グラフィック3面以上のみ(type=4)
			for (i=0; i<render.mixpage; i++) {
				render.mixptr[i + 4] = ptr[i];
				render.mixshift[i + 4] = shift[i];
				render.mixx[i + 4] = &render.grpx[ map[i] ];
				render.mixy[i + 4] = &render.grpy[ map[i] ];
				render.mixand[i + 4] = an[i];
			}
			render.mixtype = 4;
			return;
		}
		// テキストあり
		if (render.mixpage == 0) {
			// グラフィックなし。テキストのみ(type=1)
			render.mixptr[0] = render.textout;
			render.mixshift[0] = 10;
			render.mixx[0] = &render.textx;
			render.mixy[0] = &render.texty;
			render.mixand[0] = 1024 - 1;
			render.mixtype = 1;
				return;
		}
		if (render.mixpage == 1) {
			// テキスト+グラフィック1面
			if (tx < gr) {
				// テキスト前面(type=3)
				render.mixptr[0] = render.textout;
				render.mixshift[0] = 10;
				render.mixx[0] = &render.textx;
				render.mixy[0] = &render.texty;
				render.mixand[0] = 1024 - 1;
				render.mixptr[1] = ptr[0];
				render.mixshift[1] = shift[0];
				render.mixx[1] = &render.grpx[ map[0] ];
				render.mixy[1] = &render.grpy[ map[0] ];
				render.mixand[1] = an[0];
				render.mixtype = 3;
				return;
			}
			// グラフィック前面(type=3,tx=grはグラフィック前面、大戦略II)
			render.mixptr[1] = render.textout;
			render.mixshift[1] = 10;
			render.mixx[1] = &render.textx;
			render.mixy[1] = &render.texty;
			render.mixand[1] = 1024 - 1;
			render.mixptr[0] = ptr[0];
			render.mixshift[0] = shift[0];
			render.mixx[0] = &render.grpx[ map[0] ];
			render.mixy[0] = &render.grpy[ map[0] ];
			render.mixand[0] = an[0];
			render.mixtype = 3;
			return;
		}
		// テキスト+グラフィック2面以上(type=5, type=6)
		ASSERT((render.mixpage >= 2) && (render.mixpage <= 6));
		render.mixptr[0] = render.textout;
		render.mixshift[0] = 10;
		render.mixx[0] = &render.textx;
		render.mixy[0] = &render.texty;
		render.mixand[0] = 1024 - 1;
		for (i=0; i<render.mixpage; i++) {
			render.mixptr[i + 4] = ptr[i];
			render.mixshift[i + 4] = shift[i];
			render.mixx[i + 4] = &render.grpx[ map[i] ];
			render.mixy[i + 4] = &render.grpy[ map[i] ];
			render.mixand[i + 4] = an[i];
		}
		if (tx < gr) {
			render.mixtype = 5;
		}
		else {
			render.mixtype = 6;
		}
		return;
	}

	// スプライトあり
	if (!render.texten) {
		// テキストなし
		if (render.mixpage == 0) {
			// グラフィックなし、スプライトのみ(type=1)
			render.mixptr[0] = render.bgspbuf;
			render.mixshift[0] = 9;
			render.mixx[0] = &render.zero;
			render.mixy[0] = &render.zero;
			render.mixand[0] = 512 - 1;
			render.mixtype = 1;
			return;
		}
		if (render.mixpage == 1) {
			// スプライト+グラフィック1面(type=3)
			if (sp < gr) {
				// スプライト前面
				render.mixptr[0] = render.bgspbuf;
				render.mixshift[0] = 9;
				render.mixx[0] = &render.zero;
				render.mixy[0] = &render.zero;
				render.mixand[0] = 512 - 1;
				render.mixptr[1] = ptr[0];
				render.mixshift[1] = shift[0];
				render.mixx[1] = &render.grpx[ map[0] ];
				render.mixy[1] = &render.grpy[ map[0] ];
				render.mixand[1] = an[0];
				render.mixtype = 3;
				return;
			}
			// グラフィック前面(sp=grは不明)
			render.mixptr[1] = render.bgspbuf;
			render.mixshift[1] = 9;
			render.mixx[1] = &render.zero;
			render.mixy[1] = &render.zero;
			render.mixand[1] = 512 - 1;
			render.mixptr[0] = ptr[0];
			render.mixshift[0] = shift[0];
			render.mixx[0] = &render.grpx[ map[0] ];
			render.mixy[0] = &render.grpy[ map[0] ];
			render.mixand[0] = an[0];
			render.mixtype = 3;
			return;
		}
		// スプライト+グラフィック2面以上(type=5, type=6)
		ASSERT((render.mixpage >= 2) && (render.mixpage <= 4));
		render.mixptr[0] = render.bgspbuf;
		render.mixshift[0] = 9;
		render.mixx[0] = &render.zero;
		render.mixy[0] = &render.zero;
		render.mixand[0] = 512 - 1;
		for (i=0; i<render.mixpage; i++) {
			render.mixptr[i + 4] = ptr[i];
			render.mixshift[i + 4] = shift[i];
			render.mixx[i + 4] = &render.grpx[ map[i] ];
			render.mixy[i + 4] = &render.grpy[ map[i] ];
			render.mixand[i + 4] = an[i];
		}
		if (sp < gr) {
			render.mixtype = 5;
		}
		else {
			render.mixtype = 6;
		}
		return;
	}

	// テキストあり
	if (render.mixpage == 0) {
		// グラフィックなし。テキスト＋スプライト(type=3)
		if (tx <= sp) {
			// tx=spはテキスト前面(LMZ2)
			render.mixptr[0] = render.textout;
			render.mixshift[0] = 10;
			render.mixx[0] = &render.textx;
			render.mixy[0] = &render.texty;
			render.mixand[0] = 1024 - 1;
			render.mixptr[1] = render.bgspbuf;
			render.mixshift[1] = 9;
			render.mixx[1] = &render.zero;
			render.mixy[1] = &render.zero;
			render.mixand[1] = 512 - 1;
			render.mixtype = 3;
			return;
		}
		// スプライト前面
		render.mixptr[1] = render.textout;
		render.mixshift[1] = 10;
		render.mixx[1] = &render.textx;
		render.mixy[1] = &render.texty;
		render.mixand[1] = 1024 - 1;
		render.mixptr[0] = render.bgspbuf;
		render.mixshift[0] = 9;
		render.mixx[0] = &render.zero;
		render.mixy[0] = &render.zero;
		render.mixand[0] = 512 - 1;
		render.mixtype = 3;
		return;
	}

	// 優先順位決定
	// 【修正理由】X68000 VIPS仕様では優先度値が同一の場合、ハードウェア固定優先順位として
	// Text(最前面) > Sprite/BG > Graphic(最背面) の順で合成される。
	// 元の連続if文では3面同値等の組み合わせでTextが最背面に回ることがあったため重み付けで確定させる。
	int w_tx = tx * 4 + 0;
	int w_sp = sp * 4 + 1;
	int w_gr = gr * 4 + 2;
	int r_tx = (w_tx > w_sp) + (w_tx > w_gr);
	int r_sp = (w_sp > w_tx) + (w_sp > w_gr);
	int r_gr = (w_gr > w_tx) + (w_gr > w_sp);
	render.mixmap[r_tx] = 0;
	render.mixmap[r_sp] = 1;
	render.mixmap[r_gr] = 2;

	if (render.mixpage == 1) {
		// テキスト＋スプライト＋グラフィック1面(type=7)
		render.mixptr[0] = render.textout;
		render.mixshift[0] = 10;
		render.mixx[0] = &render.textx;
		render.mixy[0] = &render.texty;
		render.mixand[0] = 1024 - 1;
		render.mixptr[1] = render.bgspbuf;
		render.mixshift[1] = 9;
		render.mixx[1] = &render.zero;
		render.mixy[1] = &render.zero;
		render.mixand[1] = 512 - 1;
		render.mixptr[2] = ptr[0];
		render.mixshift[2] = shift[0];
		render.mixx[2] = &render.grpx[ map[0] ];
		render.mixy[2] = &render.grpy[ map[0] ];
		render.mixand[2] = an[0];
		render.mixtype = 7;
		return;
	}

	// テキスト＋スプライト＋グラフィック２面以上(type=8)
	render.mixptr[0] = render.textout;
	render.mixshift[0] = 10;
	render.mixx[0] = &render.textx;
	render.mixy[0] = &render.texty;
	render.mixand[0] = 1024 - 1;
	render.mixptr[1] = render.bgspbuf;
	render.mixshift[1] = 9;
	render.mixx[1] = &render.zero;
	render.mixy[1] = &render.zero;
	render.mixand[1] = 512 - 1;
	for (i=0; i<render.mixpage; i++) {
		render.mixptr[i + 4] = ptr[i];
		render.mixshift[i + 4] = shift[i];
		render.mixx[i + 4] = &render.grpx[ map[i] ];
		render.mixy[i + 4] = &render.grpy[ map[i] ];
		render.mixand[i + 4] = an[i];
	}
	render.mixtype = 8;
}

//---------------------------------------------------------------------------
//
//	コントラスト設定
//
//---------------------------------------------------------------------------
void FASTCALL Render::SetContrast(int cont)
{
	// システムポートの時点で一致チェックを行うので、異なっている場合のみ
	ASSERT(this);
	ASSERT((cont >= 0) && (cont <= 15));

	// 変更とフラグON
	render.contlevel = cont;
	render.contrast = TRUE;
}

//---------------------------------------------------------------------------
//
//	コントラスト取得
//
//---------------------------------------------------------------------------
int FASTCALL Render::GetContrast() const
{
	ASSERT(this);
	ASSERT((render.contlevel >= 0) && (render.contlevel <= 15));

	return render.contlevel;
}

//---------------------------------------------------------------------------
//
//	コントラスト処理
//
//---------------------------------------------------------------------------
void FASTCALL Render::Contrast()
{
	int i;

	// ポイント位置を変更、フラグDown
	render.palptr = render.palbuf;
	render.palptr += (render.contlevel << 16);
	render.contrast = FALSE;

	// パレットフラグを全てUp
	for (i=0; i<0x200; i++) {
		render.palmod[i] = TRUE;
	}
	render.palette = TRUE;
}

//---------------------------------------------------------------------------
//
//	パレット作成
//
//---------------------------------------------------------------------------
void FASTCALL Render::MakePalette()
{
	DWORD *p;
	int ratio;
	int i;
	int j;

	ASSERT(render.palbuf);

	// 初期化
	p = render.palbuf;

	// コントラストループ
	// X68000実機システムポート($E8E001)仕様: コントラスト値0は完全消灯(ratio=0)となる。
	// 従来の 256 - ((15 - i) << 4) では i=0 時に ratio=16 が残り、暗転(フェードアウト)中の
	// VRAM/パレット書き換え途中映像がうっすら見えてしまっていたため i=0 を 0 とする。
	for (i=0; i<16; i++) {
		// 比率を算出
		ratio = (i == 0) ? 0 : (256 - ((15 - i) << 4));

		// 作成ループ
		for (j=0; j<0x10000; j++) {
			*p++ = ConvPalette(j, ratio);
		}
	}
}

//---------------------------------------------------------------------------
//
//	パレット変換
//
//---------------------------------------------------------------------------
DWORD FASTCALL Render::ConvPalette(int color, int ratio)
{
	DWORD r;
	DWORD g;
	DWORD b;

	// assert
	ASSERT((color >= 0) && (color < 0x10000));
	ASSERT((ratio >= 0) && (ratio <= 0x100));

	// 全てコピー
	r = (DWORD)color;
	g = (DWORD)color;
	b = (DWORD)color;

	// MSBからG:5、R:5、B:5、I:1の順になっている
	// これを R:8 G:8 B:8のDWORDに変換。b31-b24は使わない
	r <<= 13;
	r &= 0xf80000;
	g &= 0x00f800;
	b <<= 2;
	b &= 0x0000f8;

	// 輝度ビットは一律Up(元データが0の場合も、!=0にする効果あり)
	if (color & 1) {
		r |= 0x070000;
		g |= 0x000700;
		b |= 0x000007;
	}

	// コントラストを影響させる
	b *= ratio;
	b >>= 8;
	g *= ratio;
	g >>= 8;
	g &= 0xff00;
	r *= ratio;
	r >>= 8;
	r &= 0xff0000;

	return (DWORD)(r | g | b);
}

//---------------------------------------------------------------------------
//
//	パレット取得
//
//---------------------------------------------------------------------------
const DWORD* FASTCALL Render::GetPalette() const
{
	ASSERT(this);
	ASSERT(render.paldata);

	return render.paldata;
}

//---------------------------------------------------------------------------
//
//	パレット処理
//
//---------------------------------------------------------------------------
void FASTCALL Render::Palette()
{
	DWORD data;
	BOOL tx;
	BOOL gr;
	BOOL sp;
	int i;
	int j;

	// フラグOFF
	tx = FALSE;
	gr = FALSE;
	sp = FALSE;

	// グラフィック
	for (i=0; i<0x100; i++) {
		if (render.palmod[i]) {
			data = (DWORD)render.palvc[i];
			render.paldata[i] = render.palptr[data];

			// グラフィックに影響、フラグOFF
			gr = TRUE;
			render.palmod[i] = FALSE;

			// 透明色の処理 (パレット0番のみREND_COLOR0。I=0純黒の透過はMixGrp/Mix段階で判定)
			if (i == 0) {
				render.paldata[i] |= REND_COLOR0;
			}

			// 65536色のためのパレットデータ設定
			j = i >> 1;
			if (i & 1) {
				j += 128;
			}
			render.pal64k[j * 2 + 0] = (BYTE)(data >> 8);
			render.pal64k[j * 2 + 1] = (BYTE)data;
		}
	}

	// テキスト兼スプライト
	for (i=0x100; i<0x110; i++) {
		if (render.palmod[i]) {
			data = (DWORD)render.palvc[i];
			render.paldata[i] = render.palptr[data];

			// テキストに影響、フラグOFF
			tx = TRUE;
			render.palmod[i] = FALSE;

			// =====================================================================
			// テキスト・BG・スプライト共通パレット0番($E82200 = $100)の透明色判定
			// 【修正理由・X68000実機VIPSハードウェア仕様・全機種/Android APK共通】
			// 1. X68000実機VIPSでは、テキスト/BG/スプライト共通パレット0番($E82200)は
			//    パレット値(data)が$0000のときのみ透明(REND_COLOR0: 下位グラフィック透過)となる。
			// 2. パレット$100に$0001(黒幕)や$0842等の非ゼロ値が書き込まれている場合は
			//    「不透明のバックドロップカラー(黒幕・背景色)」として機能し、背面の
			//    グラフィック面(遷移中の裏画面や描画途中の空・キャラ)を完全に覆い隠す。
			// 3. 以前は i==0x100 に対して無条件で REND_COLOR0 を付与していたため、
			//    $0001等の黒幕設定が常に透明化されて背面レイヤが透けて見えていた。
			// =====================================================================
			// =====================================================================
			// テキスト・BG・スプライト共通パレット0番($E82200 = $100)の透明色仕様
			// 【X68000実機VIPSハードウェア仕様・全機種/Android APK共通】
			// 1. X68000実機VIPSでは、パレット$100($E82200)は設定値($0000/非ゼロ)に関わらず
			//    レイヤ間プライオリティ合成においては常に透明(REND_COLOR0: 下位レイヤ透過)となる。
			// 2. これにより、最前面BG0窓の内側をパレット0で抜いて背面グラフィック(pal[020]=$683F等)
			//    やテキストを表示する演出(グラナダOP等)が実機通りに機能する。
			// =====================================================================
			if (i == 0x100) {
				render.paldata[i] |= REND_COLOR0;
				// 0x100はBG・スプライトにも必ず影響
				sp = TRUE;
			}

			// PCG検査
			memset(&render.pcgready[0], 0, sizeof(BOOL) * 256);
			if (render.pcgpal[0] > 0) {
				sp = TRUE;
			}
		}
	}

	// スプライト
	for (i=0x110; i<0x200; i++) {
		if (render.palmod[i]) {
			// スプライトに影響、フラグOFF
			data = (DWORD)render.palvc[i];
			render.paldata[i] = render.palptr[data];
			render.palmod[i] = FALSE;

			// 透明色の処理 (各パレットバンク0番のみREND_COLOR0。キャラの黒輪郭線$0000は透過させない)
			if ((i & 0x00f) == 0) {
				render.paldata[i] |= REND_COLOR0;
			}

			// PCG検査
			memset(&render.pcgready[(i & 0xf0) << 4], 0, sizeof(BOOL) * 256);
			if (render.pcgpal[(i & 0xf0) >> 4] > 0) {
				sp = TRUE;
			}
		}
	}

	// グラフィックフラグ
	if (gr) {
		// フラグON
		for (i=0; i<512*4; i++) {
			render.grppal[i] = TRUE;
		}
	}

	// テキストフラグ
	if (tx) {
		for (i=0; i<1024; i++) {
			render.textpal[i] = TRUE;
		}
	}

	// スプライトフラグ
	if (sp) {
		for (i=0; i<512; i++) {
			render.bgspmod[i] = TRUE;
		}
	}

	// パレットフラグOFF
	render.palette = FALSE;
}

//---------------------------------------------------------------------------
//
//	テキストスクロール
//
//---------------------------------------------------------------------------
void FASTCALL Render::TextScrl(DWORD x, DWORD y)
{
	SyncRaster();
	int i;

	ASSERT(this);
	ASSERT(x < 1024);
	ASSERT(y < 1024);

	// 比較チェック
	if ((render.textx == x) && (render.texty == y)) {
		return;
	}

	// ワーク更新
	render.textx = x;
	render.texty = y;

	// フラグON
	if (render.texten) {
#if defined(REND_LOG)
		LOG2(Log::Normal, "テキストスクロール x=%d y=%d", x, y);
#endif	// REND_LOG

		for (i=0; i<1024; i++) {
			render.mix[i] = TRUE;
		}
	}
}

//---------------------------------------------------------------------------
//
//	テキストコピー
//
//---------------------------------------------------------------------------
void FASTCALL Render::TextCopy(DWORD src, DWORD dst, DWORD plane)
{
	ASSERT(this);
	ASSERT((src >= 0) && (src < 256));
	ASSERT((dst >= 0) && (dst < 256));
	ASSERT(plane < 16);

	// アセンブラサブ
	RendTextCopy(&render.texttv[src << 9],
				 &render.texttv[dst << 9],
				 plane,
				 &render.textflag[dst << 7],
				 &render.textmod[dst << 2]);
}

//---------------------------------------------------------------------------
//
//	テキストバッファ取得
//
//---------------------------------------------------------------------------
const DWORD* FASTCALL Render::GetTextBuf() const
{
	ASSERT(this);
	ASSERT(render.textout);

	return render.textout;
}

//---------------------------------------------------------------------------
//
//	テキスト処理
//
//---------------------------------------------------------------------------
void FASTCALL Render::Text(int raster)
{
	int y;

	// assert
	ASSERT((raster >= 0) && (raster < 1024));
	ASSERT(render.texttv);
	ASSERT(render.textflag);
	ASSERT(render.textbuf);
	ASSERT(render.palbuf);

	// ディセーブルなら何もしない
	if (!render.texten) {
		return;
	}

	// 実画面Y算出
	y = (raster + render.texty) & 0x3ff;

	// 変更フラグ(逐次型)
	if (render.textmod[y]) {
		// フラグ処理
		render.textmod[y] = FALSE;
		render.mix[raster] = TRUE;

		// 水平垂直変換
		RendTextMem(render.texttv + (y << 7),
					render.textflag + (y << 5),
					render.textbuf + (y << 10));

		// 垂直パレット変換
		RendTextPal(render.textbuf + (y << 10),
					render.textout + (y << 10),
					render.textflag + (y << 5),
					render.paldata + 0x100);
	}

	// パレット(一括型)
	if (render.textpal[y]) {
		// フラグ処理
		render.textpal[y] = FALSE;

		// 垂直パレット変換
		RendTextAll(render.textbuf + (y << 10),
					render.textout + (y << 10),
					render.paldata + 0x100);
		render.mix[raster] = TRUE;

		// y == 1023ならコピーする
		if (y == 1023) {
			memcpy(render.textout + (1024 << 10), render.textout + (1023 << 10), sizeof(DWORD) * 1024);
		}
	}
}

//---------------------------------------------------------------------------
//
//	グラフィックバッファ取得
//
//---------------------------------------------------------------------------
const DWORD* FASTCALL Render::GetGrpBuf(int index) const
{
	ASSERT(this);
	ASSERT((index >= 0) && (index <= 3));

	ASSERT(render.grpbuf[index]);
	return render.grpbuf[index];
}

//---------------------------------------------------------------------------
//
//	グラフィックスクロール
//
//---------------------------------------------------------------------------
void FASTCALL Render::GrpScrl(int block, DWORD x, DWORD y)
{
	SyncRaster();
	BOOL flag;
	int i;

	ASSERT(this);
	ASSERT((block >= 0) && (block <= 3));
	ASSERT(x < 1024);
	ASSERT(y < 1024);

	// 比較チェック。非表示なら更新なし
	flag = FALSE;
	if ((render.grpx[block] != x) || (render.grpy[block] != y)) {
		render.grpx[block] = x;
		render.grpy[block] = y;
		flag = render.grpen[block];
	}

	// フラグ処理
	if (!flag) {
		return;
	}

#if defined(REND_LOG)
	LOG3(Log::Normal, "グラフィックスクロール block=%d x=%d y=%d", block, x, y);
#endif	// REND_LOG

	for (i=0; i<1024; i++) {
		render.mix[i] = TRUE;
	}
}

//---------------------------------------------------------------------------
//
//	グラフィック処理
//
//---------------------------------------------------------------------------
void FASTCALL Render::Grp(int block, int raster)
{
	int i;
	int y;
	int offset;

	ASSERT((block >= 0) && (block <= 3));
	ASSERT((raster >= 0) && (raster < 1024));
	ASSERT(render.grpbuf[block]);
	ASSERT(render.grpgv);

	if (render.grptype == 0) {
		// 1024モードはページ0をみる
		if (!render.grpen[0]) {
			return;
		}
	}
	else {
		// それ以外
		if (!render.grpen[block]) {
			return;
		}
	}

	// タイプ別
	switch (render.grptype) {
		// タイプ0:1024×1024 16Color
		case 0:
			// オフセット算出
			offset = (raster + render.grpy[0]) & 0x3ff;
			y = offset & 0x1ff;

			// 表示対象チェック
			if ((offset < 512) && (block >= 2)) {
				return;
			}
			if ((offset >= 512) && (block < 2)) {
				return;
			}

			// パレットの場合は全領域処理
			if (render.grppal[y + (block << 9)]) {
				render.grppal[y + (block << 9)] = FALSE;
				render.grpmod[y + (block << 9)] = FALSE;
				for (i=0; i<32; i++) {
					render.grpflag[(y << 5) + (block << 14) + i] = FALSE;
				}
				switch (block) {
					// 上半分はブロック0で代表
					case 0:
						if (Rend1024A(render.grpgv + (y << 10),
									render.grpbuf[0] + (offset << 11),
									render.paldata) != 0) {
							render.mix[raster] = TRUE;
						}
					case 1:
						break;
					// 下半分はブロック2で代表
					case 2:
						if (Rend1024B(render.grpgv + (y << 10),
									render.grpbuf[0] + (offset << 11),
									render.paldata) != 0) {
							render.mix[raster] = TRUE;
						}
					case 3:
						break;
				}
				return;
			}

			// それ以外はgrpmodを見て処理
			if (!render.grpmod[y + (block << 9)]) {
				return;
			}
			render.grpmod[y + (block << 9)] = FALSE;
			render.mix[raster] = TRUE;
			switch (block) {
				// ブロック0-左上
				case 0:
					Rend1024C(render.grpgv + (y << 10),
								render.grpbuf[0] + (offset << 11),
								render.grpflag + (y << 5),
								render.paldata);
					break;
				// ブロック1-右上
				case 1:
					Rend1024D(render.grpgv + (y << 10),
								render.grpbuf[0] + (offset << 11),
								render.grpflag + (y << 5) + 0x4000,
								render.paldata);
					break;
				// ブロック2-左下
				case 2:
					Rend1024E(render.grpgv + (y << 10),
								render.grpbuf[0] + (offset << 11),
								render.grpflag + (y << 5) + 0x8000,
								render.paldata);
					break;
				// ブロック3-右下
				case 3:
					Rend1024F(render.grpgv + (y << 10),
								render.grpbuf[0] + (offset << 11),
								render.grpflag + (y << 5) + 0xc000,
								render.paldata);
					break;
			}
			return;

		// タイプ1:512×512 16Color
		case 1:
			switch (block) {
				// ページ0
				case 0:
					y = (raster + render.grpy[0]) & 0x1ff;
					// パレット
					if (render.grppal[y]) {
						render.grppal[y] = FALSE;
						render.grpmod[y] = FALSE;
						for (i=0; i<32; i++) {
							render.grpflag[(y << 5) + i] = FALSE;
						}
						if (Rend16A(render.grpgv + (y << 10),
										render.grpbuf[0] + (y << 10),
										render.paldata) != 0) {
							render.mix[raster] = TRUE;
						}
						return;
					}
					// 通常
					if (render.grpmod[y]) {
						render.grpmod[y] = FALSE;
						render.mix[raster] = TRUE;
						Rend16B(render.grpgv + (y << 10),
								render.grpbuf[0] + (y << 10),
								render.grpflag + (y << 5),
								render.paldata);
					}
					return;
				// ページ1
				case 1:
					y = (raster + render.grpy[1]) & 0x1ff;
					// パレット
					if (render.grppal[y + 512]) {
						render.grppal[y + 512] = FALSE;
						render.grpmod[y + 512] = FALSE;
						for (i=0; i<32; i++) {
							render.grpflag[(y << 5) + i + 0x4000] = FALSE;
						}
						if (Rend16C(render.grpgv + (y << 10),
										render.grpbuf[1] + (y << 10),
										render.paldata) != 0) {
							render.mix[raster] = TRUE;
						}
						return;
					}
					// 通常
					if (render.grpmod[y + 512]) {
						render.grpmod[y + 512] = FALSE;
						render.mix[raster] = TRUE;
						Rend16D(render.grpgv + (y << 10),
								render.grpbuf[1] + (y << 10),
								render.grpflag + (y << 5) + 0x4000,
								render.paldata);
					}
					return;
				// ページ2
				case 2:
					y = (raster + render.grpy[2]) & 0x1ff;
					// パレット
					if (render.grppal[y + 1024]) {
						render.grppal[y + 1024] = FALSE;
						render.grpmod[y + 1024] = FALSE;
						for (i=0; i<32; i++) {
							render.grpflag[(y << 5) + i + 0x8000] = FALSE;
						}
						if (Rend16E(render.grpgv + (y << 10),
										render.grpbuf[2] + (y << 10),
										render.paldata) != 0) {
							render.mix[raster] = TRUE;
						}
						return;
					}
					// 通常
					if (render.grpmod[y + 1024]) {
						render.grpmod[y + 1024] = FALSE;
						render.mix[raster] = TRUE;
						Rend16F(render.grpgv + (y << 10),
								render.grpbuf[2] + (y << 10),
								render.grpflag + (y << 5) + 0x8000,
								render.paldata);
					}
					return;
				// ページ3
				case 3:
					y = (raster + render.grpy[3]) & 0x1ff;
					// パレット
					if (render.grppal[y + 1536]) {
						render.grppal[y + 1536] = FALSE;
						render.grpmod[y + 1536] = FALSE;
						for (i=0; i<32; i++) {
							render.grpflag[(y << 5) + i + 0xC000] = FALSE;
						}
						if (Rend16G(render.grpgv + (y << 10),
										render.grpbuf[3] + (y << 10),
										render.paldata) != 0) {
							render.mix[raster] = TRUE;
						}
						return;
					}
					// 通常
					if (render.grpmod[y + 1536]) {
						render.grpmod[y + 1536] = FALSE;
						render.mix[raster] = TRUE;
						Rend16H(render.grpgv + (y << 10),
								render.grpbuf[3] + (y << 10),
								render.grpflag + (y << 5) + 0xC000,
								render.paldata);
					}
					return;
			}
			return;

		// タイプ2:512×512 256Color
		case 2:
			ASSERT((block == 0) || (block == 2));
			if (block == 0) {
				// オフセット算出
				y = (raster + render.grpy[0]) & 0x1ff;

				// パレットの場合は全領域処理
				if (render.grppal[y]) {
					render.grppal[y] = FALSE;
					render.grpmod[y] = FALSE;
					for (i=0; i<32; i++) {
						render.grpflag[(y << 5) + i] = FALSE;
					}
					if (Rend256C(render.grpgv + (y << 10),
									render.grpbuf[0] + (y << 10),
									render.paldata) != 0) {
						render.mix[raster] = TRUE;
					}
					return;
				}

				// それ以外はgrpmodを見て処理
				if (!render.grpmod[y]) {
					return;
				}

				render.grpmod[y] = FALSE;
				render.mix[raster] = TRUE;
				Rend256A(render.grpgv + (y << 10),
							render.grpbuf[0] + (y << 10),
							render.grpflag + (y << 5),
							render.paldata);
			}
			else {
				// オフセット算出
				y = (raster + render.grpy[2]) & 0x1ff;

				// パレットの場合は全領域処理
				if (render.grppal[0x400 + y]) {
					render.grppal[0x400 + y] = FALSE;
					render.grpmod[0x400 + y] = FALSE;
					for (i=0; i<32; i++) {
						render.grpflag[(y << 5) + i + 0x8000] = FALSE;
					}
					if (Rend256D(render.grpgv + (y << 10),
									render.grpbuf[2] + (y << 10),
									render.paldata) != 0) {
						render.mix[raster] = TRUE;
					}
					return;
				}

				// それ以外はgrpmodを見て処理
				if (!render.grpmod[0x400 + y]) {
					return;
				}

				render.grpmod[0x400 + y] = FALSE;
				render.mix[raster] = TRUE;

				// レンダリング
				Rend256B(render.grpgv + (y << 10),
							render.grpbuf[2] + (y << 10),
							render.grpflag + 0x8000 + (y << 5),
							render.paldata);
			}
			return;

		// タイプ3:512x512 未定義
		case 3:
		// タイプ4:512x512 65536Color
		case 4:
			ASSERT(block == 0);
			// オフセット算出
			y = (raster + render.grpy[0]) & 0x1ff;

			// パレットの場合は全領域処理
			if (render.grppal[y]) {
				render.grppal[y] = FALSE;
				render.grpmod[y] = FALSE;
				for (i=0; i<32; i++) {
					render.grpflag[(y << 5) + i] = FALSE;
				}
				if (Rend64KB(render.grpgv + (y << 10),
								render.grpbuf[0] + (y << 10),
								render.pal64k,
								render.palptr) != 0) {
					render.mix[raster] = TRUE;
				}
				return;
			}

			// それ以外はgrpmodを見て処理
			if (!render.grpmod[y]) {
				return;
			}
			render.grpmod[y] = FALSE;
			render.mix[raster] = TRUE;
			Rend64KA(render.grpgv + (y << 10),
						render.grpbuf[0] + (y << 10),
						render.grpflag + (y << 5),
						render.pal64k,
						render.palptr);
			return;
	}
}

//===========================================================================
//
//	レンダラ(BG・スプライト部)
//
//===========================================================================

//---------------------------------------------------------------------------
//
//	スプライトレジスタリセット
//
//---------------------------------------------------------------------------
void FASTCALL Render::SpriteReset()
{
	DWORD addr;
	WORD data;

	// スプライトレジスタ設定
	for (addr=0; addr<0x400; addr+=2) {
		data = *(WORD*)(&render.sprmem[addr]);
		SpriteReg(addr, data);
	}
}

//---------------------------------------------------------------------------
//
//	スプライトレジスタ変更
//
//---------------------------------------------------------------------------
void FASTCALL Render::SpriteReg(DWORD addr, DWORD data)
{
	SyncRaster();
	BOOL use;
	DWORD reg[4];
	DWORD *next;
	DWORD **ptr;
	int index;
	int i;
	int j;
	int offset;
	DWORD pcgno;

	ASSERT(this);
	ASSERT(addr < 0x400);
	ASSERT((addr & 1) == 0);

	// インデクシングとデータ制限
	index = (int)(addr >> 3);
	switch ((addr & 7) >> 1) {
		// X,Y(0～1023)
		case 0:
		case 1:
			data &= 0x3ff;
			break;
		// V,H,PAL,PCG
		case 2:
			data &= 0xcfff;
			break;
		// PRW(0,1,2,3)
		case 3:
			data &= 0x0003;
			break;
	}

	// ptr設定(&spptr[index << 9])
	ptr = &render.spptr[index << 9];

	// レジスタのバックアップ
	next = &render.spreg[index << 2];
	reg[0] = next[0];
	reg[1] = next[1];
	reg[2] = next[2];
	reg[3] = next[3];

	// レジスタへ書き込み
	render.spreg[addr >> 1] = data;

	// 今後有効になるかチェック
	use = TRUE;
	if (next[0] == 0) {
		use = FALSE;
	}
	if (next[0] >= (DWORD)(render.mixlen + 16)) {
		use = FALSE;
	}
	if (next[1] == 0) {
		use = FALSE;
	}
	if (next[1] >= (512 + 16)) {
		use = FALSE;
	}
	if (next[3] == 0) {
		use = FALSE;
	}

	// いままで無効で、これからも無効なら何もしない
	if (!render.spuse[index]) {
		if (!use) {
			return;
		}
	}

	// いままで有効なので、一度とめる
	if (render.spuse[index]) {
		// 無効処理(PCG)
		pcgno = reg[2] & 0xfff;
		ASSERT(render.pcguse[ pcgno ] > 0);
		render.pcguse[ pcgno ]--;
		pcgno >>= 8;
		ASSERT(render.pcgpal[ pcgno ] > 0);
		render.pcgpal[ pcgno ]--;

		// 無効処理(ポインタ)
		for (i=0; i<16; i++) {
			j = (int)(reg[1] - 16 + i);
			if ((j >= 0) && (j < 512)) {
				ptr[j] = NULL;
				render.bgspmod[j] = TRUE;
			}
		}

		// 今後無効なら、ここで終了
		if (!use) {
			render.spuse[index] = FALSE;
			return;
		}
	}

	// 登録処理(使用フラグ)
	render.spuse[index] = TRUE;

	// 登録処理(PCG)
	pcgno = next[2] & 0xfff;
	render.pcguse[ pcgno ]++;
	offset = pcgno << 8;
	pcgno >>= 8;
	render.pcgpal[ pcgno ]++;

	// PCGアドレスを計算、ポインタセット
	if (next[2] & 0x8000) {
		// V反転
		offset += 0xf0;
		for (i=0; i<16; i++) {
			j = (int)(next[1] - 16 + i);
			if ((j >= 0) && (j < 512)) {
				ptr[j] = &render.pcgbuf[offset];
				render.bgspmod[j] = TRUE;
			}
			offset -= 16;
		}
	}
	else {
		// ノーマル
		for (i=0; i<16; i++) {
			j = (int)(next[1] - 16 + i);
			if ((j >= 0) && (j < 512)) {
				ptr[j] = &render.pcgbuf[offset];
				render.bgspmod[j] = TRUE;
			}
			offset += 16;
		}
	}
}

//---------------------------------------------------------------------------
//
//	BGスクロール変更
//
//---------------------------------------------------------------------------
void FASTCALL Render::BGScrl(int page, DWORD x, DWORD y)
{
	SyncRaster();
	BOOL flag;
	int i;

	ASSERT((page == 0) || (page == 1));
	ASSERT(x < 1024);
	ASSERT(y < 1024);

	// 比較、一致してれば何もしない
	if ((render.bgx[page] == x) && (render.bgy[page] == y)) {
		return;
	}

	// 更新
	render.bgx[page] = x;
	render.bgy[page] = y;

	// 768×512なら無意味
	if (!render.bgspflag) {
		return;
	}

	// 表示中なら、BGSPMODを上げる
	flag = FALSE;
	if (render.bgdisp[0] && !(g_dbg_layer_mask & 0x08)) { // bit3でBG0のみ非表示
		flag = TRUE;
	}
	if (render.bgdisp[1] && !render.bgsize) {
		flag = TRUE;
	}
	if (flag) {
		for (i=0; i<512; i++) {
			render.bgspmod[i] = TRUE;
		}
	}
}

//---------------------------------------------------------------------------
//
//	BGコントロール変更
//
//---------------------------------------------------------------------------
void FASTCALL Render::BGCtrl(int index, BOOL flag)
{
	SyncRaster();
	int i;
	int j;
	BOOL areaflag[2];
	DWORD *reg;
	WORD *area;
	DWORD pcgno;
	DWORD low;
	DWORD mid;
	DWORD high;

	// フラグOFF
	areaflag[0] = FALSE;
	areaflag[1] = FALSE;

	// タイプ別
	switch (index) {
		// BG0 表示フラグ
		case 0:
			if (render.bgdisp[0] == flag) {
				return;
			}
			render.bgdisp[0] = flag;
			break;

		// BG1 表示フラグ
		case 1:
			if (render.bgdisp[1] == flag) {
				return;
			}
			render.bgdisp[1] = flag;
			break;

		// BG0 エリア変更
		case 2:
			if (render.bgarea[0] == flag) {
				return;
			}
			render.bgarea[0] = flag;
			areaflag[0] = TRUE;
			break;

		// BG1 エリア変更
		case 3:
			if (render.bgarea[1] == flag) {
				return;
			}
			render.bgarea[1] = flag;
			areaflag[1] = TRUE;
			break;

		// BGサイズ変更
		case 4:
			if (render.bgsize == flag) {
				return;
			}
			render.bgsize = flag;
			areaflag[0] = TRUE;
			areaflag[1] = TRUE;
			break;

		// その他(ありえない)
		default:
			ASSERT(FALSE);
			return;
	}

	// フラグ処理
	for (i=0; i<2; i++) {
		if (areaflag[i]) {
			// 現状で使っているrender.pcguseをカット
			reg = render.bgreg[i];
			for (j=0; j<(64 * 64); j++) {
				pcgno = reg[j];
				if (pcgno & 0x10000) {
					pcgno &= 0xfff;
					ASSERT(render.pcguse[ pcgno ] > 0);
					render.pcguse[ pcgno ]--;
					pcgno = (pcgno >> 8) & 0x0f;
					ASSERT(render.pcgpal[ pcgno ] > 0);
					render.pcgpal[ pcgno ]--;
				}
			}

			// データアドレスを算出($EBE000,$EBC000)
			area = (WORD*)render.sprmem;
			area += 0x6000;
			if (render.bgarea[i]) {
				area += 0x1000;
			}

			// 64×64ワードコピー。$10000のビットは常に0
			if (render.bgsize) {
				// 16x16はそのまま
				for (j=0; j<(64*64); j++) {
					render.bgreg[i][j] = (DWORD)area[j];
				}
			}
			else {
				// 8x8は工夫が必要。PCG(0-255)を>>2し、消えたbit0,1をbit17,18へ
				for (j=0; j<(64*64); j++) {
					low = (DWORD)area[j];
					mid = low;
					high = low;
					low >>= 2;
					low &= (64 - 1);
					mid &= 0xff00;
					high <<= 17;
					high &= 0x60000;
					render.bgreg[i][j] = (DWORD)(low | mid | high);
				}
			}

			// bgallのセット
			for (j=0; j<64; j++) {
				render.bgall[i][j] = TRUE;
			}
		}
	}

	// どの変更でも、768×512以外ならbgspmodを上げる
	if (render.bgspflag) {
		for (i=0; i<512; i++) {
			render.bgspmod[i] = TRUE;
		}
	}
}

//---------------------------------------------------------------------------
//
//	BGメモリ変更
//
//---------------------------------------------------------------------------
void FASTCALL Render::BGMem(DWORD addr, WORD data)
{
	BOOL flag;
	int i;
	int j;
	int index;
	int raster;
	DWORD pcgno;
	DWORD low;
	DWORD mid;
	DWORD high;

	ASSERT((addr >= 0xc000) && (addr < 0x10000));

	// ページループ
	for (i=0; i<2; i++) {
		// 該当ページのデータエリアと一致しているか
		flag = FALSE;
		if ((render.bgarea[i] == FALSE) && (addr < 0xe000)) {
			flag = TRUE;
		}
		if ((render.bgarea[i] == TRUE) && (addr >= 0xe000)) {
			flag = TRUE;
		}
		if (!flag) {
			continue;
		}

		// インデックス(<64x64)、レジスタポインタ取得
		index = (int)(addr & 0x1fff);
		index >>= 1;
		ASSERT((index >= 0) && (index < 64*64));
		pcgno = render.bgreg[i][index];

		// 以前のpcguseを消す
		if (pcgno & 0x10000) {
			pcgno &= 0xfff;
			ASSERT(render.pcguse[ pcgno ] > 0);
			render.pcguse[ pcgno ]--;
			pcgno = (pcgno >> 8) & 0x0f;
			ASSERT(render.pcgpal[ pcgno ] > 0);
			render.pcgpal[ pcgno ]--;
		}

		// コピー
		if (render.bgsize) {
			// 16x16はそのまま
			render.bgreg[i][index] = (DWORD)data;
		}
		else {
			// 8x8は工夫が必要。PCG(0-255)を>>2し、消えたbit0,1をbit17,18へ
			low = (DWORD)data;
			mid = low;
			high = low;
			low >>= 2;
			low &= (64 - 1);
			mid &= 0xff00;
			high <<= 17;
			high &= 0x60000;
			render.bgreg[i][index] = (DWORD)(low | mid | high);
		}

		// bgallを上げる
		render.bgall[i][index >> 6] = TRUE;

		// 表示中でなければ終了。bgsize=1でページ1の場合も終了
		if (!render.bgspflag || !render.bgdisp[i]) {
			continue;
		}
		if (render.bgsize && (i == 1)) {
			continue;
		}

		// スクロール位置から計算し、bgspmodを上げる
		index >>= 6;
		if (render.bgsize) {
			// 16x16
			// タイルY座標からスクロール量bgyを引いて影響画面ラスタを逆算
			raster = (index << 4) - (int)render.bgy[i];
			for (j=0; j<16; j++) {
				raster &= (1024 - 1);
				if ((raster >= 0) && (raster < 512)) {
					render.bgspmod[raster] = TRUE;
				}
				raster++;
			}
		}
		else {
			// 8x8
			// 8x8モード: タイルY座標からbgyを引いて影響画面ラスタを逆算
			raster = (index << 3) - (int)render.bgy[i];
			for (j=0; j<16; j++) {
				raster &= (512 - 1);
				render.bgspmod[raster] = TRUE;
				raster++;
			}
		}
	}
}

//---------------------------------------------------------------------------
//
//	PCGメモリ変更
//
//---------------------------------------------------------------------------
void FASTCALL Render::PCGMem(DWORD addr)
{
	int index;
	DWORD count;
	int i;

	ASSERT(this);
	ASSERT(addr >= 0x8000);
	ASSERT(addr < 0x10000);
	ASSERT((addr & 1) == 0);

	// インデックスを出す
	addr &= 0x7fff;
	index = (int)(addr >> 7);
	ASSERT((index >= 0) && (index < 256));

	// render.pcgreadyを消す
	for (i=0; i<16; i++) {
		render.pcgready[index + (i << 8)] = FALSE;
	}

	// render.pcguseが>0なら
	count = 0;
	for (i=0; i<16; i++) {
		count += render.pcguse[index + (i << 8)];
	}
	if (count > 0) {
		// 仕方ないので、BG/スプライト再合成を決定
		for (i=0; i<512; i++) {
			render.bgspmod[i] = TRUE;
		}
	}
}

//---------------------------------------------------------------------------
//
//	PCGバッファ取得
//
//---------------------------------------------------------------------------
const DWORD* FASTCALL Render::GetPCGBuf() const
{
	ASSERT(this);
	ASSERT(render.pcgbuf);

	return render.pcgbuf;
}

//---------------------------------------------------------------------------
//
//	BG/スプライトバッファ取得
//
//---------------------------------------------------------------------------
const DWORD* FASTCALL Render::GetBGSpBuf() const
{
	ASSERT(this);
	ASSERT(render.bgspbuf);

	return render.bgspbuf;
}

//---------------------------------------------------------------------------
//
//	BG/スプライト
//
//---------------------------------------------------------------------------
void FASTCALL Render::BGSprite(int raster)
{
	int i;
	DWORD *reg;
	DWORD **ptr;
	DWORD *buf;
	DWORD pcgno;

	// BGスプライトをMixしないフラグのチェックが必要か。下のASSERT。

	// BG,スプライトとも512までしか考えていない
	if (raster >= 512) return;
//	ASSERT((raster >= 0) && (raster < 512));

	// 横幅も512まで。これも大前提
	if (render.mixlen > 512) return;
//	ASSERT(render.mixlen <= 512);

	// フラグチェック、オフ、合成指示
	if (!render.bgspmod[raster]) {
		return;
	}
	// ラスタごとのBGスクロール・表示ON/OFFを保存/復元(ラスタ途中でBG切替するゲーム対策)
	DWORD saved_bgx[2] = { render.bgx[0], render.bgx[1] };
	DWORD saved_bgy[2] = { render.bgy[0], render.bgy[1] };
	BOOL saved_bgdisp[2] = { render.bgdisp[0], render.bgdisp[1] };
	if (!s_dbg_replaying) {
		for (int p = 0; p < 2; p++) {
			s_dbg_raster[raster].bgx_val[p] = render.bgx[p];
			s_dbg_raster[raster].bgy_val[p] = render.bgy[p];
			s_dbg_raster[raster].bgdisp_val[p] = render.bgdisp[p];
		}
	} else {
		for (int p = 0; p < 2; p++) {
			render.bgx[p] = s_dbg_raster[raster].bgx_val[p];
			render.bgy[p] = s_dbg_raster[raster].bgy_val[p];
			render.bgdisp[p] = s_dbg_raster[raster].bgdisp_val[p];
		}
	}
	render.bgspmod[raster] = FALSE;
	render.mix[raster] = TRUE;

	// バッファクリア
	// ここでパレット$100で埋める
	buf = &render.bgspbuf[raster << 9];
	// X68000実機CYNTHIA汎用ハードウェア仕様:
	// CRTCが31kHz倍密256ラインモード(v_mul==2 && !lowres)で、CYNTHIA($EB0810)が512ラインモード(v_res==1)の場合、
	// CYNTHIAは各走査線ごとに1ライン進行するため、倍密ラスタ(raster)に対し走査線2*rasterを参照する。
	int eff_raster = raster;
	if ((render.v_mul == 2) && !render.lowres && sprite) {
		Sprite::sprite_t sw;
		sprite->GetSprite(&sw);
		if (sw.v_res == 1) {
			eff_raster = raster << 1;
		}
	}
	// =========================================================================
	// CYNTHIA($EB0000) BG/スプライトバッファ(512ドット幅)の全幅展開処理
	// 【修正理由・X68000実機ハードウェア仕様】
	// 1. bgspbuf は1ラスタあたり512ドット(raster << 9)の固定幅バッファであり、
	//    16x16 BGマップ(tx=0..31)の左右マスク(tx=0..6: X=0..111, tx=25..31: X=400..511)も
	//    512ドット空間全体にわたって配置されている。
	// 2. ラスタ途中の解像度切替(wh=256x256 <=> wh=512x256)等で render.mixlen が256に
	//    なっている状態で BGSprite() が呼ばれると、X=0..255(左半分)のみ描画されて
	//    X=256..511(右側の黒マスク領域 X=400..511)が未描画のまま透明(REND_COLOR0)になり、
	//    画面右側のグラフィックが隠れずはみ出す不具合が生じていた。
	// 3. bgspbuf へのクリア・BG描画は常に512ドット全幅(bgsp_len=512)で行うことで、
	//    256/512切替のタイミングに左右されず右側のマスク領域まで確実に生成する。
	// =========================================================================
	int saved_mixlen = render.mixlen;
	int bgsp_len = (render.mixlen < 512) ? 512 : render.mixlen;
	if (!sprite->IsDisplay() || !render.bgspflag) {
		RendClrSprite(buf, render.paldata[0x100] | REND_COLOR0, bgsp_len);
		return;
	}
	render.mixlen = bgsp_len;
	RendClrSprite(buf, render.paldata[0x100], bgsp_len);
	if (FALSE) {
		// 非表示なら$80000000のビットは落とす(出たツイF3)
		RendClrSprite(buf, render.paldata[0x100] & 0x00ffffff, render.mixlen);
		return;
	}

	// 一番後ろにくる(PRW=1)スプライト
	reg = &render.spreg[127 << 2];
	ptr = &render.spptr[127 << 9];
	ptr += eff_raster;
	for (i=127; i>=0; i--) {
		if (render.spuse[i]) {
			// 使用中
			if (reg[3] == 1) {
				// PRW=1
				if (*ptr) {
					// 表示
					pcgno = reg[2] & 0xfff;
					if (!render.pcgready[pcgno]) {
						ASSERT(render.pcguse[pcgno] > 0);
						render.pcgready[pcgno] = TRUE;
						RendPCGNew(pcgno, render.sprmem, render.pcgbuf, render.paldata);
					}
					if (cmov) {
						RendSpriteC(*ptr, buf, reg[0], reg[2] & 0x4000);
					}
					else {
						RendSprite(*ptr, buf, reg[0], reg[2] & 0x4000);
					}
				}
			}
		}
		// 次のスプライト(SP0がもっとも手前)
		reg -= 4;
		ptr -= 512;
	}

	// BG1を表示
	if (render.bgdisp[1] && !render.bgsize) {
		BG(1, eff_raster, buf);
	}

	// 中間にくる(PRW=2)スプライト
	reg = &render.spreg[127 << 2];
	ptr = &render.spptr[127 << 9];
	ptr += eff_raster;
	for (i=127; i>=0; i--) {
		if (render.spuse[i]) {
			// 使用中
			if (reg[3] == 2) {
				// PRW=2
				if (*ptr) {
					// 表示
					pcgno = reg[2] & 0xfff;
					if (!render.pcgready[pcgno]) {
						ASSERT(render.pcguse[pcgno] > 0);
						render.pcgready[pcgno] = TRUE;
						RendPCGNew(pcgno, render.sprmem, render.pcgbuf, render.paldata);
					}
					if (cmov) {
						RendSpriteC(*ptr, buf, reg[0], reg[2] & 0x4000);
					}
					else {
						RendSprite(*ptr, buf, reg[0], reg[2] & 0x4000);
					}
				}
			}
		}
		// 次のスプライト(SP0がもっとも手前)
		reg -= 4;
		ptr -= 512;
	}

	// BG0を表示 (デバッグキー End で bit3 が立っている場合はBG0のみ非表示)
	// ※BG/スプライト内部の合成ではパレット0のみが透明であり、I=0黒も不透明として描画する
	if (render.bgdisp[0] && !(g_dbg_layer_mask & 0x08)) {
		BG(0, eff_raster, buf);
	}

	// 復元したスクロール値を戻す
	if (s_dbg_replaying) {
		for (int p = 0; p < 2; p++) {
			render.bgx[p] = saved_bgx[p];
			render.bgy[p] = saved_bgy[p];
			render.bgdisp[p] = saved_bgdisp[p];
		}
	}
	// 手前にくる(PRW=3)スプライト
	reg = &render.spreg[127 << 2];
	ptr = &render.spptr[127 << 9];
	ptr += eff_raster;
	for (i=127; i>=0; i--) {
		if (render.spuse[i]) {
			// 使用中
			if (reg[3] == 3) {
				// PRW=3
				if (*ptr) {
					// 表示
					pcgno = reg[2] & 0xfff;
					if (!render.pcgready[pcgno]) {
						ASSERT(render.pcguse[pcgno] > 0);
						render.pcgready[pcgno] = TRUE;
						RendPCGNew(pcgno, render.sprmem, render.pcgbuf, render.paldata);
					}
					if (cmov) {
						RendSpriteC(*ptr, buf, reg[0], reg[2] & 0x4000);
					}
					else {
						RendSprite(*ptr, buf, reg[0], reg[2] & 0x4000);
					}
				}
			}
		}
		// 次のスプライト(SP0がもっとも手前)
		reg -= 4;
		ptr -= 512;
	}

	// 合成処理(Mix)用に元の render.mixlen を復元
	render.mixlen = saved_mixlen;
}

//---------------------------------------------------------------------------
//
//	BG
//
//---------------------------------------------------------------------------
void FASTCALL Render::BG(int page, int raster, DWORD *buf)
{
	int y = render.bgy[page] + raster;
	y = render.bgsize ? ((y & 1023) >> 4) : ((y & 511) >> 3);
	if (render.bgall[page][y]) { render.bgall[page][y] = FALSE; BGBlock(page, y); }
	DWORD **ptr = render.bgptr[page];
	if (!render.bgsize) {
		ptr += (((render.bgy[page] + raster) & 511) << 7);
		auto span8 = [&](int sx, DWORD *dst, int slen) {
			if (slen <= 0) return;
			sx &= 511;
			if (sx & 7) {
				int r = 8 - (sx & 7); if (r > slen) r = slen;
				RendBG8P(&ptr[(sx & 0xfff8) >> 2], dst, sx & 7, r, render.pcgready, render.sprmem, render.pcgbuf, render.paldata);
				sx = (sx + r) & 511; dst += r; slen -= r;
			}
			int al = slen & ~7;
			if (al > 0) {
				if (cmov) RendBG8C(ptr, dst, sx >> 3, al, render.pcgready, render.sprmem, render.pcgbuf, render.paldata);
				else RendBG8(ptr, dst, sx >> 3, al, render.pcgready, render.sprmem, render.pcgbuf, render.paldata);
				sx = (sx + al) & 511; dst += al; slen -= al;
			}
			if (slen > 0) RendBG8P(&ptr[sx >> 2], dst, 0, slen, render.pcgready, render.sprmem, render.pcgbuf, render.paldata);
		};
		int x = render.bgx[page] & 511;
		if (x + render.mixlen <= 512) span8(x, buf, render.mixlen);
		else { int f = 512 - x; span8(x, buf, f); span8(0, buf + f, render.mixlen - f); }
		return;
	}
	ptr += (((render.bgy[page] + raster) & 1023) << 7);
	auto span16 = [&](int sx, DWORD *dst, int slen) {
		if (slen <= 0) return;
		sx &= 1023;
		if (sx & 15) {
			int r = 16 - (sx & 15); if (r > slen) r = slen;
			RendBG16P(&ptr[(sx & 0xfff0) >> 3], dst, sx & 15, r, render.pcgready, render.sprmem, render.pcgbuf, render.paldata);
			sx = (sx + r) & 1023; dst += r; slen -= r;
		}
		int al = slen & ~15;
		if (al > 0) {
			if (cmov) RendBG16C(ptr, dst, sx >> 4, al, render.pcgready, render.sprmem, render.pcgbuf, render.paldata);
			else RendBG16(ptr, dst, sx >> 4, al, render.pcgready, render.sprmem, render.pcgbuf, render.paldata);
			sx = (sx + al) & 1023; dst += al; slen -= al;
		}
		if (slen > 0) RendBG16P(&ptr[(sx >> 4) << 1], dst, 0, slen, render.pcgready, render.sprmem, render.pcgbuf, render.paldata);
	};
	int x = render.bgx[page] & 1023;
	if (x + render.mixlen <= 1024) span16(x, buf, render.mixlen);
	else { int f = 1024 - x; span16(x, buf, f); span16(0, buf + f, render.mixlen - f); }
}

//---------------------------------------------------------------------------
//
//	BG(ブロック処理)
//
//---------------------------------------------------------------------------
void FASTCALL Render::BGBlock(int page, int y)
{
	int i;
	int j;
	DWORD *reg;
	DWORD **ptr;
	DWORD *pcgbuf;
	DWORD bgdata;
	DWORD pcgno;

	ASSERT((page == 0) || (page == 1));
	ASSERT((y >= 0) && (y < 64));

	// レジスタポインタを得る
	reg = &render.bgreg[page][y << 6];

	// BGポインタを得る
	ptr = render.bgptr[page];
	if (render.bgsize) {
		ptr += (y << 11);
	}
	else {
		ptr += (y << 10);
	}

	// ループ
	for (i=0; i<64; i++) {
		// 取得
		bgdata = reg[i];

		// $10000が立っていればOK
		if (bgdata & 0x10000) {
			ptr += 2;
			continue;
		}

		// $10000をOR
		reg[i] |= 0x10000;

		// pcgnoを得る
		pcgno = bgdata & 0xfff;

		// サイズ別
		if (render.bgsize) {
			// 16x16
			pcgbuf = &render.pcgbuf[ (pcgno << 8) ];
			if (bgdata & 0x8000) {
				// 上下反転
				pcgbuf += 0xf0;
				for (j=0; j<16; j++) {
					ptr[0] = pcgbuf;
					ptr[1] = (DWORD*)bgdata;
					pcgbuf -= 0x10;
					ptr += 128;
				}
			}
			else {
				// 通常
				for (j=0; j<16; j++) {
					ptr[0] = pcgbuf;
					ptr[1] = (DWORD*)bgdata;
					pcgbuf += 0x10;
					ptr += 128;
				}
			}
			ptr -= 2048;
		}
		else {
			// 8x8。bit17,bit18を考慮する
			pcgbuf = &render.pcgbuf[ (pcgno << 8) ];
			if (bgdata & 0x20000) {
				pcgbuf += 0x80;
			}
			if (bgdata & 0x40000) {
				pcgbuf += 8;
			}

			if (bgdata & 0x8000) {
				// 上下反転
				pcgbuf += 0x70;
				for (j=0; j<8; j++) {
					ptr[0] = pcgbuf;
					ptr[1] = (DWORD*)bgdata;
					pcgbuf -= 0x10;
					ptr += 128;
				}
			}
			else {
				// 通常
				for (j=0; j<8; j++) {
					ptr[0] = pcgbuf;
					ptr[1] = (DWORD*)bgdata;
					pcgbuf += 0x10;
					ptr += 128;
				}
			}
			ptr -= 1024;
		}

		// 登録処理(PCG)
		render.pcguse[ pcgno ]++;
		pcgno = (pcgno >> 8) & 0x0f;
		render.pcgpal[ pcgno ]++;

		// ポインタを進める
		ptr += 2;
	}
}

//===========================================================================
//
//	レンダラ(合成部)
//
//===========================================================================

static inline const DWORD* fetch_ring_line(const DWORD *base, DWORD x0, DWORD mask, int len, DWORD *scratch)
{
	// X68000実機VIPS仕様に基づき、グラフィックVRAM(幅512または1024)をスクロール開始位置x0から
	// ラスタ長len(768x512時は768ドット)分だけリング循環読み出しする。
	// ・768x512モードでgrpxによる中央寄せスクロール(x0=352等)を行う場合でも、
	//   512ドット境界で打ち切られず右側領域(X=512..767)まで連続して正しく表示される。
	// ・GVRAM未描画領域はパレット0(REND_COLOR0:透明)のため、背面TVRAMを黒く隠す先祖返りも起きない。
	int width = (int)(mask + 1);
	if (len > width) {
		int rem = len;
		DWORD *dst = scratch;
		int pos = (int)x0;
		while (rem > 0) {
			int chunk = width - pos;
			if (chunk > rem) chunk = rem;
			memcpy(dst, base + pos, chunk * sizeof(DWORD));
			dst += chunk;
			rem -= chunk;
			pos = 0;
		}
		return scratch;
	}
	if ((int)x0 + len <= width) {
		return base + x0;
	}
	int first = width - (int)x0;
	memcpy(scratch, base + x0, first * sizeof(DWORD));
	memcpy(scratch + first, base, (len - first) * sizeof(DWORD));
	return scratch;
}

//---------------------------------------------------------------------------
//
//	合成
//
//---------------------------------------------------------------------------
void FASTCALL Render::Mix(int y)
{
	static DWORD buf[1024];
	static DWORD tmp0[1024];
	static DWORD tmp1[1024];
	static DWORD tmp2[1024];

	static int s_dm = 0x07; if (s_dm != g_dbg_layer_mask) { s_dm = g_dbg_layer_mask; for (int r=0;r<1024;r++) render.mix[r]=TRUE; for (int r=0;r<512;r++) render.bgspmod[r]=TRUE; }
	if ((!render.mix[y]) || (!render.mixbuf)) {
		return;
	}
	// 通常実行時はこのラスタのVC合成状態を保存し、ポーズ中デバッグ再合成時は保存済み状態を復元する
	if (y >= 0 && y < 1024) {
		if (!s_dbg_replaying) {
			s_dbg_raster[y].mixtype = render.mixtype;
			s_dbg_raster[y].mixpage = render.mixpage;
			for (int k = 0; k < 4; k++) s_dbg_raster[y].mixmap[k] = render.mixmap[k];
			s_dbg_raster[y].ex_prio = render.ex_prio;
			s_dbg_raster[y].vips_mode = render.vips_mode;
			s_dbg_raster[y].grpen_mask = (render.grpen[0]?1:0)|(render.grpen[1]?2:0)|(render.grpen[2]?4:0)|(render.grpen[3]?8:0);
			for (int k = 0; k < 8; k++) {
				s_dbg_raster[y].mixptr[k] = render.mixptr[k];
				s_dbg_raster[y].mixshift[k] = render.mixshift[k];
				s_dbg_raster[y].mixand[k] = render.mixand[k];
				s_dbg_raster[y].mixx_val[k] = render.mixx[k] ? *render.mixx[k] : 0;
				s_dbg_raster[y].mixy_val[k] = render.mixy[k] ? *render.mixy[k] : 0;
			}
		} else {
			render.mixtype = s_dbg_raster[y].mixtype;
			render.mixpage = s_dbg_raster[y].mixpage;
			for (int k = 0; k < 4; k++) render.mixmap[k] = s_dbg_raster[y].mixmap[k];
			render.ex_prio = s_dbg_raster[y].ex_prio;
			for (int k = 0; k < 8; k++) render.mixptr[k] = s_dbg_raster[y].mixptr[k];
			if (g_dbg_grp_page >= 0 && g_dbg_grp_page <= 3) {
				int tblk = g_dbg_grp_page;
				if (render.grptype == 2) tblk = (g_dbg_grp_page & 2);
				else if (render.grptype == 0 || render.grptype == 3 || render.grptype == 4) tblk = 0;
				DWORD* tptr = render.grpbuf[tblk];
				DWORD tshift = (render.grptype == 0) ? 11 : 10;
				DWORD tand = (render.grptype == 0) ? 1023 : 511;
				DWORD tx0 = render.grpx[tblk];
				DWORD ty0 = render.grpy[tblk];
				// 元のグラフィック1面表示構成(mixtype 1/3/7)へ差し替えて選択ページのみを表示
				if (render.mixtype == 2 || render.mixtype == 4) {
					render.mixtype = 1;
					render.mixptr[0] = tptr;
					render.mixshift[0] = tshift;
					render.mixand[0] = tand;
					s_dbg_raster[y].mixx_val[0] = tx0;
					s_dbg_raster[y].mixy_val[0] = ty0;
				} else if (render.mixtype == 5 || render.mixtype == 6) {
					int gslot = (render.mixtype == 5) ? 1 : 0;
					int oslot = 1 - gslot;
					if (oslot == 1) {
						render.mixptr[1] = render.mixptr[0];
						render.mixshift[1] = render.mixshift[0];
						render.mixand[1] = render.mixand[0];
						s_dbg_raster[y].mixx_val[1] = s_dbg_raster[y].mixx_val[0];
						s_dbg_raster[y].mixy_val[1] = s_dbg_raster[y].mixy_val[0];
					}
					render.mixtype = 3;
					render.mixptr[gslot] = tptr;
					render.mixshift[gslot] = tshift;
					render.mixand[gslot] = tand;
					s_dbg_raster[y].mixx_val[gslot] = tx0;
					s_dbg_raster[y].mixy_val[gslot] = ty0;
				} else if (render.mixtype == 8) {
					render.mixtype = 7;
					render.mixptr[2] = tptr;
					render.mixshift[2] = tshift;
					render.mixand[2] = tand;
					s_dbg_raster[y].mixx_val[2] = tx0;
					s_dbg_raster[y].mixy_val[2] = ty0;
				} else {
					for (int k = 0; k < 4; k++) {
						if (render.mixptr[k] == render.grpbuf[0] || render.mixptr[k] == render.grpbuf[1] ||
						    render.mixptr[k] == render.grpbuf[2] || render.mixptr[k] == render.grpbuf[3]) {
							render.mixptr[k] = tptr;
							render.mixshift[k] = tshift;
							render.mixand[k] = tand;
							s_dbg_raster[y].mixx_val[k] = tx0;
							s_dbg_raster[y].mixy_val[k] = ty0;
						}
					}
				}
			}
		}
	}
	if (render.mixheight <= y) {
		return;
	}
	ASSERT(render.mixlen > 0);

	render.mix[y] = FALSE;
	DWORD *q = &render.mixbuf[render.mixwidth * y];
	// 15kHzモード(lowres=TRUE: BEAST等の「画面モード切替」で選択される15kHz表示)時は、
	// 実機15kHzモニタの走査線特性に合わせて奇数ライン輝度を落とし、31kHz(高精細)との画質差を再現する
	auto apply_15khz_scanline = [&]() {
		if (render.lowres && (y & 1)) {
			for (int sx = 0; sx < render.mixlen; sx++) {
				DWORD c = q[sx];
				// 輝度を約68%に減衰 (1/2 + 3/16 = 11/16) して15kHz走査線感を表現
				DWORD r = ((c >> 16) & 0xff) * 11 >> 4;
				DWORD g = ((c >> 8) & 0xff) * 11 >> 4;
				DWORD b = (c & 0xff) * 11 >> 4;
				q[sx] = (r << 16) | (g << 8) | b;
			}
		}
	};

	auto get_line = [&](int idx, DWORD *scratch) -> const DWORD* {
		const DWORD *pt = render.mixptr[idx];
		bool hd = (pt == render.textout && !(g_dbg_layer_mask & 1))
		       || (pt == render.bgspbuf && !(g_dbg_layer_mask & 2))
		       || ((pt == render.grpbuf[0] || pt == render.grpbuf[1] || pt == render.grpbuf[2] || pt == render.grpbuf[3]) && !(g_dbg_layer_mask & 4));
		if (hd) {
			for (int x = 0; x < render.mixlen; x++) scratch[x] = REND_COLOR0;
			return scratch;
		}
		// ポーズ中の再合成時はラスタごとの保存済みスクロール座標を使用し、ステータスバーとの境界崩れを防ぐ
		DWORD cur_x = s_dbg_replaying ? s_dbg_raster[y].mixx_val[idx] : *render.mixx[idx];
		DWORD cur_y = s_dbg_replaying ? s_dbg_raster[y].mixy_val[idx] : *render.mixy[idx];
		int off = (cur_y + y) & render.mixand[idx];
		const DWORD *base = pt + (off << render.mixshift[idx]);
		DWORD mask = render.mixand[idx];
		DWORD x0 = cur_x & mask;
		const DWORD *line = fetch_ring_line(base, x0, mask, render.mixlen, scratch);
		return line;
	};

	// =========================================================================
	// X68000 VIPS 最終レイヤ合成における透明判定ヘルパー
	// 【修正理由】
	// X68000 実機 VIPS では、パレット0番(REND_COLOR0)に加えて「パレット出力が $0000
	// (G=0,R=0,B=0,I=0 の完全黒)」のドットを最終レイヤ合成で透明(下位レイヤ透過)として扱う。
	// (不透明の黒を表示したい場合は I=1 の $0001 を設定し、ConvPalette() で 0x070707 となる)
	// BG/スプライト同士の内部重ね合わせ(RendBG/RendSprite)は不透明のまま維持することで
	// キャラクタ黒輪郭線を保ちつつ、イースII城門前等のBG黒マスク透過を実機通りに再現する。
	// =========================================================================
	// 【修正理由】X68000実機VIPS仕様通り、最終レイヤ間合成においてはパレット0番(REND_COLOR0)に加えて
	// パレット出力が$0000(G=0,R=0,B=0,I=0の完全黒: 0x000000)のドットも透明(下位レイヤ透過)として扱う。
	// (不透明の黒を表示する場合は輝度ビットI=1の$0001が使用されConvPaletteで0x070707となるため透過しない)
	auto is_vips_trans = [](DWORD px) -> bool {
		return ((px & REND_COLOR0) != 0) || ((px & 0x00ffffff) == 0);
	};

	// =========================================================================
	// X68000実機VIPS仕様: グラフィック面有効時(mixpage > 0)の全透過画素バックドロップカラー
	// 【修正理由・X68000実機ハードウェア仕様】
	// 1. X68000実機VIPSでは、グラフィックレイヤが合成に参加している状態(mixpage > 0)で
	//    全レイヤ画素が透明(パレット0番/REND_COLOR0 または $0000)となった場合の最終背景色には、
	//    テキスト/スプライトパレット0番($E82200 = paldata[0x100])ではなく、
	//    グラフィックパレット0番($E82000 = paldata[0]、システムポートのコントラスト反映済み)が
	//    バックドロップカラーとして出力される。
	// 2. グラナダOPのホワイトアウト頂点(F=07866..07926: 1.10秒間)では、グラフィック1面有効
	//    (mix=1, mixpage=1)のまま全画素を透明にし pal[0]=$FFFF(白) を設定して白画面を維持するため、
	//    ここで paldata[0] を出力することで実機通りの真っ白な余韻を再現できる。
	// 3. 一方、グラフィックレイヤが不参加の時(mixpage == 0: 全レイヤOFFやテキスト/BGのみ有効時)は
	//    無信号黒(0)を出力するため、出たな!!ツインビーDEMOのコナミロゴ表示中(mix=1, mixpage=0)に
	//    グラフィックパレット0番の濃紺背景が漏れ出して裏画面が浮き出る先祖返りや、
	//    シーン切替時の青フラッシュ再発も完全に防止できる。
	// =========================================================================
	const DWORD backdrop = (render.mixpage > 0 && render.paldata) ? (render.paldata[0] & 0x00ffffff) : 0;

	switch (render.mixtype) {
		case 0: {
			BOOL *df = render.drawflag + (y << 6);
			for (int x = 0; x < render.mixlen; x++) {
				if (q[x] != backdrop) { q[x] = backdrop; df[x >> 4] = TRUE; }
			}
			apply_15khz_scanline();
			return;
		}

		case 1: {
			const DWORD *sp0 = get_line(0, tmp0);
			BOOL *df = render.drawflag + (y << 6);
			for (int x = 0; x < render.mixlen; x++) {
				DWORD c = is_vips_trans(sp0[x]) ? backdrop : (sp0[x] & 0x00ffffff);
				if (q[x] != c) { q[x] = c; df[x >> 4] = TRUE; }
			}
			apply_15khz_scanline();
			return;
		}

		case 2: {
			// =========================================================================
			// X68000 実機 CATHY/VIPS 256色x2面モードにおける4プレーン独立スクロール合成
			// 【修正理由】
			// X68000 実機では GVRAM の4つの4bitプレーン(Plane0:bit0..3, Plane1:bit4..7,
			// Plane2:bit8..11, Plane3:bit12..15)がそれぞれ CRTC R12..R19 (grpx[0..3], grpy[0..3])
			// の独立したスクロール加算器に接続されている。
			// 256色x2面モード(grptype==2)で Plane0 と Plane1 (または Plane2 と Plane3) に
			// 異なるスクロール値が設定された場合(FZ戦記アクシス発進デモの基地ゲートシーン等:
			// Plane1に固定の128x128黒マスク窓、Plane0にスクロールする十字クロスヘア照準を配置)、
			// 各プレーンを個別のスクロール座標で読み出して8bitパレット番号へ合成する必要がある。
			// ※grpx0==grpx1 && grpy0==grpy1 かつ grpx2==grpx3 && grpy2==grpy3 の通常時は
			//   従来の高速キャッシュ(grpbuf[0]/grpbuf[2])をそのまま使用し、OP等への影響をゼロに保つ。
			// =========================================================================
			const DWORD *sp0 = NULL;
			const DWORD *sp1 = NULL;
			// X68000実機VIPS仕様: 512x512 256色x2面モード(grptype==2)ではスクロール座標は下位9bit(& 0x1ff)が有効。
			// CRTCのR12/R13(grpx[0]/grpy[0])のみ10bit(& 0x3ff)保持するため、必ず & 0x1ff で正規化して同一座標判定する。
			bool use_256_split = (render.grptype == 2) && render.grpgv &&
				(((render.grpx[0] & 0x1ff) != (render.grpx[1] & 0x1ff)) ||
				 ((render.grpy[0] & 0x1ff) != (render.grpy[1] & 0x1ff)) ||
				 ((render.grpx[2] & 0x1ff) != (render.grpx[3] & 0x1ff)) ||
				 ((render.grpy[2] & 0x1ff) != (render.grpy[3] & 0x1ff)));
			if (use_256_split) {
				auto build_256_split_line = [&](int page_base, DWORD *dst) {
					if (!(g_dbg_layer_mask & 4)) {
						for (int x = 0; x < render.mixlen; x++) dst[x] = REND_COLOR0;
						return;
					}
					DWORD x_lo = render.grpx[page_base] & 0x1ff;
					DWORD y_lo = (render.grpy[page_base] + y) & 0x1ff;
					DWORD x_hi = render.grpx[page_base + 1] & 0x1ff;
					DWORD y_hi = (render.grpy[page_base + 1] + y) & 0x1ff;
					int sh_lo = page_base * 4;
					int sh_hi = (page_base + 1) * 4;
					const WORD *row_lo = ((const WORD*)render.grpgv) + (y_lo << 9);
					const WORD *row_hi = ((const WORD*)render.grpgv) + (y_hi << 9);
					// 768x512モード時も実機同様に512ドットリングバッファを全mixlen分循環読み出しする
					for (int x = 0; x < render.mixlen; x++) {
						BYTE lo4 = (row_lo[(x_lo + x) & 0x1ff] >> sh_lo) & 0x0f;
						BYTE hi4 = (row_hi[(x_hi + x) & 0x1ff] >> sh_hi) & 0x0f;
						BYTE c = (hi4 << 4) | lo4;
						BYTE idx = g_vips_bp256_mask ? (c & 0xfe) : c;
						DWORD col = render.paldata[idx];
						if (c & 1) col |= REND_EX_PRIO;
						dst[x] = col;
					}
				};
				int b0 = (render.mixptr[0] == render.grpbuf[2]) ? 2 : 0;
				int b1 = (render.mixptr[1] == render.grpbuf[2]) ? 2 : 0;
				build_256_split_line(b0, tmp0);
				build_256_split_line(b1, tmp1);
				sp0 = tmp0;
				sp1 = tmp1;
			} else {
				sp0 = get_line(0, tmp0);
				sp1 = get_line(1, tmp1);
			}
			BOOL *df = render.drawflag + (y << 6);
			for (int x = 0; x < render.mixlen; x++) {
				DWORD raw = !is_vips_trans(sp0[x]) ? sp0[x] : sp1[x];
				DWORD c = is_vips_trans(raw) ? backdrop : (raw & 0x00ffffff);
				if (q[x] != c) { q[x] = c; df[x >> 4] = TRUE; }
			}
			apply_15khz_scanline();
			return;
		}

		case 3:
		case 5:
		case 6: {
			const DWORD *f = NULL, *s = NULL, *g = NULL;
			if (render.mixtype == 3) {
				f = get_line(0, tmp0); s = get_line(1, tmp1);
				g = (render.mixptr[0] != render.textout && render.mixptr[0] != render.bgspbuf) ? f : s;
			} else if (render.mixtype == 5) {
				MixGrp(y, buf); f = get_line(0, tmp0); s = buf; g = buf;
			} else {
				MixGrp(y, buf); f = buf; s = get_line(0, tmp0); g = buf;
			}
			BOOL *df = render.drawflag + (y << 6);
			for (int x = 0; x < render.mixlen; x++) {
				DWORD c;
				if (render.vips_mode == 1 && !is_vips_trans(g[x]) && (g[x] & REND_EX_PRIO)) {
					c = g[x];
				} else if (!is_vips_trans(f[x])) {
					c = f[x];
					if ((render.vips_mode == 2 && (f[x] & REND_EX_PRIO)) || render.vips_mode == 3) {
						DWORD bg = !is_vips_trans(s[x]) ? s[x] : 0;
						if (bg) c = ((c & 0xfefefe) >> 1) + ((bg & 0xfefefe) >> 1);
					}
				} else {
					c = !is_vips_trans(s[x]) ? s[x] : backdrop;
				}
				c &= 0x00ffffff;
				if (q[x] != c) { q[x] = c; df[x >> 4] = TRUE; }
			}
			apply_15khz_scanline();
			return;
		}

		case 4: {
			MixGrp(y, buf);
			BOOL *df = render.drawflag + (y << 6);
			for (int x = 0; x < render.mixlen; x++) {
				DWORD c = is_vips_trans(buf[x]) ? backdrop : (buf[x] & 0x00ffffff);
				if (q[x] != c) { q[x] = c; df[x >> 4] = TRUE; }
			}
			apply_15khz_scanline();
			break;
		}

		case 7:
		case 8: {
			const DWORD *sptr[3];
			sptr[0] = get_line(0, tmp0);
			sptr[1] = get_line(1, tmp1);
			if (render.mixtype == 7) sptr[2] = get_line(2, tmp2);
			else { MixGrp(y, buf); sptr[2] = buf; }
			const DWORD *f = sptr[render.mixmap[0]];
			const DWORD *s = sptr[render.mixmap[1]];
			const DWORD *t = sptr[render.mixmap[2]];
			const DWORD *g = sptr[2];
			BOOL *df = render.drawflag + (y << 6);
			for (int x = 0; x < render.mixlen; x++) {
				DWORD c;
				if (render.vips_mode == 1 && !is_vips_trans(g[x]) && (g[x] & REND_EX_PRIO)) {
					c = g[x];
				} else if (!is_vips_trans(f[x])) {
					c = f[x];
					if ((render.vips_mode == 2 && (f[x] & REND_EX_PRIO)) || render.vips_mode == 3) {
						DWORD bg = !is_vips_trans(s[x]) ? s[x] : (!is_vips_trans(t[x]) ? t[x] : 0);
						if (bg) c = ((c & 0xfefefe) >> 1) + ((bg & 0xfefefe) >> 1);
					}
				} else if (!is_vips_trans(s[x])) {
					c = s[x];
				} else if (!is_vips_trans(t[x])) {
					c = t[x];
				} else {
					c = backdrop;
				}
				c &= 0x00ffffff;
				if (q[x] != c) { q[x] = c; df[x >> 4] = TRUE; }
			}
			apply_15khz_scanline();
			return;
		}

		default:
			ASSERT(FALSE);
			break;
	}
}

//---------------------------------------------------------------------------
//
//	グラフィック合成
//
//---------------------------------------------------------------------------
void FASTCALL Render::MixGrp(int y, DWORD *buf)
{
	static DWORD tmp4[1024];
	static DWORD tmp5[1024];
	static DWORD tmp6[1024];
	static DWORD tmp7[1024];

	ASSERT(buf);
	ASSERT((y >= 0) && (y < render.mixheight));

	auto get_grp = [&](int idx, DWORD *scratch) -> const DWORD* {
		if (!(g_dbg_layer_mask & 4)) { for (int x=0;x<render.mixlen;x++) scratch[x]=REND_COLOR0; return scratch; }
		// ポーズ中の再合成時はラスタごとの保存済みグラフィック座標を使用する
		DWORD cur_x = s_dbg_replaying ? s_dbg_raster[y].mixx_val[idx] : *render.mixx[idx];
		DWORD cur_y = s_dbg_replaying ? s_dbg_raster[y].mixy_val[idx] : *render.mixy[idx];
		int off = (cur_y + y) & render.mixand[idx];
		const DWORD *base = render.mixptr[idx] + (off << render.mixshift[idx]);
		DWORD mask = render.mixand[idx];
		DWORD x0 = cur_x & mask;
		return fetch_ring_line(base, x0, mask, render.mixlen, scratch);
	};

	switch (render.mixpage) {
		case 0:
		case 1:
			ASSERT(FALSE);
			return;

		case 2: {
			// グラフィック2面合成(256色x2面): パレット0番(REND_COLOR0)またはI=0完全黒(0x000000)を透明扱い
			// ※256色モードで4プレーン独立スクロールが使われている場合は Plane0+1 / Plane2+3 を個別座標で合成する
			const DWORD *p = NULL;
			const DWORD *q = NULL;
			// X68000実機VIPS仕様: 512x512 256色x2面モード(grptype==2)ではスクロール座標の下位9bit(& 0x1ff)で同一座標判定する。
			bool split2 = (render.grptype == 2) && render.grpgv &&
				(((render.grpx[0] & 0x1ff) != (render.grpx[1] & 0x1ff)) ||
				 ((render.grpy[0] & 0x1ff) != (render.grpy[1] & 0x1ff)) ||
				 ((render.grpx[2] & 0x1ff) != (render.grpx[3] & 0x1ff)) ||
				 ((render.grpy[2] & 0x1ff) != (render.grpy[3] & 0x1ff)));
			if (split2) {
				auto build_split = [&](int page_base, DWORD *dst) {
					if (!(g_dbg_layer_mask & 4)) { for (int x=0;x<render.mixlen;x++) dst[x]=REND_COLOR0; return; }
					DWORD x_lo = render.grpx[page_base] & 0x1ff, y_lo = (render.grpy[page_base] + y) & 0x1ff;
					DWORD x_hi = render.grpx[page_base+1] & 0x1ff, y_hi = (render.grpy[page_base+1] + y) & 0x1ff;
					int sh_lo = page_base * 4, sh_hi = (page_base + 1) * 4;
					const WORD *row_lo = ((const WORD*)render.grpgv) + (y_lo << 9);
					const WORD *row_hi = ((const WORD*)render.grpgv) + (y_hi << 9);
					// 768x512モード時も実機同様に512ドットリングバッファを全mixlen分循環読み出しする
					for (int x = 0; x < render.mixlen; x++) {
						BYTE c = (((row_hi[(x_hi + x) & 0x1ff] >> sh_hi) & 0x0f) << 4) | ((row_lo[(x_lo + x) & 0x1ff] >> sh_lo) & 0x0f);
						BYTE idx = g_vips_bp256_mask ? (c & 0xfe) : c;
						DWORD col = render.paldata[idx];
						if (c & 1) col |= REND_EX_PRIO;
						dst[x] = col;
					}
				};
				build_split((render.mixptr[4] == render.grpbuf[2]) ? 2 : 0, tmp4);
				build_split((render.mixptr[5] == render.grpbuf[2]) ? 2 : 0, tmp5);
				p = tmp4; q = tmp5;
			} else {
				p = get_grp(4, tmp4);
				q = get_grp(5, tmp5);
			}
			// 【修正理由】X68000実機VIPS仕様通り、256色x2面合成ではパレット0番(REND_COLOR0)のみを透明とし、
			// パレット1番以降の黒(0x000000)は不透明の黒(輪郭線・影)として描画し背面レイヤの透過を防ぐ
			for (int x = 0; x < render.mixlen; x++) {
				bool tr = ((p[x] & REND_COLOR0) != 0);
				buf[x] = tr ? q[x] : p[x];
			}
			break;
		}

		case 3: {
			// グラフィック3面合成: パレット0番(REND_COLOR0)またはI=0完全黒(0x000000)を透明扱い
			const DWORD *p = get_grp(4, tmp4);
			const DWORD *q = get_grp(5, tmp5);
			const DWORD *r = get_grp(6, tmp6);
			for (int x = 0; x < render.mixlen; x++) {
				bool tp = ((p[x] & REND_COLOR0) != 0) || ((p[x] & 0x00ffffff) == 0);
				bool tq = ((q[x] & REND_COLOR0) != 0) || ((q[x] & 0x00ffffff) == 0);
				buf[x] = !tp ? p[x] : (!tq ? q[x] : r[x]);
			}
			break;
		}

		case 4: {
			// グラフィック4面合成 (16色x4面モード): パレット0番(REND_COLOR0)またはI=0完全黒(0x000000)を透明扱い
			const DWORD *p = get_grp(4, tmp4);
			const DWORD *q = get_grp(5, tmp5);
			const DWORD *r = get_grp(6, tmp6);
			const DWORD *s = get_grp(7, tmp7);
			for (int x = 0; x < render.mixlen; x++) {
				bool tp = ((p[x] & REND_COLOR0) != 0) || ((p[x] & 0x00ffffff) == 0);
				bool tq = ((q[x] & REND_COLOR0) != 0) || ((q[x] & 0x00ffffff) == 0);
				bool tr = ((r[x] & REND_COLOR0) != 0) || ((r[x] & 0x00ffffff) == 0);
				buf[x] = !tp ? p[x] : (!tq ? q[x] : (!tr ? r[x] : s[x]));
			}
			return;
		}

		default:
			ASSERT(FALSE);
			break;
	}
}

//---------------------------------------------------------------------------
//
//	合成バッファ取得
//
//---------------------------------------------------------------------------
const DWORD* FASTCALL Render::GetMixBuf() const
{
	ASSERT(this);

	// NULLの場合もあり
	return render.mixbuf;
}

//---------------------------------------------------------------------------
//
//	レンダリング
//
//---------------------------------------------------------------------------
void FASTCALL Render::Process()
{
	int i;

	// 行きすぎている場合は不要
	if (render.first >= render.last) {
		return;
	}

	// VC
	if (render.vc) {
#if defined(REND_LOG)
		LOG0(Log::Normal, "ビデオ処理");
#endif	// RENDER_LOG
		Video();
	}

	// コントラスト
	if (render.contrast) {
#if defined(REND_LOG)
		LOG0(Log::Normal, "コントラスト処理");
#endif	// RENDER_LOG
		Contrast();
	}

	// パレット
	if (render.palette) {
#if defined(REND_LOG)
		LOG0(Log::Normal, "パレット処理");
#endif	// RENDER_LOG
		Palette();
	}

	// first==0は、スプライトの表示ON/OFFを検査
	if (render.first == 0) {
		if (sprite->IsDisplay()) {
			if (!render.bgspdisp) {
				// スプライトCPU→Video
				for (i=0; i<512; i++) {
					render.bgspmod[i] = TRUE;
				}
				render.bgspdisp = TRUE;
			}
		}
		else {
			if (render.bgspdisp) {
				// スプライトVideo→CPU
				for (i=0; i<512; i++) {
					render.bgspmod[i] = TRUE;
				}
				render.bgspdisp = FALSE;
			}
		}
	}

	// 垂直x2の場合
	if ((render.v_mul == 2) && !render.lowres) {
		// I/O側で拡大するため、縦方向は半分しか作らない
		for (i=render.first; i<render.last; i++) {
			if ((i & 1) == 0) {
				Text(i >> 1);
				Grp(0, i >> 1);
				Grp(1, i >> 1);
				Grp(2, i >> 1);
				Grp(3, i >> 1);
				BGSprite(i >> 1);
				Mix(i >> 1);
			}
		}
		// 更新
		render.first = render.last;
		return;
	}

	// インタレースの場合
	if ((render.v_mul == 0) && render.lowres) {
		// 偶数・奇数を同時に作る(実機とは異なる)
		for (i=render.first; i<render.last; i++) {
			// テキスト・グラフィック
			Text((i << 1) + 0);
			Text((i << 1) + 1);
			Grp(0, (i << 1) + 0);
			Grp(0, (i << 1) + 1);
			Grp(1, (i << 1) + 0);
			Grp(1, (i << 1) + 1);
			Grp(2, (i << 1) + 0);
			Grp(2, (i << 1) + 1);
			Grp(3, (i << 1) + 0);
			Grp(3, (i << 1) + 1);
			BGSprite((i << 1) + 0);
			BGSprite((i << 1) + 1);
			Mix((i << 1) + 0);
			Mix((i << 1) + 1);
		}
		// 更新
		render.first = render.last;
		return;
	}

	// 通常ループ
	for (i=render.first; i<render.last; i++) {
		Text(i);
		Grp(0, i);
		Grp(1, i);
		Grp(2, i);
		Grp(3, i);
		BGSprite(i);
		Mix(i);
	}
	// 更新
	render.first = render.last;
}




