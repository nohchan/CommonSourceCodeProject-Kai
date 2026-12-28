#include "Android/osd.h"
#include "emu.h"
#include <SDL.h>

static SDL_AudioDeviceID g_audio_dev = 0;

void OSD::initialize(int rate, int samples) {
    // 【修正理由】低サンプリングレート(22.05kHz)や巨大パケット(0.1秒単位)による量子化ノイズ・
    // バッファ枯渇を防ぐため、X68000エミュレーション時は44.1kHz以上・1024サンプル単位でオーディオを開く。
    if (strcmp(CONFIG_NAME, "x68000") == 0) {
        if (rate < 44100) rate = 44100;
        if (samples <= 0 || samples > 1024) samples = 1024;
    }
    sound_rate = rate;
    sound_samples = samples;
    set_vm_screen_size(SCREEN_WIDTH, SCREEN_HEIGHT, WINDOW_WIDTH, WINDOW_HEIGHT, WINDOW_WIDTH_ASPECT, WINDOW_HEIGHT_ASPECT);

    SDL_AudioSpec want, have;
    SDL_zero(want);
    want.freq = rate;
    want.format = AUDIO_S16SYS;
    want.channels = 2;
    want.samples = 1024;
    g_audio_dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (g_audio_dev != 0) {
        sound_available = true;
        SDL_PauseAudioDevice(g_audio_dev, 1);
    }
}

void OSD::release() {
    if (g_audio_dev != 0) {
        SDL_CloseAudioDevice(g_audio_dev);
        g_audio_dev = 0;
    }
    if (vm_screen_buffer.lpBmp) {
        free(vm_screen_buffer.lpBmp);
        vm_screen_buffer.lpBmp = NULL;
    }
}

void OSD::set_vm_screen_size(int screen_width, int screen_height, int window_width, int window_height, int window_width_aspect, int window_height_aspect) {
    vm_screen_width = screen_width;
    vm_screen_height = screen_height;
    vm_window_width = window_width;
    vm_window_height = window_height;
    vm_window_width_aspect = window_width_aspect;
    vm_window_height_aspect = window_height_aspect;

    if (vm_screen_buffer.width != screen_width || vm_screen_buffer.height != screen_height || !vm_screen_buffer.lpBmp) {
        if (vm_screen_buffer.lpBmp) free(vm_screen_buffer.lpBmp);
        vm_screen_buffer.width = screen_width;
        vm_screen_buffer.height = screen_height;
        vm_screen_buffer.lpBmp = (scrntype_t*)calloc(screen_width * screen_height, sizeof(scrntype_t));
    }
}

scrntype_t* OSD::get_vm_screen_buffer(int y) {
    if (!vm_screen_buffer.lpBmp || y < 0 || y >= vm_screen_buffer.height) return NULL;
    return vm_screen_buffer.get_buffer(y);
}

int OSD::draw_screen() {
    if (vm) vm->draw_screen();
    return 1;
}

void OSD::update_input() {
    if (lost_focus) {
        memset(key_status, 0, sizeof(key_status));
        lost_focus = false;
    }
    for (int i = 0; i < 256; i++) {
        if (key_status[i] & 0x80) {
            key_status[i] = KEY_KEEP_FRAMES | 0x80;
        } else if (key_status[i] > 0) {
            key_status[i]--;
        }
    }
}

void OSD::update_sound(int* extra_frames) {
    *extra_frames = 0;
    if (!vm || !sound_available || g_audio_dev == 0) return;
    uint32_t packet_bytes = sound_samples * 2 * sizeof(int16_t);
    // 【修正理由】FDDアクセス(トラックシーク・セクタ読み込み等)時にフレーム処理が遅延しても
    // SDL再生キューが空(アンダーラン＝プツッという波形段差ノイズ)にならないよう、
    // プリバッファ上限を14パケット(約320ms)・開始閾値を6パケット(約140ms)に拡大する。
    // また、万一キューが枯渇しかけた場合は一旦デバイスを一時停止し、4パケット再蓄積後に再開する。
    // 【根本修正】再生開始後にキュー残量が減ってもSDL_PauseAudioDevice(1)で強制一時停止しない。
    // 強制ポーズを入れると再蓄積まで約140msの完全無音(ブツ切り)が発生し、特にMIDI再生時に途切れが目立っていた。
    // 常時約4〜8パケット(約90〜180ms)の十分な先読みキューを途切れなく供給し続けることで滑らかな連続再生を実現する。
    static bool s_audio_started = false;
    while (SDL_GetQueuedAudioSize(g_audio_dev) < packet_bytes * 8) {
        int16_t* sound_buffer = (int16_t*)vm->create_sound(extra_frames);
        if (!sound_buffer) break;
        if (!sound_muted) {
            SDL_QueueAudio(g_audio_dev, sound_buffer, packet_bytes);
        }
    }
    uint32_t queued = SDL_GetQueuedAudioSize(g_audio_dev);
    if (!s_audio_started && queued >= packet_bytes * 3) {
        s_audio_started = true;
        SDL_PauseAudioDevice(g_audio_dev, 0);
    }
}
