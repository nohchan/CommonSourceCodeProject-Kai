#ifndef _X68000_H_
#define _X68000_H_

#define DEVICE_NAME		"X68000"
#define CONFIG_NAME		"x68000"

#define FRAMES_PER_SEC		55.46
#define LINES_PER_FRAME		568
#define CPU_CLOCKS		10000000
#define SCREEN_WIDTH		768
#define SCREEN_HEIGHT		512
#define WINDOW_HEIGHT_ASPECT	576
#define MAX_DRIVE		2

#define NOTIFY_KEY_DOWN
#define USE_FLOPPY_DISK		2
#define USE_HARD_DISK		2
#define USE_COMPACT_DISC	1
#define USE_AUTO_KEY		6
#define USE_AUTO_KEY_RELEASE	10
#define USE_SOUND_VOLUME	4
#define USE_JOYSTICK
#define USE_MOUSE
#define USE_MIDI
#define USE_STATE
#define USE_DIPSWITCH

#include "../../common.h"
#include "../../fileio.h"
#include "../vm_template.h"

class EMU;

class VM : public VM_TEMPLATE
{
protected:
	void* xm6;
	int sound_rate;
	int sound_samples;
	int s_sound_ptr;
	int cur_w;
	int cur_h;

public:
	VM(EMU* parent_emu);
	~VM();

	void reset();
	void run();
	double get_frame_rate();

	void key_down(int code, bool repeat) override;
	void key_up(int code) override;

	DEVICE* get_cpu(int index) { return nullptr; }
	void draw_screen();

	void initialize_sound(int rate, int samples);
	uint16_t* create_sound(int* extra_frames);
	int get_sound_buffer_ptr();
	void set_sound_device_volume(int ch, int decibel_l, int decibel_r);

	void open_floppy_disk(int drv, const _TCHAR* file_path, int bank);
	void close_floppy_disk(int drv);
	bool is_floppy_disk_inserted(int drv);
	void is_floppy_disk_protected(int drv, bool value);
	bool is_floppy_disk_protected(int drv);
	uint32_t is_floppy_disk_accessed();

	void open_hard_disk(int drv, const _TCHAR* file_path);
	void close_hard_disk(int drv);
	bool is_hard_disk_inserted(int drv);
	uint32_t is_hard_disk_accessed();

	void open_compact_disc(int drv, const _TCHAR* file_path);
	void close_compact_disc(int drv);
	bool is_compact_disc_inserted(int drv);
	uint32_t is_compact_disc_accessed();

	bool is_frame_skippable();
	void update_config();
	bool process_state(FILEIO* state_fio, bool loading);

	DEVICE* get_device(int id) { return nullptr; }
};

#endif
