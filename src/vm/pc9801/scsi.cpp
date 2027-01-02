/*
	NEC PC-9801VX / PC-9801RA / PC-98XL / PC-98RL Emulator
	[ PC-9801-55 互換 SCSI インターフェース (WD33C93A チップ完全エミュレーション) ]

	【実機ハードウェア仕様と実装根拠】
	1. どんな純正/互換 SCSI.ROM でも動作させるため、BIOS 内部へのハードコードパッチや
	   INT 1Bh の横取りは一切行わず、WD33C93A チップおよび PC-9801-55 ボードの
	   I/O ハードウェア仕様そのものを実装する。
	2. SCSI_DEV はイベントタイマー (register_event) を用いて 20μs 遅延で Selection 応答 (BSY=1)、
	   1μs〜10μs 遅延で Command / Data / Status / Message フェーズへ遷移し、各バイト準備完了時に
	   SIG_SCSI_REQ をアサートする。本クラスは SIG_SCSI_REQ / SIG_SCSI_BSY および
	   タイムアウトタイマーを用いてターゲットのフェーズ遷移と完全に同期する。
*/

#include "scsi.h"
#include "membus.h"
#include "../i8237.h"
#include "../i8259.h"
#include "../scsi_host.h"

#define EVENT_SEL_TIMEOUT	1
#define EVENT_SEL_RELEASE	2

// PC-9801-55 ボード固有レジスタ番号 (0x0CC0 指定値: 0x30〜0x7F)
#define BD_BANK_CTRL		0x30	// bit7..6: DC000h-DCFFFh に割り当てる 4KB 拡張 ROM バンク番号 (0〜3)
#define BD_SCTL			0x31	// ボード制御/リセット (bit7=1 でソフトウェアリセット)
#define BD_MODE_CTRL		0x32	// ボード動作モード制御レジスタ
#define BD_IRQ_STAT		0x33	// bit5..3: IRQ チャンネル番号 (0x18 = INT3 / IRQ9), bit2..0: 検索対象ID数 (7)

// WD33C93A コントローラ内蔵レジスタ番号 (0x00〜0x19)
#define WD_OWN_ID		0x00	// ホスト側 SCSI ID (PC-9801 標準は ID=7)
#define WD_CONTROL		0x01	// 制御レジスタ (bit7=1 で DMA 転送有効, 0 で PIO 転送)
#define WD_TIMEOUT		0x02	// セレクションタイムアウト時間設定
#define WD_CDB_1		0x03	// SCSI コマンド記述子ブロック (CDB) 先頭バイト (0x03〜0x0E の最大12バイト)
#define WD_TARGET_LUN		0x0f	// ターゲット LUN (下位3bit) / 完了時の Status フェーズ受信値保持
#define WD_CMD_PHASE		0x10	// コマンド実行フェーズ番号 (0x60 = Status/Message 完了状態)
#define WD_SYNC_XFER		0x11	// 同期転送パラメータ設定
#define WD_COUNT_HI		0x12	// 転送バイト数カウンタ (24bit) 上位バイト [bit23..16]
#define WD_COUNT_MD		0x13	// 転送バイト数カウンタ (24bit) 中位バイト [bit15..8]
#define WD_COUNT_LO		0x14	// 転送バイト数カウンタ (24bit) 下位バイト [bit7..0]
#define WD_DEST_ID		0x15	// ターゲット機器の SCSI ID (bit2..0 = 0〜6)
#define WD_SRC_ID		0x16	// ソース SCSI ID
#define WD_SCSI_STATUS		0x17	// SCSI 完了ステータス (0x16=一括完了, 0x1A=Cmd, 0x1B=Status, 0x1F=MsgIn, 0x85=Disc, 0x42=Timeout)
#define WD_COMMAND		0x18	// コマンド発行レジスタ (書き込みと同時にコマンド実行開始)
#define WD_DATA			0x19	// PIO / DMA データ転送窓 (1バイト読み書きごとに転送カウンタ減算)

// WD33C93A Auxiliary Status レジスタ (IN 0x0CC0) の各ビット定義
#define AUX_INT			0x80	// bit7: 割り込み発生中 (WD_SCSI_STATUS 読み出しでクリアされる)
#define AUX_BSY			0x20	// bit5: コマンド実行中 (SCSI.ROM の PIO ループは BSY|DBR == 0x21 を待つ)
#define AUX_CIP			0x10	// bit4: コマンド処理中
#define AUX_DBR			0x01	// bit0: Data Buffer Ready (データ転送準備完了)

// WD33C93A 実行ステート管理
enum {
	WD_STATE_IDLE = 0,          // 待機中
	WD_STATE_SEL_ASSERTED,      // SEL 信号アサート中 (ターゲットの BSY=1 応答またはタイムアウト待ち)
	WD_STATE_WAIT_SELECT,       // Select Only (0x06..0x09) 完了後の Command フェーズ REQ 待ち
	WD_STATE_XFER_PHASE,        // Transfer Info (0x18) による 1 フェーズ転送実行中
	WD_STATE_WAIT_NEXT_PHASE,   // Transfer Info 完了後の次フェーズ REQ 待ち (0x10|phase を返す)
	WD_STATE_SAT_CMD,           // Select & Transfer (0x20/0x21) の CDB 送信中
	WD_STATE_SAT_DATA,          // Select & Transfer (0x20/0x21) のデータ転送中
	WD_STATE_SAT_FINISH         // Select & Transfer (0x20/0x21) の Status / Message In 自動完了待ち
};

static uint8_t s_wd_state = WD_STATE_IDLE;
static bool s_prev_req = false;
static bool s_drq_armed = false;
static uint8_t s_last_dma_rd = 0xff;
static uint8_t s_pending_sel_cmd = 0;
static uint8_t s_xfer_phase = 0;
static uint8_t s_sat_cdb[12];
static int s_sat_cdb_len = 0;
static int s_sat_cdb_idx = 0;

static uint8_t get_wd33c93_bus_phase(SCSI_HOST *host)
{
	// BSY または REQ のいずれかがアサートされていればバスアクティブとみなしてフェーズを判定する
	if(host == NULL || (!host->read_signal(SIG_SCSI_BSY) && !host->read_signal(SIG_SCSI_REQ))) {
		return 0x00; // Bus Free
	}
	bool msg = (host->read_signal(SIG_SCSI_MSG) != 0);
	bool cd  = (host->read_signal(SIG_SCSI_CD)  != 0);
	bool io  = (host->read_signal(SIG_SCSI_IO)  != 0);
	if(!msg && !cd && !io) return 0x08;
	if(!msg && !cd &&  io) return 0x09;
	if(!msg &&  cd && !io) return 0x0a;
	if(!msg &&  cd &&  io) return 0x0b;
	if( msg &&  cd && !io) return 0x0e;
	if( msg &&  cd &&  io) return 0x0f;
	return 0x00;
}

void SCSI::bus_write_byte(uint8_t val)
{
	if(d_host == NULL) return;
	d_host->write_dma_io8(0, val);
#ifndef SCSI_HOST_AUTO_ACK
	d_host->write_signal(SIG_SCSI_ACK, 1, 1);
#endif
	d_host->write_signal(SIG_SCSI_ACK, 0, 1);
}

uint8_t SCSI::bus_read_byte()
{
	if(d_host == NULL) return 0xff;
	uint8_t val = (uint8_t)d_host->read_dma_io8(0);
#ifndef SCSI_HOST_AUTO_ACK
	d_host->write_signal(SIG_SCSI_ACK, 1, 1);
#endif
	d_host->write_signal(SIG_SCSI_ACK, 0, 1);
	return val;
}

void SCSI::reset()
{
	if(event_timeout != -1) {
		cancel_event(this, event_timeout);
		event_timeout = -1;
	}
	reg_ptr = 0;
	memset(regs, 0, sizeof(regs));
	regs[WD_OWN_ID] = 0x07;
	// 【ハードウェア仕様】リセット時の初期 ROM バンクは 1 (bit7..6 = 01b = 0x40 -> 0xDD000-0xDDFFF に 0x1000-0x1FFF を割り当て)
	regs[BD_BANK_CTRL] = 0x00;
	regs[BD_IRQ_STAT] = 0x1f;
	// PC-9801-55 ボード DIP スイッチ 2 レジスタ (0x37):
	// bit3 (0x08) = 1: DMA 転送モード有効 (SCSI.ROM 0x0D06 で test al,0x8 を確認)
	// bit4 (0x10) = 1: SCSI HDD 自動ブート有効 (SCSI.ROM 0x1C21 で test al,0x10 を確認)
	regs[0x37] = 0x18;
	aux_status = 0x00;
	board_ctrl = 0x00;
	irq_status = false;
	drq_status = false;
	s_wd_state = WD_STATE_IDLE;
	s_prev_req = false;
	s_drq_armed = false;
	s_pending_sel_cmd = 0;
	s_sat_cdb_len = 0;
	s_sat_cdb_idx = 0;
	if(d_mem != NULL) {
		d_mem->set_scsi_bios_bank(0);
	}
}

uint8_t SCSI::normalize_wd_reg(uint8_t ptr)
{
	if(ptr <= 0x19) return ptr;
	return 0xff;
}

void SCSI::update_irq(bool active)
{
	// PC-9801-55 実機ハードウェア仕様:
	// - regs[0x36] bit4 (0x10): ボード割り込みイネーブルマスク
	// - regs[0x37] bit4 (0x10): ボード割り込み発生ステータス (IRQ9 ハンドラが 0x36 & 0x37 & 0x10 を確認する)
	irq_status = active;
	if(active) {
		aux_status |= AUX_INT;
		regs[BD_IRQ_STAT] |= 0x80;
		regs[0x37] |= 0x10;
	} else {
		aux_status &= ~AUX_INT;
		regs[BD_IRQ_STAT] &= ~0x80;
		regs[0x37] &= ~0x10;
	}
	if(d_pic != NULL) {
		d_pic->write_signal(SIG_I8259_CHIP1 | SIG_I8259_IR1, active ? 1 : 0, 1);
	}
}

void SCSI::update_drq(bool active)
{
	if(active) s_drq_armed = true;
	drq_status = active;
	if(d_dma != NULL) {
		d_dma->write_signal(SIG_I8237_CH0, active ? 1 : 0, 1);
	}
}

void SCSI::finish_scsi_transfer()
{
	aux_status &= ~(AUX_BSY | AUX_CIP | AUX_DBR);
	regs[BD_IRQ_STAT] &= ~0x01;
	update_drq(false);

	if(s_wd_state == WD_STATE_XFER_PHASE) {
		// Message Out フェーズ (0x0E) 完了時は ATN を下げることでターゲットを Command フェーズへ遷移させる
		if(d_host != NULL && get_wd33c93_bus_phase(d_host) == 0x0e) {
			d_host->write_signal(SIG_SCSI_ATN, 0, 1);
		}
		// 【実機WD33C93A仕様】Transfer Info (0x18/0x20) で指定バイト数の転送が完了した際、
		// ターゲット側 (SCSI_DEV) が既に次フェーズ (Status: 0x0B 等) へ遷移して REQ=1 をアサートしている場合は、
		// 即座に次フェーズ割り込み (0x10 | phase) を通知する。未遷移の場合のみ REQ 立上り待ちへ移行する。
		if(d_host != NULL && d_host->read_signal(SIG_SCSI_REQ)) {
			uint8_t next_ph = get_wd33c93_bus_phase(d_host);
			s_wd_state = WD_STATE_IDLE;
			regs[WD_SCSI_STATUS] = (next_ph != 0) ? (0x10 | next_ph) : 0x85;
			update_irq(true);
		} else {
			s_wd_state = WD_STATE_WAIT_NEXT_PHASE;
		}
		return;
	}

	s_wd_state = WD_STATE_SAT_FINISH;
	if(d_host != NULL && d_host->read_signal(SIG_SCSI_REQ)) {
		s_prev_req = false;
		write_signal(SIG_SCSI_REQ, 1, 1);
	}
}
void SCSI::exec_wd33c93_cmd(uint8_t cmd)
{
	// WD33C93A コマンド実行トレース (動作確認用)
	// 0x00: Reset Controller / 0x01: Abort
	if(cmd == 0x00 || cmd == 0x01) {
		if(event_timeout != -1) {
			cancel_event(this, event_timeout);
			event_timeout = -1;
		}
		s_wd_state = WD_STATE_IDLE;
		aux_status &= ~(AUX_BSY | AUX_CIP | AUX_DBR);
		if(cmd == 0x00 && d_host != NULL) {
			// コントローラリセット (0x00) 時は SCSI バスにも RST パルスを送出し、
			// 残留しているターゲットの選択状態 (selected) を確実に解放する
			d_host->write_signal(SIG_SCSI_RST, 1, 1);
			d_host->write_signal(SIG_SCSI_RST, 0, 1);
		}
		regs[WD_SCSI_STATUS] = (cmd == 0x00) ? 0x00 : 0x80;
		update_irq(true);
		return;
	}
	// 0x03: Negate ACK
	// 【ハードウェア仕様】WD33C93A の Negate ACK コマンドはバスをリセットせず、ACK 信号のみをネゲートして
	// 現在のバスフェーズを維持したまま完了割り込み (0x10 | phase) を返す (SCSI.ROM 0x1D8A 等で使用)
	if(cmd == 0x03) {
		aux_status &= ~(AUX_BSY | AUX_CIP | AUX_DBR);
		if(d_host != NULL) {
			d_host->write_signal(SIG_SCSI_ACK, 0, 1);
			uint8_t ph = get_wd33c93_bus_phase(d_host);
			if(ph == 0x00) {
				s_wd_state = WD_STATE_IDLE;
				regs[WD_SCSI_STATUS] = 0x85;
				update_irq(true);
			} else if(d_host->read_signal(SIG_SCSI_REQ)) {
				s_wd_state = WD_STATE_IDLE;
				regs[WD_SCSI_STATUS] = 0x10 | ph;
				update_irq(true);
			} else {
				s_wd_state = WD_STATE_WAIT_NEXT_PHASE;
			}
		} else {
			s_wd_state = WD_STATE_IDLE;
			regs[WD_SCSI_STATUS] = 0x85;
			update_irq(true);
		}
		return;
	}
	// 0x04: Disconnect (バス解放して Disconnect 完了ステータス 0x85 を通知)
	if(cmd == 0x04) {
		if(event_timeout != -1) {
			cancel_event(this, event_timeout);
			event_timeout = -1;
		}
		s_wd_state = WD_STATE_IDLE;
		aux_status &= ~(AUX_BSY | AUX_CIP | AUX_DBR);
		if(d_host != NULL) {
			d_host->write_signal(SIG_SCSI_RST, 1, 1);
			d_host->write_signal(SIG_SCSI_RST, 0, 1);
		}
		regs[WD_SCSI_STATUS] = 0x85; // Disconnect 完了
		update_irq(true);
		return;
	}
	if(d_host == NULL) {
		regs[WD_SCSI_STATUS] = 0x42;
		update_irq(true);
		return;
	}

	uint32_t xfer_len = ((uint32_t)regs[WD_COUNT_HI] << 16) | ((uint32_t)regs[WD_COUNT_MD] << 8) | (uint32_t)regs[WD_COUNT_LO];

	// 0x18 / 0x38 / 0x20: Transfer Info (現在選択中ターゲットとの 1 フェーズデータ/CDB転送)
	// - 0x18: Transfer Info (PIO モード)
	// - 0x38 (0x18 | 0x20): Transfer Info (Single Byte Transfer / PIO モード)
	// - 0x20: Transfer Info (DMA 転送モード: SCSI.ROM 0x0B0C で CDB/データ転送時に発行)
	if((cmd & 0x1f) == 0x18 || cmd == 0x20) {
		// 【ハードウェア仕様】WD33C93A の Transfer Info コマンド (0x20) は、WD_CONTROL の値に関わらず
		// DMA 転送モードとして動作する (PIO 転送時は CMD 0x18 / 0x38 を使用する)。
		// 実行中は WD_CONTROL の bit7 (DMA Enable) も有効化し、1バイト毎の DRQ 同期転送を行う。
		bool is_dma_cmd = (cmd == 0x20) || ((regs[WD_CONTROL] & 0x80) != 0);
		uint8_t phase = get_wd33c93_bus_phase(d_host);
		if(phase == 0x00) {
			s_wd_state = WD_STATE_IDLE;
			aux_status &= ~(AUX_BSY | AUX_CIP | AUX_DBR);
			regs[WD_SCSI_STATUS] = 0x85;
			update_irq(true);
			return;
		}
		if(xfer_len == 0) {
			s_wd_state = WD_STATE_IDLE;
			regs[WD_SCSI_STATUS] = 0x10 | phase;
			update_irq(true);
			return;
		}
		if(cmd == 0x20) {
			regs[WD_CONTROL] |= 0x80;
		}
		// 転送開始: 現在のバスフェーズを保持し、ターゲットが REQ=1 なら即座に転送を開始する
		s_xfer_phase = phase;
		s_wd_state = WD_STATE_XFER_PHASE;
		aux_status |= AUX_BSY;
		if(d_host->read_signal(SIG_SCSI_REQ)) {
			aux_status |= AUX_DBR;
			regs[BD_IRQ_STAT] |= 0x01;
			if(is_dma_cmd) update_drq(true);
		}
		return;
	}

	uint8_t target_id = regs[WD_DEST_ID] & 0x07;

	// 【WD33C93A実機データシート仕様】
	// - 0x06: Select With ATN (Selection フェーズのみ)
	// - 0x07: Select Without ATN (Selection フェーズのみ)
	// - 0x08: Select With ATN and Transfer (CDB送信〜Data〜Status〜MsgIn 一括実行)
	// - 0x09: Select Without ATN and Transfer (CDB送信〜Data〜Status〜MsgIn 一括実行)
	if((cmd >= 0x06 && cmd <= 0x09) || (cmd >= 0x21 && cmd <= 0x23)) {
		if(event_timeout != -1) {
			cancel_event(this, event_timeout);
			event_timeout = -1;
		}
		s_wd_state = WD_STATE_IDLE;
		// 注意: 個別の Select コマンドごとに SIG_SCSI_RST を発行すると他の接続済み
		// ターゲットのセッション状態までリセットされるため、ここではバスリセットを行わない
		if(target_id >= 7) {
			aux_status &= ~(AUX_BSY | AUX_CIP | AUX_DBR);
			regs[WD_SCSI_STATUS] = 0x42;
			update_irq(true);
			return;
		}
		// データバスへ Own ID と Target ID のビットを立てて SEL=1 をアサートし、
		// SCSI_DEV の EVENT_SEL (20μs) による BSY=1 応答、またはタイムアウト (250μs) を待つ
		s_pending_sel_cmd = cmd;
		s_wd_state = WD_STATE_SEL_ASSERTED;
		aux_status |= AUX_BSY;
		// Select With ATN (0x06 / 0x08 / 0x20) の場合は ATN 信号をアサートして Message Out フェーズを要求する
		bool with_atn = (cmd == 0x06 || cmd == 0x08 || cmd == 0x22 || cmd == 0x23);
		d_host->write_signal(SIG_SCSI_ATN, with_atn ? 1 : 0, 1);
		d_host->write_dma_io8(0, (1 << (regs[WD_OWN_ID] & 0x07)) | (1 << target_id));
		d_host->write_signal(SIG_SCSI_SEL, 1, 1);
		register_event(this, EVENT_SEL_TIMEOUT, 500.0, false, &event_timeout);
		return;
	}

	aux_status &= ~(AUX_BSY | AUX_CIP | AUX_DBR);
	regs[WD_SCSI_STATUS] = 0x16;
	update_irq(true);
}

void SCSI::write_io8(uint32_t addr, uint32_t data)
{
	switch(addr & 0xffff) {
	case 0x0cc0:
		reg_ptr = data & 0x7f;
		break;

	case 0x0cc2: {
		uint8_t cur = reg_ptr;
		regs[cur] = (uint8_t)data;

		if(cur == BD_BANK_CTRL) {
			if(d_mem != NULL) d_mem->set_scsi_bios_bank((data >> 6) & 0x03);
			break;
		}
		if(cur == BD_SCTL) {
			if(data & 0x80) reset();
			break;
		}
		if(cur == 0x37) {
			// レジスタ 0x37 への書き込み時は割り込み要求フラグのみをクリアし、
			// DIP スイッチ 2 設定値 (bit4: 自動ブート有効=1, bit3: DMA有効=1) は 0x18 を維持する
			regs[0x37] = 0x18;
			update_irq(false);
			break;
		}
		if(cur == 0x50 && (data & 0x04) && d_dma != NULL) {
			// PC-9801-55 ボードレジスタ 0x50 bit2=1 時は、64KB 境界を越える連続 DMA アドレスインクリメントを有効化する
			d_dma->write_signal(SIG_I8237_MASK0, 0x00ff, 0xffff);
		}
		if(cur >= 0x30) {
			break;
		}

		uint8_t wd_reg = normalize_wd_reg(cur);
		if(wd_reg != 0xff) {
			regs[wd_reg] = (uint8_t)data;
			if(wd_reg != WD_DATA && wd_reg != WD_COMMAND) {
				reg_ptr = (reg_ptr + 1) & 0x7f;
			}
			if(wd_reg == WD_COMMAND) {
				exec_wd33c93_cmd((uint8_t)data);
			} else if(wd_reg == WD_DATA) {
				uint32_t rem = ((uint32_t)regs[WD_COUNT_HI] << 16) | ((uint32_t)regs[WD_COUNT_MD] << 8) | (uint32_t)regs[WD_COUNT_LO];
				if(rem == 1 && d_host != NULL && get_wd33c93_bus_phase(d_host) == 0x0e) {
					d_host->write_signal(SIG_SCSI_ATN, 0, 1);
				}
				aux_status &= ~AUX_DBR;
				if(drq_status) update_drq(false);
				bus_write_byte((uint8_t)data);
				if(rem > 0) rem--;
				regs[WD_COUNT_HI] = (rem >> 16) & 0xff;
				regs[WD_COUNT_MD] = (rem >> 8) & 0xff;
				regs[WD_COUNT_LO] = rem & 0xff;
				if(rem == 0) {
					finish_scsi_transfer();
				}
			}
		}
		break;
	}

	case 0x0cc4:
		board_ctrl = (uint8_t)data;
		break;

	case 0x0cc6:
		reg_ptr = WD_DATA;
		write_io8(0x0cc2, data & 0xff);
		write_io8(0x0cc2, (data >> 8) & 0xff);
		break;
	}
}

uint32_t SCSI::read_io8(uint32_t addr)
{
	switch(addr & 0xffff) {
	case 0x0cc0:
		return aux_status;

	case 0x0cc2: {
		uint8_t cur = reg_ptr;
		if(cur >= 0x30) {
			return regs[cur];
		}

		uint8_t wd_reg = normalize_wd_reg(cur);
		uint8_t val = (wd_reg != 0xff) ? regs[wd_reg] : regs[cur];

		if(wd_reg == WD_SCSI_STATUS) {
			// WD33C93A 仕様: SCSI Status レジスタ (0x17) を読み出すと割り込み要求がクリアされる
			update_irq(false);
			// Select Only (0x06〜0x09) 完了直後 (0x11 通知済み) にターゲットが既に次フェーズの REQ=1 を
			// アサートしている場合、2段階目のフェーズ遷移割り込み (0x10 | phase) を連続通知する
			if(s_wd_state == WD_STATE_WAIT_NEXT_PHASE && d_host != NULL && d_host->read_signal(SIG_SCSI_REQ)) {
				uint8_t next_ph = get_wd33c93_bus_phase(d_host);
				s_wd_state = WD_STATE_IDLE;
				regs[WD_SCSI_STATUS] = (next_ph != 0) ? (0x10 | next_ph) : 0x85;
				update_irq(true);
			}
		} else if(wd_reg == WD_DATA) {
			uint32_t rem = ((uint32_t)regs[WD_COUNT_HI] << 16) | ((uint32_t)regs[WD_COUNT_MD] << 8) | (uint32_t)regs[WD_COUNT_LO];
			bool is_msgin_last = (rem == 1 && s_wd_state == WD_STATE_XFER_PHASE && s_xfer_phase == 0x0f);
			aux_status &= ~AUX_DBR;
			if(drq_status) update_drq(false);
			if(is_msgin_last && d_host != NULL) {
				val = (uint8_t)d_host->read_dma_io8(0);
				d_host->write_signal(SIG_SCSI_ACK, 1, 1);
			} else {
				val = bus_read_byte();
			}
			if(rem > 0) rem--;
			regs[WD_COUNT_HI] = (rem >> 16) & 0xff;
			regs[WD_COUNT_MD] = (rem >> 8) & 0xff;
			regs[WD_COUNT_LO] = rem & 0xff;
			if(rem == 0) {
				if(is_msgin_last) {
					s_wd_state = WD_STATE_IDLE;
					aux_status &= ~(AUX_BSY | AUX_CIP | AUX_DBR);
					regs[BD_IRQ_STAT] &= ~0x01;
					regs[WD_SCSI_STATUS] = 0x20;
					update_irq(true);
				} else {
					finish_scsi_transfer();
				}
			}
		}
		if(wd_reg != 0xff && wd_reg != WD_DATA && wd_reg != WD_COMMAND) {
			reg_ptr = (reg_ptr + 1) & 0x7f;
		}
		return val;
	}

	case 0x0cc4:
		// PC-9801-55 ボードステータスポート (0x0CC4):
		// bit1..0 = 00: DMA チャンネル CH.0 指定 (SCSI.ROM 0x0BFA で in al,0xcc4 / and al,0x3 により参照)
		// bit2    = 1:  ボード存在識別ビット
		// bit3    = 1:  割り込み発生中フラグ
		return 0x04 | (irq_status ? 0x08 : 0x00);

	case 0x0cc6: {
		reg_ptr = WD_DATA;
		uint32_t lo = read_io8(0x0cc2);
		return lo | (read_io8(0x0cc2) << 8);
	}
	}
	return 0xff;
}

void SCSI::write_io16(uint32_t addr, uint32_t data)
{
	if((addr & 0xffff) == 0x0cc6) {
		reg_ptr = WD_DATA;
		write_io8(0x0cc2, data & 0xff);
		write_io8(0x0cc2, (data >> 8) & 0xff);
	} else {
		write_io8(addr, data & 0xff);
	}
}

uint32_t SCSI::read_io16(uint32_t addr)
{
	if((addr & 0xffff) == 0x0cc6) {
		reg_ptr = WD_DATA;
		uint32_t lo = read_io8(0x0cc2);
		return lo | (read_io8(0x0cc2) << 8);
	}
	return read_io8(addr);
}

void SCSI::write_dma_io8(uint32_t addr, uint32_t data)
{
	(void)addr;
	if(!s_drq_armed) return;
	s_drq_armed = false;
	reg_ptr = WD_DATA;
	write_io8(0x0cc2, data);
}

uint32_t SCSI::read_dma_io8(uint32_t addr)
{
	(void)addr;
	if(!s_drq_armed) return s_last_dma_rd;
	s_drq_armed = false;
	reg_ptr = WD_DATA;
	s_last_dma_rd = (uint8_t)read_io8(0x0cc2);
	return s_last_dma_rd;
}

void SCSI::event_callback(int event_id, int err)
{
	(void)err;
	if(event_id == EVENT_SEL_RELEASE) {
		// SCSI_DEV 側の EVENT_SEL で selected = true が確定した直後に SEL を解放し、
		// Command / Message Out フェーズへの遷移を確実にトリガーする
		if(d_host != NULL) {
			d_host->write_signal(SIG_SCSI_SEL, 0, 1);
		}
		return;
	}
	if(event_id == EVENT_SEL_TIMEOUT) {
		event_timeout = -1;
		if(s_wd_state == WD_STATE_SEL_ASSERTED) {
			// ターゲット未応答による Selection Timeout (0x42)
			s_wd_state = WD_STATE_IDLE;
			if(d_host != NULL) {
				d_host->write_signal(SIG_SCSI_SEL, 0, 1);
			}
			aux_status &= ~(AUX_BSY | AUX_CIP | AUX_DBR);
			regs[WD_SCSI_STATUS] = 0x42;
			update_irq(true);
		}
	}
}

void SCSI::write_signal(int id, uint32_t data, uint32_t mask)
{
	if(id == SIG_SCSI_TC && (data & mask) != 0) {
		uint32_t rem = ((uint32_t)regs[WD_COUNT_HI] << 16) | ((uint32_t)regs[WD_COUNT_MD] << 8) | (uint32_t)regs[WD_COUNT_LO];
		if((regs[0x50] & 0x04) && rem > 0 && (s_wd_state == WD_STATE_SAT_DATA || s_wd_state == WD_STATE_XFER_PHASE)) {
			regs[0x50] &= ~0x04;
			uint8_t ph = (d_host != NULL) ? get_wd33c93_bus_phase(d_host) : 0x09;
			s_wd_state = WD_STATE_IDLE;
			aux_status &= ~(AUX_BSY | AUX_CIP | AUX_DBR);
			regs[BD_IRQ_STAT] &= ~0x01;
			update_drq(false);
			regs[WD_SCSI_STATUS] = (ph == 0x08) ? 0x48 : 0x44;
			update_irq(true);
		}
		return;
	}
	if(id == SIG_SCSI_BSY && (data & mask) != 0 && d_host != NULL) {
		if(s_wd_state == WD_STATE_SEL_ASSERTED) {
			// ターゲットが BSY=1 を応答した -> タイムアウト解除 & SEL=0 解放して Command フェーズ遷移を待つ
			if(event_timeout != -1) {
				cancel_event(this, event_timeout);
				event_timeout = -1;
			}
			uint8_t cmd = s_pending_sel_cmd;
			if(cmd == 0x06 || cmd == 0x07) {
				s_wd_state = WD_STATE_WAIT_SELECT;
			} else {
				uint8_t lun = regs[WD_TARGET_LUN] & 0x07;
				uint8_t opcode = regs[WD_CDB_1];
				s_sat_cdb_len = (opcode >= 0x20 && opcode < 0x60) ? 10 : (opcode >= 0xa0 ? 12 : 6);
				s_sat_cdb_idx = 0;
				for(int i = 0; i < s_sat_cdb_len; i++) {
					uint8_t b = regs[WD_CDB_1 + i];
					if(i == 1) b = (b & 0x1f) | (lun << 5);
					s_sat_cdb[i] = b;
				}
				s_wd_state = WD_STATE_SAT_CMD;
			}
			// set_bsy(true) の直後に selected = true がセットされるのを待ってから 1μs 後に SEL を解放する
			int dummy_id = -1;
			register_event(this, EVENT_SEL_RELEASE, 1.0, false, &dummy_id);
			return;
		}
	} else if(id == SIG_SCSI_REQ && d_host != NULL) {
		bool cur_req = ((data & mask) != 0);
		bool rising = (!s_prev_req && cur_req);
		s_prev_req = cur_req;
		if(!rising) return;
		uint8_t phase = get_wd33c93_bus_phase(d_host);

		if(s_wd_state == WD_STATE_WAIT_SELECT) {
			// WD33C93A 実機仕様 (SCSI.ROM 0x098C / 0x1C89 逆アセンブル結果):
			// Select With/Without ATN (0x06〜0x09) 完了時は、まず 1 回目の割り込みで
			// Selection 完了ステータス (0x11) を返し、ステータス読み出し後に次フェーズ
			// (Command: 0x1A または Message Out: 0x1E) を 2 回目の割り込みで通知する
			aux_status &= ~(AUX_BSY | AUX_CIP | AUX_DBR);
			s_wd_state = WD_STATE_WAIT_NEXT_PHASE;
			regs[WD_SCSI_STATUS] = 0x11;
			update_irq(true);
			return;
		}
		if(s_wd_state == WD_STATE_WAIT_NEXT_PHASE) {
			s_wd_state = WD_STATE_IDLE;
			aux_status &= ~(AUX_BSY | AUX_CIP | AUX_DBR);
			regs[WD_SCSI_STATUS] = (phase != 0) ? (0x10 | phase) : 0x85;
			update_irq(true);
			return;
		}
		if(s_wd_state == WD_STATE_XFER_PHASE) {
			if(phase != s_xfer_phase) {
				// ターゲットが要求バイト数より少ないデータで次フェーズ (Status 等) へ移行した場合、
				// WD33C93A 仕様に従い即座に現在フェーズの転送を完了してフェーズ遷移割り込みを通知する
				s_wd_state = WD_STATE_IDLE;
				aux_status &= ~(AUX_BSY | AUX_CIP | AUX_DBR);
				regs[BD_IRQ_STAT] &= ~0x01;
				update_drq(false);
				regs[WD_SCSI_STATUS] = (phase != 0) ? (0x10 | phase) : 0x85;
				update_irq(true);
				return;
			}
			aux_status |= (AUX_BSY | AUX_DBR);
			regs[BD_IRQ_STAT] |= 0x01;
			if(regs[WD_CONTROL] & 0x80) update_drq(true);
			return;
		}
		if(s_wd_state == WD_STATE_SAT_CMD) {
			if(phase == 0x0e) {
				// Select With ATN & Transfer (0x20) 実行時の Message Out フェーズ処理:
				// ATN を下げた上で Identify メッセージ (0x80 | LUN) を 1 バイト送信し、
				// ターゲットを Command フェーズ (0x0A) へ遷移させる
				d_host->write_signal(SIG_SCSI_ATN, 0, 1);
				bus_write_byte(0x80 | (regs[WD_TARGET_LUN] & 0x07));
			} else if(phase == 0x0a && s_sat_cdb_idx < s_sat_cdb_len) {
				bus_write_byte(s_sat_cdb[s_sat_cdb_idx++]);
			} else {
				uint32_t rem = ((uint32_t)regs[WD_COUNT_HI] << 16) | ((uint32_t)regs[WD_COUNT_MD] << 8) | (uint32_t)regs[WD_COUNT_LO];
				if(rem > 0 && (phase == 0x08 || phase == 0x09)) {
					s_wd_state = WD_STATE_SAT_DATA;
					aux_status |= (AUX_BSY | AUX_DBR);
					regs[BD_IRQ_STAT] |= 0x01;
					if(regs[WD_CONTROL] & 0x80) update_drq(true);
				} else {
					// ターゲットが Data In/Out フェーズを経ずに直接 Status フェーズへ遷移した場合
					// (TEST UNIT READY 等のデータなしコマンド)、残転送カウンタを 0 にクリアする
					regs[WD_COUNT_HI] = 0;
					regs[WD_COUNT_MD] = 0;
					regs[WD_COUNT_LO] = 0;
					s_wd_state = WD_STATE_SAT_FINISH;
					write_signal(SIG_SCSI_REQ, 1, 1);
				}
			}
			return;
		}
		if(s_wd_state == WD_STATE_SAT_DATA) {
			aux_status |= (AUX_BSY | AUX_DBR);
			regs[BD_IRQ_STAT] |= 0x01;
			if(regs[WD_CONTROL] & 0x80) update_drq(true);
			return;
		}
		if(s_wd_state == WD_STATE_SAT_FINISH) {
			if(phase == 0x0b) {
				regs[WD_TARGET_LUN] = bus_read_byte();
			} else if(phase == 0x0f) {
				(void)bus_read_byte();
				s_wd_state = WD_STATE_IDLE;
				aux_status &= ~(AUX_BSY | AUX_CIP | AUX_DBR);
				// 【実機WD33C93A仕様】Select & Transfer (0x08/0x09) 正常完了時は
				// WD_SCSI_STATUS の bit6..4 が 000b (0x00) であることを SCSI.ROM (0x087F: test ah,0x70) が要求する
				// 【実機WD33C93Aデータシート仕様】Select & Transfer (0x08/0x09/0x21..0x23) 正常完了時は
				// WD_SCSI_STATUS = 0x16 (Selection & Transfer Complete) を返す。
				// PC-9801-55 SCSI.ROM の IRQ9 ハンドラ (0x0BAF) が bit4=1 を 0x80|0x06=0x86 に変換し、
				// bit7 クリア後に [0x0483]=0x06 となることで 0x087F と 0x0783 の両条件を完全に満たす。
				regs[WD_CMD_PHASE] = 0x60;
				regs[WD_SCSI_STATUS] = 0x16;
				update_irq(true);
			}
			return;
		}
	} else if(id == SIG_SCSI_BSY && (data & mask) == 0) {
		if(s_wd_state == WD_STATE_WAIT_NEXT_PHASE) {
			// ターゲットがバス解放 (Bus Free) した場合は Disconnect 完了 (0x85) を通知する
			s_wd_state = WD_STATE_IDLE;
			aux_status &= ~(AUX_BSY | AUX_CIP | AUX_DBR);
			regs[WD_SCSI_STATUS] = 0x85;
			update_irq(true);
			return;
		}
		if(s_wd_state == WD_STATE_SAT_FINISH) {
			s_wd_state = WD_STATE_IDLE;
			aux_status &= ~(AUX_BSY | AUX_CIP | AUX_DBR);
			regs[WD_CMD_PHASE] = 0x60;
			regs[WD_SCSI_STATUS] = 0x16;
			update_irq(true);
		}
	}
}

#define STATE_VERSION	3
bool SCSI::process_state(FILEIO* state_fio, bool loading)
{
if(!state_fio->StateCheckUint32(STATE_VERSION) || !state_fio->StateCheckInt32(this_device_id)) return false;
state_fio->StateValue(reg_ptr);
state_fio->StateArray(regs, sizeof(regs), 1);
state_fio->StateValue(aux_status);
state_fio->StateValue(board_ctrl);
state_fio->StateValue(irq_status);
state_fio->StateValue(drq_status);
state_fio->StateValue(event_timeout);
return true;
}
