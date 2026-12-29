#include "mpu401.h"
#include "midi.h"

// MPU-401 ステータスビット (負論理: 0=Ready, 1=Busy/Empty)
#define MPU_STAT_DSR 0x80 // Data Set Ready (0: 受信データあり)
#define MPU_STAT_DRR 0x40 // Data Read Ready (0: コマンド/データ送信可能)

void MPU401::initialize()
{
	reset();
}

void MPU401::reset()
{
	uart_mode = false;
	recv_r = recv_w = recv_cnt = 0;
	update_irq();
}

void MPU401::update_irq()
{
	// 受信データ(ACK等)が存在する間はINT2(IRQ6)をアサートし、読み出し完了でネゲートする
	write_signals(&outputs_irq, (recv_cnt > 0) ? 1 : 0);
}

void MPU401::push_recv(uint8_t val)
{
	if (recv_cnt < (int)sizeof(recv_buf)) {
		recv_buf[recv_w] = val;
		recv_w = (recv_w + 1) % (int)sizeof(recv_buf);
		recv_cnt++;
		update_irq();
	}
}

void MPU401::write_io8(uint32_t addr, uint32_t data)
{
	uint8_t val = (uint8_t)(data & 0xff);
	if ((addr & 2) == 0) {
		// 0xE0D0: データポート書き込み -> 共通MIDIエンジンへ送出
		write_signals(&outputs_midi, val);
	} else {
		// 0xE0D2: コマンドポート書き込み -> ACK(0xFE)応答＋INT2(IRQ6)通知
		recv_r = recv_w = recv_cnt = 0;
		if (val == 0xff) {
			uart_mode = false;
			push_recv(0xfe);
		} else if (val == 0x3f) {
			uart_mode = true;
			push_recv(0xfe);
		} else if (val == 0xac) {
			push_recv(0xfe);
			push_recv(0x15);
		} else if (val == 0xad) {
			push_recv(0xfe);
			push_recv(0x01);
		} else {
			push_recv(0xfe);
		}
	}
}

uint32_t MPU401::read_io8(uint32_t addr)
{
	if ((addr & 2) == 0) {
		// 0xE0D0: データポート読み出し (ACK 0xFE 取得後にIRQネゲート)
		if (recv_cnt > 0) {
			uint8_t val = recv_buf[recv_r];
			recv_r = (recv_r + 1) % (int)sizeof(recv_buf);
			recv_cnt--;
			update_irq();
			return val;
		}
		return 0xfe;
	} else {
		// 0xE0D2: ステータスポート読み出し (bit6=0:送信可, bit7=0:受信データあり)
		uint8_t st = 0x00;
		if (recv_cnt == 0) st |= MPU_STAT_DSR;
		return st;
	}
}
