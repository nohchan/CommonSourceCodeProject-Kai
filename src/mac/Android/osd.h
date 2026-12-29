#ifndef _ANDROID_OSD_H_
#define _ANDROID_OSD_H_
#ifndef _RGB565
#define _RGB565
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
static inline int pthread_join(int tid, void** ret) { return 0; }
#include <sys/time.h>
#include <string>
#include <thread>
#include <mutex>

#define LOG_TAG "CSCP_MAC"
#define LOGI(...) do { printf(__VA_ARGS__); printf("\n"); fflush(stdout); } while(0)
#define ENABLE_SOUND 1

#include "common.h"
#include "vm/vm.h"
#include "common.h"
#include "config.h"
#include "vm/vm_template.h"
#include "../../Android/windows_define.h"

#ifdef USE_SOCKET
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#define SOCKET_MAX 4
#define SOCKET_BUFFER_MAX 0x100000
#define INVALID_SOCKET (-1)
#define SOCKET_ERROR (-1)
#endif

#define SCREEN_FILTER_NONE  0
#define SCREEN_FILTER_BLUR  1
#define SCREEN_FILTER_RGB   2
#define SCREEN_FILTER_GREEN 3

#define OSD_CONSOLE_BLUE      1
#define OSD_CONSOLE_GREEN     2
#define OSD_CONSOLE_RED       4
#define OSD_CONSOLE_INTENSITY 8

typedef struct bitmap_s {
    inline bool initialized() { return (lpBmp != NULL); }
    inline scrntype_t* get_buffer(int y) { return lpBmp + width * (height - y - 1); }
    int width, height;
    scrntype_t* lpBmp;
} bitmap_t;

class FIFO;
class FILEIO;

#ifdef USE_MIDI
typedef struct midi_thread_params_s {
    FIFO *send_buffer;
    FIFO *recv_buffer;
    bool terminate;
} midi_thread_params_t;
extern midi_thread_params_t midi_thread_params;
#endif

class OSD {
private:
    int lock_count;
    uint8_t key_status[256];
    bool lost_focus;
#ifdef USE_JOYSTICK
    uint32_t joy_status[4];
    float input_joy_info[32*4];
    float input_joy_status[6*4];
    uint32_t input_joy_button[4];
#endif
#ifdef USE_MOUSE
    int32_t mouse_status[3];
    int32_t input_mouse_status[3];
    bool mouse_enabled;
#endif
    bitmap_t vm_screen_buffer;
    int host_window_width, host_window_height;
    bool host_window_mode;
    int vm_screen_width, vm_screen_height;
    int vm_window_width, vm_window_height;
    int vm_window_width_aspect, vm_window_height_aspect;
    bool first_draw_screen, first_invalidate, self_invalidate;
    int sound_rate, sound_samples;
    bool sound_available, sound_started, sound_muted;
#ifdef USE_SOCKET
    int soc[SOCKET_MAX];
    bool is_tcp[SOCKET_MAX];
    struct sockaddr_in udpaddr[SOCKET_MAX];
    int socket_delay[SOCKET_MAX];
    char recv_buffer[SOCKET_MAX][SOCKET_BUFFER_MAX];
    int recv_r_ptr[SOCKET_MAX], recv_w_ptr[SOCKET_MAX];
#endif

public:
    OSD(struct android_app* state = nullptr) : lock_count(0), lost_focus(false), host_window_width(768), host_window_height(512),
            host_window_mode(true), vm_screen_width(768), vm_screen_height(512),
            vm_window_width(768), vm_window_height(512),
            vm_window_width_aspect(768), vm_window_height_aspect(512),
            first_draw_screen(true), first_invalidate(true), self_invalidate(false),
            sound_rate(44100), sound_samples(2048), sound_available(false),
            sound_started(false), sound_muted(false), now_record_video(false), now_record_sound(false) {
        memset(key_status, 0, sizeof(key_status));
        vm_screen_buffer.width = 0;
        vm_screen_buffer.height = 0;
        vm_screen_buffer.lpBmp = NULL;
#ifdef USE_JOYSTICK
        memset(joy_status, 0, sizeof(joy_status));
#endif
#ifdef USE_MOUSE
        memset(mouse_status, 0, sizeof(mouse_status));
        memset(input_mouse_status, 0, sizeof(input_mouse_status));
        mouse_enabled = false;
#endif
    }
    ~OSD() {}

    VM_TEMPLATE* vm;

    void initialize(int rate, int samples);
    void release();
    void power_off() {}
    void suspend() {}
    void restore() {}
    void lock_vm() { lock_count++; }
    void unlock_vm() { if (lock_count > 0) lock_count--; }
    bool is_vm_locked() { return (lock_count != 0); }
    void force_unlock_vm() { lock_count = 0; }
    void sleep(uint32_t ms) { usleep(ms * 1000); }

#ifdef USE_DEBUGGER
    void start_waiting_in_debugger() {}
    void finish_waiting_in_debugger() {}
    void process_waiting_in_debugger() {}
#endif
    void open_console(int width, int height, const _TCHAR* title) {}
    void close_console() {}
    unsigned int get_console_code_page() { return 65001; }
    bool is_console_active() { return false; }
    void set_console_text_attribute(unsigned short attr) {}
    void write_console(const _TCHAR* buffer, unsigned int length) { fwrite(buffer, 1, length, stdout); }
    int read_console_input(_TCHAR* buffer, unsigned int length) { return 0; }
    bool is_console_key_pressed(int vk) { return false; }
    bool is_console_closed() { return false; }
    void close_debugger_console() {}

    void initialize_joystick() {}
    void update_input();
    #ifndef KEY_KEEP_FRAMES
#define KEY_KEEP_FRAMES 3
#endif
    void key_down(int code, bool extended, bool repeat) {
        if (code >= 0 && code < 256) {
            key_status[code] = KEY_KEEP_FRAMES | 0x80;
            if (vm) vm->key_down(code, repeat);
        }
    }
    void key_up(int code, bool extended) {
        if (code >= 0 && code < 256) {
            key_status[code] &= 0x7f;
            if (vm) vm->key_up(code);
        }
    }
    void key_down_native(int code, bool repeat) { key_down(code, false, repeat); }
    void key_up_native(int code) { key_up(code, false); }
    void key_lost_focus() { lost_focus = true; }
#ifdef USE_MOUSE
    void enable_mouse() { mouse_enabled = true; }
    void disable_mouse() { mouse_enabled = false; }
    void toggle_mouse() { mouse_enabled = !mouse_enabled; }
    bool is_mouse_enabled() { return mouse_enabled; }
    int32_t* get_mouse_buffer() { return mouse_status; }
    int32_t* get_input_mouse_buffer() { return input_mouse_status; }
#endif
    uint8_t* get_key_buffer() { return key_status; }
#ifdef USE_JOYSTICK
    uint32_t* get_joy_buffer() { return joy_status; }
    float* get_input_joy_info() { return input_joy_info; }
    float* get_input_joy_status() { return input_joy_status; }
    uint32_t* get_input_joy_button() { return input_joy_button; }
#endif
#ifdef USE_AUTO_KEY
    bool now_auto_key;
#endif
    int exchangeUStoJIS(int code, bool shift) { return code; }

    double get_window_mode_power(int mode) { return 1.0; }
    int get_window_mode_width(int mode) { return vm_window_width; }
    int get_window_mode_height(int mode) { return vm_window_height; }
    void set_host_window_size(int window_width, int window_height, bool window_mode) {
        host_window_width = window_width; host_window_height = window_height; host_window_mode = window_mode;
    }
    void set_vm_screen_size(int screen_width, int screen_height, int window_width, int window_height, int window_width_aspect, int window_height_aspect);
    void set_vm_screen_lines(int lines) {}
    int get_vm_window_width() { return vm_window_width; }
    int get_vm_window_height() { return vm_window_height; }
    int get_vm_window_width_aspect() { return vm_window_width_aspect; }
    int get_vm_window_height_aspect() { return vm_window_height_aspect; }
    scrntype_t* get_vm_screen_buffer(int y);
    int draw_screen();
    void capture_screen() {}
    bool start_record_video(int fps) { return false; }
    void stop_record_video() {}
    void restart_record_video() {}
    void add_extra_frames(int extra_frames) {}
    bool now_record_video;
#ifdef USE_SCREEN_FILTER
    bool screen_skip_line;
#endif

    void update_sound(int* extra_frames);
    void mute_sound() { sound_muted = true; }
    void stop_sound() {}
    void start_record_sound() {}
    void stop_record_sound() {}
    void restart_record_sound() {}
    bool now_record_sound;
    void reset_sound() {}

#ifdef USE_SOCKET
    void initialize_socket() {}
    void release_socket() {}
    int get_socket(int ch) { return -1; }
    void notify_socket_connected(int ch) {}
    void notify_socket_disconnected(int ch) {}
    void update_socket() {}
    bool initialize_socket_tcp(int ch) { return false; }
    bool initialize_socket_udp(int ch) { return false; }
    bool connect_socket(int ch, uint32_t ipaddr, int port) { return false; }
    void disconnect_socket(int ch) {}
    bool listen_socket(int ch) { return false; }
    void send_socket_data_tcp(int ch) {}
    void send_socket_data_udp(int ch, uint32_t ipaddr, int port) {}
    void send_socket_data(int ch) {}
    void recv_socket_data(int ch) {}
#endif
#ifdef USE_MIDI
    void initialize_midi();
    void release_midi();
    void send_to_midi(uint8_t data);
    bool recv_from_midi(uint8_t* data) { return false; }
#endif
    // Mac SDL2 helpers
    bitmap_t* get_mac_screen_buffer() { return &vm_screen_buffer; }
};

#endif
