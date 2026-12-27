#ifndef XM6_MIDI_SYNTH_H
#define XM6_MIDI_SYNTH_H

#include <stdint.h>

// X68000 汎用MIDI音源エンジン (LA音源: Munt MT-32 / GS音源: SoundFont2)
// Mac / Android NDK 共通の純粋C++実装
class XM6MidiSynth {
public:
	XM6MidiSynth();
	~XM6MidiSynth();

	// rom_dir 配下の MIDI/ フォルダから MT-32 ROM / .sf2 を検索して初期化
	void Init(const char* rom_dir, int out_rate);
	void Cleanup();
	void SetOutputRate(int out_rate);

	// 音源モード切替 (0:無効, 1:MT-32[LA音源], 2:SC-55[GS音源])
	void SetMode(int mode);
	void Reset();

	// YM3802 から出力された生MIDIバイトを1バイトずつ投入
	void SendByte(uint8_t data);

	// 44100Hz ステレオPCM (L, R 交互の 32bit加算バッファ) へ加算ミキシング
	void MixAudio(int32_t* dst_lr, int frames);

private:
	struct Impl;
	Impl* impl_;
};

#endif
