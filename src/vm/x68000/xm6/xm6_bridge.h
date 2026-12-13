#ifndef _XM6_BRIDGE_H_
#define _XM6_BRIDGE_H_

#include <cstdint>

void* xm6_create(const char* rom_dir, int sound_rate);
void  xm6_destroy(void* handle);
void  xm6_reset(void* handle);
double xm6_get_fps(void* handle);
void  xm6_set_sound_rate(void* handle, int sound_rate);
void  xm6_run_frame(void* handle, int sound_rate, int16_t* sound_buf, int max_samples, int* out_samples);
void  xm6_render_screen(void* handle, uint32_t* out_argb, int* out_w, int* out_h);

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

void  xm6_open_cd(void* handle, const char* path);
void  xm6_close_cd(void* handle);
bool  xm6_is_cd_inserted(void* handle);

void  xm6_key_down(void* handle, int scancode);
void  xm6_key_up(void* handle, int scancode);
void  xm6_mouse_move(void* handle, int dx, int dy, bool left_btn, bool right_btn);
void  xm6_clear_sram(void* handle);

#endif
