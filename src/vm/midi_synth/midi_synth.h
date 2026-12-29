#ifndef COMMON_MIDI_SYNTH_H
#define COMMON_MIDI_SYNTH_H

#include <stdint.h>

// 全機種共通 MIDI音源エンジン (LA音源: Munt MT-32 / GM・GS音源: SoundFont2)
// Mac SDL2 / Android NDK 共通の純粋C++実装
class XM6MidiSynth {
public:
	XM6MidiSynth();
	~XM6MidiSynth();

	// rom_dir/MIDI/ (無ければ親ディレクトリ/MIDI/) から MT-32 ROM / .sf2 を検索して初期化
	void Init(const char* rom_dir, int out_rate);
	void Cleanup();
	void SetOutputRate(int out_rate);

	// 音源モード切替 (0:無効, 1:MT-32[LA音源], 2:GM音源, 3:SC-55[GS音源])
	void SetMode(int mode);
	void Reset();

	// 生MIDIバイト列を1バイトずつ投入
	void SendByte(uint8_t data);

	// ステレオPCM (L, R 交互の 32bit加算バッファ) へ加算ミキシング
	void MixAudio(int32_t* dst_lr, int frames);

private:
	struct Impl;
	Impl* impl_;
};

#endif
