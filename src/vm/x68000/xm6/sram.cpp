//---------------------------------------------------------------------------
//
//	X68000 EMULATOR "XM6"
//
//	Copyright (C) 2001-2006 ＰＩ．(ytanaka@ipc-tokai.or.jp)
//	[ スタティックRAM ]
//
//---------------------------------------------------------------------------

#include "os.h"
#include "xm6.h"
#include "vm.h"
#include "log.h"
#include "filepath.h"
#include "fileio.h"
#include "cpu.h"
#include "schedule.h"
#include "memory.h"
#include "config.h"
#include "sram.h"

//===========================================================================
//
//	スタティックRAM
//
//===========================================================================
//#define SRAM_LOG

//---------------------------------------------------------------------------
//
//	コンストラクタ
//
//---------------------------------------------------------------------------
SRAM::SRAM(VM *p) : MemDevice(p)
{
	// デバイスIDを初期化
	dev.id = MAKEID('S', 'R', 'A', 'M');
	dev.desc = "Static RAM";

	// 開始アドレス、終了アドレス
	memdev.first = 0xed0000;
	memdev.last = 0xedffff;

	// その他初期化
	sram_size = 16;
	write_en = FALSE;
	mem_sync = TRUE;
	changed = FALSE;
}

//---------------------------------------------------------------------------
//
//	初期化
//
//---------------------------------------------------------------------------
BOOL FASTCALL SRAM::Init()
{
	Fileio fio;
	int i;
	BYTE data;

	ASSERT(this);

	// 基本クラス
	if (!MemDevice::Init()) {
		return FALSE;
	}

	// 初期化
	memset(sram, 0xff, sizeof(sram));

	// パス作成、読み込み
	sram_path.SysFile(Filepath::SRAM);
	// 64KB SRAM.DAT または標準16KB SRAM.DAT のいずれかを読み込む (16KB時に64KB要求で失敗扱いになるのを防ぐ)
	if (!fio.Load(sram_path, sram, sizeof(sram)) && !fio.Load(sram_path, sram, 16 << 10)) {
		// SRAM未作成・クリア時はX68000標準のメモリスイッチ初期値とSRAMディスク設定を用意する
		memset(sram, 0x00, sizeof(sram));
		sram[0x04] = 0x48;
		sram[0x05] = 0x36;
		sram[0x06] = 0x38;
		sram[0x07] = 0x30;
		sram[0x09] = 0x40;
		sram[0x2c] = 0x01;
	}

	// エンディアン反転
	for (i=0; i<sizeof(sram); i+=2) {
		data = sram[i];
		sram[i] = sram[i + 1];
		sram[i + 1] = data;
	}

	// 変更なし
	ASSERT(!changed);

	// RAMディスクモード($ED002D==1)で未フォーマットなら標準FAT12を自動初期化
	FormatSramDiskIfNeeded();

	return TRUE;
}

//---------------------------------------------------------------------------
//
//	クリーンアップ
//
//---------------------------------------------------------------------------
void FASTCALL SRAM::Cleanup()
{
	Fileio fio;
	int i;
	BYTE data;

	ASSERT(this);

	// 変更あればsram.datへ即時書き出し
	if (changed) {
		SaveFile();
	}

	// 基本クラスへ
	MemDevice::Cleanup();
}

//---------------------------------------------------------------------------
//
//	リセット
//
//---------------------------------------------------------------------------
void FASTCALL SRAM::Reset()
{
	ASSERT(this);
	ASSERT_DIAG();

	LOG0(Log::Normal, "リセット");

	// 書き込み禁止に初期化
	write_en = FALSE;
}

//---------------------------------------------------------------------------
//
//	セーブ
//
//---------------------------------------------------------------------------
BOOL FASTCALL SRAM::Save(Fileio *fio, int /*ver*/)
{
	ASSERT(this);
	ASSERT(fio);
	ASSERT_DIAG();

	LOG0(Log::Normal, "ロード");

	// SRAMサイズ
	if (!fio->Write(&sram_size, sizeof(sram_size))) {
		return FALSE;
	}

	// SRAM本体(64KBまとめて)
	if (!fio->Write(&sram, sizeof(sram))) {
		return FALSE;
	}

	// 書き込み許可フラグ
	if (!fio->Write(&write_en, sizeof(write_en))) {
		return FALSE;
	}

	// 同期フラグ
	if (!fio->Write(&mem_sync, sizeof(mem_sync))) {
		return FALSE;
	}

	return TRUE;
}

//---------------------------------------------------------------------------
//
//	ロード
//
//---------------------------------------------------------------------------
BOOL FASTCALL SRAM::Load(Fileio *fio, int /*ver*/)
{
	BYTE *buf;

	ASSERT(this);
	ASSERT(fio);
	ASSERT_DIAG();

	LOG0(Log::Normal, "ロード");

	// バッファ確保
	try {
		buf = new BYTE[sizeof(sram)];
	}
	catch (...) {
		buf = NULL;
	}
	if (!buf) {
		return FALSE;
	}

	// SRAMサイズ
	if (!fio->Read(&sram_size, sizeof(sram_size))) {
		delete[] buf;
		return FALSE;
	}

	// SRAM本体(64KBまとめて)
	if (!fio->Read(buf, sizeof(sram))) {
		delete[] buf;
		return FALSE;
	}

	// 比較と転送
	if (memcmp(sram, buf, sizeof(sram)) != 0) {
		memcpy(sram, buf, sizeof(sram));
		changed = TRUE;
	}

	// 先にバッファ解放
	delete[] buf;
	buf = NULL;

	// 書き込み許可フラグ
	if (!fio->Read(&write_en, sizeof(write_en))) {
		return FALSE;
	}

	// 同期フラグ
	if (!fio->Read(&mem_sync, sizeof(mem_sync))) {
		return FALSE;
	}

	return TRUE;
}

//---------------------------------------------------------------------------
//
//	設定適用
//
//---------------------------------------------------------------------------
void FASTCALL SRAM::ApplyCfg(const Config *config)
{
	ASSERT(this);
	ASSERT(config);
	ASSERT_DIAG();

	LOG0(Log::Normal, "設定適用");

	// SRAMサイズ
	if (config->sram_64k) {
		sram_size = 64;
#if defined(SRAM_LOG)
		LOG0(Log::Detail, "メモリサイズ 64KB");
#endif	// SRAM_LOG
	}
	else {
		sram_size = 16;
	}

	// メモリスイッチ書き込み
	mem_sync = config->ram_sramsync;
}

#if !defined(NDEBUG)
//---------------------------------------------------------------------------
//
//	診断
//
//---------------------------------------------------------------------------
void FASTCALL SRAM::AssertDiag() const
{
	// 基本クラス
	MemDevice::AssertDiag();

	ASSERT(this);
	ASSERT(GetID() == MAKEID('S', 'R', 'A', 'M'));
	ASSERT(memdev.first == 0xed0000);
	ASSERT(memdev.last == 0xedffff);
	ASSERT((sram_size == 16) || (sram_size == 32) || (sram_size == 48) || (sram_size == 64));
	ASSERT((write_en == TRUE) || (write_en == FALSE));
	ASSERT((mem_sync == TRUE) || (mem_sync == FALSE));
	ASSERT((changed == TRUE) || (changed == FALSE));
}
#endif	// NDEBUG

//---------------------------------------------------------------------------
//
//	バイト読み込み
//
//---------------------------------------------------------------------------
DWORD FASTCALL SRAM::ReadByte(DWORD addr)
{
	DWORD size;

	ASSERT(this);
	ASSERT((addr >= memdev.first) && (addr <= memdev.last));
	ASSERT_DIAG();

	// オフセット算出
	addr -= memdev.first;
	size = (DWORD)(sram_size << 10);

	// 未実装チェック
	if (size <= addr) {
		// バスエラー
		cpu->BusErr(memdev.first + addr, TRUE);
		return 0xff;
	}

	// ウェイト
	scheduler->Wait(1);

	// 読み込み(エンディアンを反転させる)
	return (DWORD)sram[addr ^ 1];
}

//---------------------------------------------------------------------------
//
//	ワード読み込み
//
//---------------------------------------------------------------------------
DWORD FASTCALL SRAM::ReadWord(DWORD addr)
{
	DWORD size;

	ASSERT(this);
	ASSERT((addr >= memdev.first) && (addr <= memdev.last));
	ASSERT((addr & 1) == 0);
	ASSERT_DIAG();

	// オフセット算出
	addr -= memdev.first;
	size = (DWORD)(sram_size << 10);

	// 未実装チェック
	if (size <= addr) {
		// バスエラー
		cpu->BusErr(memdev.first + addr, TRUE);
		return 0xff;
	}

	// ウェイト
	scheduler->Wait(1);

	// 読み込み(エンディアンに注意)
	return (DWORD)(*(WORD *)&sram[addr]);
}

//---------------------------------------------------------------------------
//
//	バイト書き込み
//
//---------------------------------------------------------------------------
void FASTCALL SRAM::WriteByte(DWORD addr, DWORD data)
{
	DWORD size;

	ASSERT(this);
	ASSERT((addr >= memdev.first) && (addr <= memdev.last));
	ASSERT(data < 0x100);
	ASSERT_DIAG();

	// オフセット算出
	addr -= memdev.first;
	size = (DWORD)(sram_size << 10);

	// 未実装チェック
	if (size <= addr) {
		// バスエラー
		cpu->BusErr(memdev.first + addr, FALSE);
		return;
	}

	// 書き込み可能チェック
	if (!write_en) {
		LOG1(Log::Warning, "書き込み禁止 $%06X", memdev.first + addr);
		return;
	}

	// ウェイト
	scheduler->Wait(1);

	// メモリスイッチ自動更新が有効な場合、IPL ROM($FE0000以降)によるSRAM初期化時に
	// メインRAMサイズ($ED0008-$ED000B)が設定値から1MB($00100000)へ上書きされるのを防ぐ
	if (mem_sync && (addr >= 0x08) && (addr <= 0x0b) && (cpu->GetPC() >= 0xfe0000)) {
		return;
	}

	// 書き込み(エンディアンを反転させる)
	if (addr < 0x100) {
		LOG2(Log::Detail, "メモリスイッチ変更 $%06X <- $%02X", memdev.first + addr, data);
	}
	if (sram[addr ^ 1] != (BYTE)data) {
		if (addr == 0x2d && sram[addr ^ 1] == 0x01 && (BYTE)data == 0x00) {
			FILE* fp = fopen("/tmp/sram_hook.txt", "a");
			if (fp) {
				DWORD pc = cpu->GetPC();
				fprintf(fp, "HOOK $ED002D 01->00 at PC=$%06X\n", pc);
				MemDevice* m = (MemDevice*)vm->SearchDevice(MAKEID('M', 'E', 'M', ' '));
				DWORD st = (pc >= 0x80) ? (pc - 0x80) : 0;
				for (DWORD a = st; a < pc + 0x40; a += 2) {
					if ((a & 0xf) == 0) fprintf(fp, "\n%06X:", a);
					DWORD w = m ? m->ReadOnly(a) : 0;
					fprintf(fp, " %04X", (unsigned int)(w & 0xffff));
				}
				fprintf(fp, "\n\n");
				fclose(fp);
			}
		}
		sram[addr ^ 1] = (BYTE)data;
		changed = TRUE;
	}
}

//---------------------------------------------------------------------------
//
//	ワード書き込み
//
//---------------------------------------------------------------------------
void FASTCALL SRAM::WriteWord(DWORD addr, DWORD data)
{
	DWORD size;

	ASSERT(this);
	ASSERT((addr >= memdev.first) && (addr <= memdev.last));
	ASSERT((addr & 1) == 0);
	ASSERT(data < 0x10000);
	ASSERT_DIAG();

	// オフセット算出
	addr -= memdev.first;
	size = (DWORD)(sram_size << 10);

	// 未実装チェック
	if (size <= addr) {
		// バスエラー
		cpu->BusErr(memdev.first + addr, FALSE);
		return;
	}

	// 書き込み可能チェック
	if (!write_en) {
		LOG1(Log::Warning, "書き込み禁止 $%06X", memdev.first + addr);
		return;
	}

	// ウェイト
	scheduler->Wait(1);

	// IPL ROM($FE0000以降)のワード書き込みによるRAMサイズ($ED0008-$ED000B)上書きも抑制
	if (mem_sync && (addr >= 0x08) && (addr <= 0x0a) && (cpu->GetPC() >= 0xfe0000)) {
		return;
	}

	// 書き込み(エンディアンに注意)
	if (addr < 0x100) {
		LOG2(Log::Detail, "メモリスイッチ変更 $%06X <- $%04X", memdev.first + addr, data);
	}
	if (*(WORD *)&sram[addr] != (WORD)data) {
		*(WORD *)&sram[addr] = (WORD)data;
		changed = TRUE;
	}
}

//---------------------------------------------------------------------------
//
//	読み込みのみ
//
//---------------------------------------------------------------------------
DWORD FASTCALL SRAM::ReadOnly(DWORD addr) const
{
	DWORD size;

	ASSERT(this);
	ASSERT((addr >= memdev.first) && (addr <= memdev.last));
	ASSERT_DIAG();

	// オフセット算出
	addr -= memdev.first;
	size = (DWORD)(sram_size << 10);

	// 未実装チェック
	if (size <= addr) {
		return 0xff;
	}

	// 読み込み(エンディアンを反転させる)
	return (DWORD)sram[addr ^ 1];
}

//---------------------------------------------------------------------------
//
//	SRAMアドレス取得
//
//---------------------------------------------------------------------------
const BYTE* FASTCALL SRAM::GetSRAM() const
{
	ASSERT(this);
	ASSERT_DIAG();

	return sram;
}

//---------------------------------------------------------------------------
//
//	SRAMサイズ取得
//
//---------------------------------------------------------------------------
int FASTCALL SRAM::GetSize() const
{
	ASSERT(this);
	ASSERT_DIAG();

	return sram_size;
}

//---------------------------------------------------------------------------
//
//	書き込み許可
//
//---------------------------------------------------------------------------
void FASTCALL SRAM::WriteEnable(BOOL enable)
{
	ASSERT(this);
	ASSERT_DIAG();

	BOOL prev_en = write_en;
	write_en = enable;

	if (write_en) {
		LOG0(Log::Detail, "SRAM書き込み許可");
	}
	else {
		LOG0(Log::Detail, "SRAM書き込み禁止");
		// SWITCH.X等が書き込み禁止へ戻した瞬間に未フォーマットRAMディスク初期化＋sram.dat即時保存
		if (prev_en && changed) {
			FormatSramDiskIfNeeded();
			SaveFile();
		}
	}
}

// SRAMファイル即時保存 (一時バッファでエンディアン反転しsram.datへ書き出す)
void FASTCALL SRAM::SaveFile()
{
	Fileio fio;
	BYTE buf[sizeof(sram)];
	if (!sram_path.GetPath()[0]) sram_path.SysFile(Filepath::SRAM);
	for (size_t i = 0; i < sizeof(sram); i += 2) {
		buf[i] = sram[i + 1];
		buf[i + 1] = sram[i];
	}
	if (fio.Save(sram_path, buf, sram_size << 10)) changed = FALSE;
}

//---------------------------------------------------------------------------
//
//	SRAMディスク未フォーマット時の自動FAT12初期化
//	【設計意図】SWITCH.XやメニューでRAMディスク($ED002D=1)を有効にした直後に
//	format.xを手動実行しなくても、全ソフト(アルゴスの戦士等)が即座にRAMDISKを
//	認識できるよう、未フォーマット($ED0100が0x00/0xFF)時のみX68000標準FAT12を構築する。
//	(すでに有効なSRAMディスクデータが存在する場合は一切上書きしない)
//
//---------------------------------------------------------------------------
void FASTCALL SRAM::FormatSramDiskIfNeeded()
{
	ASSERT(this);
	ASSERT_DIAG();

	// $ED002D (オフセット0x2d ^ 1 = 0x2c) が 0x01 (RAMディスク) の場合のみ対象
	if (sram[0x2d ^ 1] != 0x01) {
		return;
	}
	// $ED0100 (オフセット0x100 ^ 1 = 0x101) が 0x60 (BRA命令) なら既にフォーマット済み
	BYTE sig = sram[0x100 ^ 1];
	if (sig != 0x00 && sig != 0xff) {
		return;
	}

	// $ED0100〜$ED3FFF (16KB SRAMディスク領域) をゼロ初期化
	memset(&sram[0x100], 0x00, 0x3f00);

	// X68000標準 16KB SRAMディスク セクタ0 (BPB / 63セクタ x 256バイト)
	auto set_b = [&](DWORD off, BYTE v) { sram[off ^ 1] = v; };
	set_b(0x100, 0x60); set_b(0x101, 0x1e); set_b(0x102, 0x00); // BRA.S $ED0120
	const char* oem = "X68000  ";
	for (int i = 0; i < 8; i++) set_b(0x103 + i, (BYTE)oem[i]);
	set_b(0x112, 0x01); set_b(0x113, 0x00); // 1セクタあたり256バイト (BE)
	set_b(0x114, 0x02);                     // 1クラスタあたり2セクタ
	set_b(0x115, 0x01);                     // FAT領域個数 = 1
	set_b(0x116, 0x00); set_b(0x117, 0x01); // 予約セクタ数 = 1 (BE)
	set_b(0x118, 0x00); set_b(0x119, 0x20); // ルートディレクトリエントリ数 = 32 (BE)
	set_b(0x11a, 0x00); set_b(0x11b, 0x3f); // 総セクタ数 = 63 (BE)
	set_b(0x11c, 0xf9);                     // メディアID = 0xF9 (SRAMディスク)
	set_b(0x11d, 0x01);                     // FATあたりセクタ数 = 1
	set_b(0x120, 0x4e); set_b(0x121, 0x75); // RTS (非ブート時安全リターン)

	// セクタ1 ($ED0200): FAT12先頭2バイト (メディアID 0xF9 + 終端 0xFF)
	set_b(0x200, 0xf9);
	set_b(0x201, 0xff);

	changed = TRUE;
	SaveFile();
}

//---------------------------------------------------------------------------
//
//	メモリスイッチ設定
//
//---------------------------------------------------------------------------
void FASTCALL SRAM::SetMemSw(DWORD offset, DWORD data)
{
	ASSERT(this);
	ASSERT(offset < 0x100);
	ASSERT(data < 0x100);
	ASSERT_DIAG();

	LOG2(Log::Detail, "メモリスイッチ設定 $%06X <- $%02X", memdev.first + offset, data);
	if (sram[offset ^ 1] != (BYTE)data) {
		sram[offset ^ 1] = (BYTE)data;
		changed = TRUE;
	}
}

//---------------------------------------------------------------------------
//
//	メモリスイッチ取得
//
//---------------------------------------------------------------------------
DWORD FASTCALL SRAM::GetMemSw(DWORD offset) const
{
	ASSERT(this);
	ASSERT(offset < 0x100);
	ASSERT_DIAG();

	return (DWORD)sram[offset ^ 1];
}

//---------------------------------------------------------------------------
//
//	起動カウンタ更新
//
//---------------------------------------------------------------------------
void FASTCALL SRAM::UpdateBoot()
{
	WORD *ptr;

	ASSERT(this);
	ASSERT_DIAG();

	// 常に変更あり
	changed = TRUE;

	// ポインタ設定($ED0044)
	ptr = (WORD *)&sram[0x0044];

	// インクリメント(Low)
	if (ptr[1] != 0xffff) {
		ptr[1] = (WORD)(ptr[1] + 1);
		return;
	}

	// インクリメント(High)
	ptr[1] = 0x0000;
	ptr[0] = WORD(ptr[0] + 1);
}
