#include "Android/osd.h"
#include "emu.h"
#include <SDL.h>
#include <vector>
#ifdef USE_MIDI
#include "vm/midi_synth/midi_synth.h"
static XM6MidiSynth* g_common_midi = nullptr;
static int g_common_midi_mode = 0;

// 右クリックメニューや起動時INI復元から共通MIDIモード(0:なし, 1:MT-32, 2:GM, 3:SC-55[GS])を切り替えるAPI
extern "C" int cscp_get_common_midi_mode() {
    return g_common_midi_mode;
}
extern "C" void cscp_set_common_midi_mode(int mode) {
    if (mode < 0 || mode > 3) mode = 0;
    g_common_midi_mode = mode;
    if (g_common_midi) {
        g_common_midi->SetMode(mode);
        g_common_midi->Reset();
    }
}
extern "C" void cscp_reset_common_midi() {
    if (g_common_midi) g_common_midi->Reset();
}

void OSD::initialize_midi() {
    if (!g_common_midi) {
        g_common_midi = new XM6MidiSynth();
    }
    // 各機種のROMフォルダ(~/Downloads/emulator/<CONFIG_NAME>ROM)配下のMIDI/、無ければ共通MIDI/を自動検索
    const _TCHAR* rom_dir = get_application_path();
    g_common_midi->Init(rom_dir, sound_rate > 0 ? sound_rate : 44100);
    g_common_midi->SetMode(g_common_midi_mode);
}

void OSD::release_midi() {
    if (g_common_midi) {
        delete g_common_midi;
        g_common_midi = nullptr;
    }
}

void OSD::send_to_midi(uint8_t data) {
    if (g_common_midi && g_common_midi_mode > 0) {
        g_common_midi->SendByte(data);
    }
}
#endif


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
#ifdef USE_MIDI
    // 【修正理由】全USE_MIDI機種で共通MIDI音源(MT-32/GM/GS)を確実に初期化し、SF2/ROMをロードする(全機種共通)
    initialize_midi();
#endif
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
#ifdef USE_MIDI
    // 【修正理由】終了時に共通MIDI音源インスタンスとSoundFont/ROMメモリを確実に解放する(全機種共通)
    release_midi();
#endif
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
#ifdef USE_MOUSE
    // 全機種共通: ホスト側相対マウス入力バッファ(input_mouse_status)をVM参照用(mouse_status)へ転送し、移動量をクリア
    memcpy(mouse_status, input_mouse_status, sizeof(mouse_status));
    input_mouse_status[0] = 0;
    input_mouse_status[1] = 0;
#endif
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
    const bool is_x68k = (strcmp(CONFIG_NAME, "x68000") == 0);
    // 【修正理由】X68000は1024サンプル(約23ms)単位のため従来の8パケット(約185ms)先読みを維持し、
    // PC-98等の他機種は1パケットが約100ms(5546サンプル)と大きいため、上限を約110ms・開始閾値を1パケットに抑えて
    // PCM効果音の発音遅延(従来800ms)を最小化する(全機種共通・X68000の音響設定は完全保護)
    uint32_t max_queue_bytes = is_x68k
        ? (packet_bytes * 8)
        : (uint32_t)((sound_rate > 0 ? (sound_rate / 9) : 4800) * 2 * sizeof(int16_t));
    if (max_queue_bytes < packet_bytes) max_queue_bytes = packet_bytes;
    uint32_t start_queue_bytes = is_x68k ? (packet_bytes * 3) : packet_bytes;

    while (SDL_GetQueuedAudioSize(g_audio_dev) < max_queue_bytes) {
        int16_t* sound_buffer = (int16_t*)vm->create_sound(extra_frames);
        if (!sound_buffer) break;
#ifdef USE_MIDI
        // 【修正理由】PC-98等のUSE_MIDI機種でVM内蔵音源PCMへ共通MIDI音源(MT-32/GM/GS)の波形を加算ミキシングする。
        // X68000側で調整済みのXM6MidiSynth本体(midi_synth.cpp)は変更せず、共通ミキサー側で2.2倍増幅して
        // FM/86PCM内蔵音源と釣り合うBGM音量バランスを確保する(全USE_MIDI機種共通)
        static std::vector<int16_t> s_mix_pcm;
        static std::vector<int32_t> s_midi_tmp;
        if (g_common_midi && g_common_midi_mode > 0 && sound_samples > 0) {
            size_t total_ch = (size_t)sound_samples * 2;
            if (s_mix_pcm.size() < total_ch) s_mix_pcm.resize(total_ch);
            if (s_midi_tmp.size() < total_ch) s_midi_tmp.resize(total_ch);
            memset(s_midi_tmp.data(), 0, total_ch * sizeof(int32_t));
            g_common_midi->MixAudio(s_midi_tmp.data(), sound_samples);
            for (size_t i = 0; i < total_ch; i++) {
                int32_t m = (s_midi_tmp[i] * 11) / 5; // 2.2倍ゲイン補正
                int32_t v = (int32_t)sound_buffer[i] + m;
                if (v > 32767) v = 32767;
                else if (v < -32768) v = -32768;
                s_mix_pcm[i] = (int16_t)v;
            }
            sound_buffer = s_mix_pcm.data();
        }
#endif
        if (!sound_muted) {
            SDL_QueueAudio(g_audio_dev, sound_buffer, packet_bytes);
        }
    }
    uint32_t queued = SDL_GetQueuedAudioSize(g_audio_dev);
    if (!s_audio_started && queued >= start_queue_bytes) {
        s_audio_started = true;
        SDL_PauseAudioDevice(g_audio_dev, 0);
    }
}
