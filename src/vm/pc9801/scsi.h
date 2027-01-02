/*
	NEC PC-9801VX / PC-9801RA / PC-98XL / PC-98RL Emulator
	[ PC-9801-55 互換 SCSI インターフェース (WD33C93A チップ完全エミュレーション) ]
*/

#ifndef _PC9801_SCSI_H_
#define _PC9801_SCSI_H_

#include "../vm.h"
#include "../../emu.h"
#include "../device.h"

#define SIG_SCSI_TC	10

class SCSI_HOST;
class SCSI_HDD;
class MEMBUS;

class SCSI : public DEVICE
{
private:
	SCSI_HOST *d_host;          // SCSI バス制御ホスト (BSY/REQ/ACK/SEL/ATN 信号調停)
	DEVICE *d_dma;              // DMA コントローラ (i8237 CH.0: バスマスタ/DMA転送用)
	DEVICE *d_pic;              // 割り込みコントローラ (i8259 Slave PIC IR1 = IRQ9)
	DEVICE *d_cpu;              // メイン CPU (デバッグ/同期用)
	MEMBUS *d_mem;              // メモリバス (DC000h-DCFFFh 4KB ROM バンク切替制御)
	SCSI_HDD *d_hdd[4];         // 接続された SCSI HDD デバイス (最大4台)
	
	uint8_t reg_ptr;            // ポート 0x0CC0 で指定された現在選択中のレジスタ番号 (0x00〜0x7F)
	uint8_t regs[128];          // WD33C93A 内蔵レジスタ (0x00..0x19) およびボード固有レジスタ (0x30..0x7F)
	uint8_t aux_status;         // Auxiliary Status レジスタ (IN 0x0CC0: INT/BSY/CIP/DBR フラグ)
	uint8_t board_ctrl;         // PC-9801-55 ボード制御レジスタ (0x0CC4)
	bool irq_status;            // IRQ9 割り込みアサート状態
	bool drq_status;            // DMA CH.0 DRQ アサート状態
	int event_timeout;          // セレクションタイムアウト計測用イベントタイマーID
	
	// WD33C93A 内部処理ヘルパーメソッド
	void bus_write_byte(uint8_t val);          // SCSI バスへ 1 バイト送出し ACK ハンドシェイクを実行
	uint8_t bus_read_byte();                   // SCSI バスから 1 バイト受信し ACK ハンドシェイクを実行
	uint8_t normalize_wd_reg(uint8_t ptr);     // レジスタポインタから WD33C93A 有効レジスタ番号を正規化
	void exec_wd33c93_cmd(uint8_t cmd);        // WD33C93A コマンドレジスタ (0x18) 書き込み時のコマンド実行
	void update_irq(bool active);              // IRQ9 (Slave PIC IR1) およびボード割り込みフラグ更新
	void update_drq(bool active);              // DMA CH.0 (i8237) 転送要求信号更新
	void finish_scsi_transfer();               // 1 フェーズまたは一括転送完了時の状態遷移処理
	
public:
	SCSI(VM_TEMPLATE* parent_vm, EMU* parent_emu) : DEVICE(parent_vm, parent_emu)
	{
		d_host = NULL;
		d_dma = NULL;
		d_pic = NULL;
		d_cpu = NULL;
		d_mem = NULL;
		for(int i = 0; i < 4; i++) d_hdd[i] = NULL;
		event_timeout = -1;
		set_device_name(_T("PC-9801-55 SCSI I/F"));
	}
	~SCSI() {}
	
	void reset();
	void write_io8(uint32_t addr, uint32_t data);
	uint32_t read_io8(uint32_t addr);
	void write_io16(uint32_t addr, uint32_t data);
	uint32_t read_io16(uint32_t addr);
	void write_dma_io8(uint32_t addr, uint32_t data);
	uint32_t read_dma_io8(uint32_t addr);
	void event_callback(int event_id, int err);
	void write_signal(int id, uint32_t data, uint32_t mask);
	bool process_state(FILEIO* state_fio, bool loading);
	
	void set_context_host(SCSI_HOST* device) { d_host = device; }
	void set_context_dma(DEVICE* device) { d_dma = device; }
	void set_context_pic(DEVICE* device) { d_pic = device; }
	void set_context_cpu(DEVICE* device) { d_cpu = device; }
	void set_context_mem(MEMBUS* device) { d_mem = device; }
	void set_context_hdd(int id, SCSI_HDD* device) { if(id >= 0 && id < 4) d_hdd[id] = device; }
};

#endif
