//---------------------------------------------------------------------------
//
//	X68000 EMULATOR "XM6"
//
//	Copyright (C) 2001,2002 ＰＩ．(ytanaka@ipc-tokai.or.jp)
//	[ レンダラ(インライン) ]
//
//---------------------------------------------------------------------------

#if !defined(renderin_h)
#define renderin_h

#include "render.h"

//---------------------------------------------------------------------------
//
//	パレット設定
//
//---------------------------------------------------------------------------
inline void FASTCALL Render::SetPalette(int index)
{
	// VCの時点で比較チェックを行う
	render.palmod[index] = TRUE;
	render.palette = TRUE;
}

//---------------------------------------------------------------------------
//
//	テキストVRAM変更
//
//---------------------------------------------------------------------------
inline void FASTCALL Render::TextMem(DWORD addr)
{
	// テキストVRAMの時点で比較チェックを行う
	addr &= 0x1ffff;
	addr >>= 2;
	render.textflag[addr] = TRUE;
	addr >>= 5;
	render.textmod[addr] = TRUE;
}

//---------------------------------------------------------------------------
//
//	グラフィックVRAM変更
//
//---------------------------------------------------------------------------
inline void FASTCALL Render::GrpMem(DWORD addr, DWORD block)
{
	// グラフィックVRAMの時点で比較チェックを行う
	ASSERT(addr <= 0x7ffff);
	ASSERT(block <= 3);

	// 16dotフラグ(16dot単位、(512/16)ｘ512ｘ4 = 0x10000)
	DWORD faddr = addr >> 5;
	DWORD laddr = faddr >> 5;
	render.grpflag[faddr | (block << 14)] = TRUE;
	render.grpmod[laddr | (block << 9)] = TRUE;

	// 16色アクセスモード(R20=0x10等)のPage1/Page3書き込みを256色表示モード(block0/block2)へも同期する
	// (FZ戦記アクシス発進デモ等で16色モードアクセス＋256色表示を併用する際のキャッシュ更新漏れを防止)
	if (block == 1) {
		render.grpflag[faddr] = TRUE;
		render.grpmod[laddr] = TRUE;
	} else if (block == 3) {
		render.grpflag[faddr | (2 << 14)] = TRUE;
		render.grpmod[laddr | (2 << 9)] = TRUE;
	}
}

//---------------------------------------------------------------------------
//
//	グラフィックVRAM変更(全て)
//
//---------------------------------------------------------------------------
inline void FASTCALL Render::GrpAll(DWORD line, DWORD block)
{
	ASSERT(line <= 0x1ff);
	ASSERT(block <= 3);

	render.grppal[(block << 9) | line] = TRUE;
	if (block == 1) {
		render.grppal[line] = TRUE;
	} else if (block == 3) {
		render.grppal[(2 << 9) | line] = TRUE;
	}
}

#endif	// renderin_h
