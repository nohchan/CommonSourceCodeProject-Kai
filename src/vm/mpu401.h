#ifndef _MPU401_H_
#define _MPU401_H_

#include "vm.h"
#include "../emu.h"
#include "device.h"

// Roland MPU-PC98 / MPU-401 互換インターフェース
// PC-9801/9821標準ポート: 0xE0D0 (Data R/W), 0xE0D2 (Status R / Command W)
// 標準割り込み: INT2 (IRQ 6)
class MPU401 : public DEVICE
{
private:
	outputs_t outputs_midi;
	outputs_t outputs_irq;
	bool uart_mode;
	uint8_t recv_buf[64];
	int recv_r, recv_w, recv_cnt;
	void push_recv(uint8_t val);
	void update_irq();

public:
	MPU401(VM_TEMPLATE* parent_vm, EMU* parent_emu) : DEVICE(parent_vm, parent_emu)
	{
		initialize_output_signals(&outputs_midi);
		initialize_output_signals(&outputs_irq);
		uart_mode = false;
		recv_r = recv_w = recv_cnt = 0;
		set_device_name(_T("MPU-401 MIDI I/F"));
	}
	~MPU401() {}

	void initialize();
	void reset();
	void write_io8(uint32_t addr, uint32_t data);
	uint32_t read_io8(uint32_t addr);

	void set_context_midi(DEVICE* device, int id, uint32_t mask)
	{
		register_output_signal(&outputs_midi, device, id, mask);
	}
	void set_context_irq(DEVICE* device, int id, uint32_t mask)
	{
		register_output_signal(&outputs_irq, device, id, mask);
	}
};

#endif
