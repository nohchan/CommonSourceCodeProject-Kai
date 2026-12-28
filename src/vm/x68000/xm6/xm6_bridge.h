#ifndef _XM6_BRIDGE_H_
#define _XM6_BRIDGE_H_

#include <cstdint>

#ifdef __cplusplus
extern "C" {
#endif

// ============================================================================
// XM6 コア C 言語ブリッジインターフェース
// 【意図】main_mac.cpp 等から dlsym(RTLD_DEFAULT, ...) で動的解決する際、
// C++ の名前修飾(マングリング)によるシンボル未検出を防ぐため extern "C" で公開する。
// ============================================================================
void* xm6_create(const char* rom_dir, int sound_rate);
void  xm6_destroy(void* handle);
void  xm6_reset(void* handle);
double xm6_get_fps(void* handle);
void  xm6_set_sound_rate(void* handle, int sound_rate);
void  xm6_run_frame(void* handle, int sound_rate, int16_t* sound_buf, int max_samples, int* out_samples);
void  xm6_render_screen(void* handle, uint32_t* out_argb, int* out_w, int* out_h);
void  xm6_render_screen_ex(void* handle, uint32_t* out_argb, int* out_w, int* out_h, int* out_hmul, int* out_vmul);

void  xm6_open_fdd(void* handle, int drv, const char* path, int bank);
void  xm6_close_fdd(void* handle, int drv);
bool  xm6_is_fdd_inserted(void* handle, int drv);
void  xm6_set_fdd_protect(void* handle, int drv, bool protect);
bool  xm6_is_fdd_protect(void* handle, int drv);
uint32_t xm6_get_fdd_access(void* handle);

void  xm6_open_hdd(void* handle, int drv, const char* path);
void  xm6_close_hdd(void* handle, int drv);
bool  xm6_is_hdd_inserted(void* handle, int drv);
uint32_t xm6_get_hdd_access(void* handle);
int   xm6_get_hdd_type(void* handle);
bool  xm6_has_scsi_rom();
bool  xm6_create_blank_hdd(const char* path, int size_mb, bool is_scsi);

void  xm6_open_cd(void* handle, const char* path);
void  xm6_close_cd(void* handle);
bool  xm6_is_cd_inserted(void* handle);

void  xm6_key_down(void* handle, int scancode);
void  xm6_key_up(void* handle, int scancode);
void  xm6_mouse_move(void* handle, int dx, int dy, bool left_btn, bool right_btn);
void  xm6_clear_sram(void* handle);

// 右クリック設定メニュー連携用 API
int   xm6_get_ram_size(void* handle);
void  xm6_set_ram_size(void* handle, int ram_idx);
bool  xm6_get_floppy_speed(void* handle);
void  xm6_set_floppy_speed(void* handle, bool fast);
int   xm6_get_joy_type(void* handle, int port);
void  xm6_set_joy_type(void* handle, int port, int joy_type);
bool  xm6_create_blank_xdf(const char* path);
int   xm6_get_mouse_speed(void* handle);
void  xm6_set_mouse_speed(void* handle, int speed);
int   xm6_get_cpu_clock(void* handle);
void  xm6_set_cpu_clock(void* handle, int clock_idx);
int   xm6_get_midi_mode(void* handle);
void  xm6_set_midi_mode(void* handle, int mode);

#ifdef __cplusplus
}
#endif

#endif
