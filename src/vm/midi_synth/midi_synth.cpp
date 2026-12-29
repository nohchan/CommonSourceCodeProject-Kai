// X68000 汎用MIDI音源ブリッジ (LA音源: Munt MT-32 / GS音源: SoundFont2)
#include "midi_synth.h"
#include "midi/mt32emu.h"
#include <vector>
#include <string>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <cctype>
#include <dirent.h>
#include <sys/stat.h>

namespace {
static bool fexists(const std::string& p) { struct stat st; return stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode); }
static std::string find_sf2(const std::string& dir) {
	DIR* d = opendir(dir.c_str()); if (!d) return "";
	std::string res;
	for (struct dirent* e; (e = readdir(d)) != nullptr;) {
		std::string n = e->d_name;
		if (n.size() > 4) {
			std::string x = n.substr(n.size() - 4);
			for (size_t i = 0; i < x.size(); i++) x[i] = (char)tolower((unsigned char)x[i]);
			if (x == ".sf2") { res = dir + "/" + n; break; }
		}
	}
	closedir(d); return res;
}
#pragma pack(push, 1)
struct sfPHdr { char name[20]; uint16_t preset, bank, bagNdx; uint32_t lib, gen, morph; };
struct sfBag { uint16_t genNdx, modNdx; };
struct sfGen { uint16_t oper; int16_t amt; };
struct sfInst { char name[20]; uint16_t bagNdx; };
struct sfSmpl { char name[20]; uint32_t start, end, startloop, endloop, rate; uint8_t pitch; int8_t corr; uint16_t link, type; };
#pragma pack(pop)

struct Zone {
	int kLo, kHi, vLo, vHi, smpID, root, coarse, fine, mode;
	int sOff, eOff, slOff, elOff, sCrs, eCrs, slCrs, elCrs;
	float atten, pan, atk, dec, sus, rel;
	Zone() : kLo(0), kHi(127), vLo(0), vHi(127), smpID(-1), root(-1), coarse(0), fine(0), mode(0),
		sOff(0), eOff(0), slOff(0), elOff(0), sCrs(0), eCrs(0), slCrs(0), elCrs(0),
		atten(0), pan(0), atk(0.005f), dec(0.3f), sus(1.0f), rel(0.15f) {}
};
struct Voice {
	bool active, rel; int ch, note, mode, stage; uint32_t s0, s1, l0, l1;
	double pos, step; float gL, gR, env, aInc, dMul, sLvl, rMul;
};
class SF2Synth {
public:
	SF2Synth() : ok_(false), gm_only_(false), sr_(44100) { Reset(); }
	bool Load(const std::string& path) {
		ok_ = false; FILE* fp = fopen(path.c_str(), "rb"); if (!fp) return false;
		fseek(fp, 0, SEEK_END); long sz = ftell(fp); fseek(fp, 0, SEEK_SET);
		if (sz < 64) { fclose(fp); return false; }
		std::vector<uint8_t> buf((size_t)sz);
		if (fread(buf.data(), 1, (size_t)sz, fp) != (size_t)sz) { fclose(fp); return false; }
		fclose(fp);
		if (memcmp(buf.data(), "RIFF", 4) || memcmp(buf.data() + 8, "sfbk", 4)) return false;
		const int16_t* sp = nullptr; size_t sc = 0;
		std::vector<sfPHdr> phdr; std::vector<sfBag> pbag, ibag;
		std::vector<sfGen> pgen, igen; std::vector<sfInst> inst; std::vector<sfSmpl> shdr;
		for (size_t o = 12; o + 8 <= buf.size();) {
			uint32_t cs = *(const uint32_t*)(buf.data() + o + 4);
			if (o + 8 + cs > buf.size()) break;
			if (!memcmp(buf.data() + o, "LIST", 4) && cs >= 4) {
				for (size_t s = o + 12, e = o + 8 + cs; s + 8 <= e;) {
					const char* id = (const char*)(buf.data() + s);
					uint32_t ss = *(const uint32_t*)(buf.data() + s + 4);
					const uint8_t* p = buf.data() + s + 8;
					if (s + 8 + ss > e) break;
					if (!memcmp(id, "smpl", 4)) { sp = (const int16_t*)p; sc = ss / 2; }
					else if (!memcmp(id, "phdr", 4)) phdr.assign((const sfPHdr*)p, (const sfPHdr*)(p + ss));
					else if (!memcmp(id, "pbag", 4)) pbag.assign((const sfBag*)p, (const sfBag*)(p + ss));
					else if (!memcmp(id, "pgen", 4)) pgen.assign((const sfGen*)p, (const sfGen*)(p + ss));
					else if (!memcmp(id, "inst", 4)) inst.assign((const sfInst*)p, (const sfInst*)(p + ss));
					else if (!memcmp(id, "ibag", 4)) ibag.assign((const sfBag*)p, (const sfBag*)(p + ss));
					else if (!memcmp(id, "igen", 4)) igen.assign((const sfGen*)p, (const sfGen*)(p + ss));
					else if (!memcmp(id, "shdr", 4)) shdr.assign((const sfSmpl*)p, (const sfSmpl*)(p + ss));
					s += 8 + ss + (ss & 1);
				}
			}
			o += 8 + cs + (cs & 1);
		}
		if (!sp || !sc || phdr.size() < 2 || inst.size() < 2 || shdr.size() < 2) return false;
		pcm_.assign(sp, sp + sc); shdr_ = shdr; presets_.clear();
		for (size_t pi = 0; pi + 1 < phdr.size(); pi++) {
			Preset pr; pr.bank = phdr[pi].bank; pr.prog = phdr[pi].preset;
			uint16_t b0 = phdr[pi].bagNdx, b1 = phdr[pi + 1].bagNdx;
			if (b1 > pbag.size()) b1 = (uint16_t)pbag.size();
			for (uint16_t bi = b0; bi < b1; bi++) {
				uint16_t g0 = pbag[bi].genNdx, g1 = (bi + 1 < pbag.size()) ? pbag[bi + 1].genNdx : (uint16_t)pgen.size();
				if (g1 > pgen.size()) g1 = (uint16_t)pgen.size();
				int ii = -1, pk0 = 0, pk1 = 127, pv0 = 0, pv1 = 127, pc = 0, pf = 0; float pa = 0;
				for (uint16_t gi = g0; gi < g1; gi++) {
					uint16_t op = pgen[gi].oper; int16_t v = pgen[gi].amt;
					if (op == 43) { pk0 = v & 255; pk1 = (v >> 8) & 255; }
					else if (op == 44) { pv0 = v & 255; pv1 = (v >> 8) & 255; }
					else if (op == 51) pc += v; else if (op == 52) pf += v;
					else if (op == 48) pa += v * 0.1f; else if (op == 41) ii = (uint16_t)v;
				}
				if (ii < 0 || (size_t)(ii + 1) >= inst.size()) continue;
				uint16_t ib0 = inst[ii].bagNdx, ib1 = inst[ii + 1].bagNdx;
				if (ib1 > ibag.size()) ib1 = (uint16_t)ibag.size();
				Zone gz; bool hg = false;
				for (uint16_t ibi = ib0; ibi < ib1; ibi++) {
					uint16_t ig0 = ibag[ibi].genNdx, ig1 = (ibi + 1 < ibag.size()) ? ibag[ibi + 1].genNdx : (uint16_t)igen.size();
					if (ig1 > igen.size()) ig1 = (uint16_t)igen.size();
					Zone z = hg ? gz : Zone();
					for (uint16_t igi = ig0; igi < ig1; igi++) {
						uint16_t op = igen[igi].oper; int16_t v = igen[igi].amt;
						switch (op) {
							case 0: z.sOff += v; break; case 1: z.eOff += v; break;
							case 2: z.slOff += v; break; case 3: z.elOff += v; break;
							case 4: z.sCrs += v; break; case 12: z.eCrs += v; break;
							case 17: z.pan = v / 1000.0f; break;
							case 34: z.atk = powf(2.0f, v / 1200.0f); break;
							case 36: z.dec = powf(2.0f, v / 1200.0f); break;
							case 37: z.sus = powf(10.0f, -v / 200.0f); break;
							case 38: z.rel = powf(2.0f, v / 1200.0f); break;
							case 43: z.kLo = v & 255; z.kHi = (v >> 8) & 255; break;
							case 44: z.vLo = v & 255; z.vHi = (v >> 8) & 255; break;
							case 45: z.slCrs += v; break; case 48: z.atten += v * 0.1f; break;
							case 50: z.elCrs += v; break; case 51: z.coarse += v; break;
							case 52: z.fine += v; break; case 53: z.smpID = (uint16_t)v; break;
							case 54: z.mode = v & 3; break; case 58: z.root = v; break;
						}
					}
					if (ibi == ib0 && z.smpID < 0) { gz = z; hg = true; continue; }
					if (z.smpID >= 0 && (size_t)z.smpID + 1 < shdr_.size()) {
						if (z.kLo < pk0) z.kLo = pk0; if (z.kHi > pk1) z.kHi = pk1;
						if (z.vLo < pv0) z.vLo = pv0; if (z.vHi > pv1) z.vHi = pv1;
						z.coarse += pc; z.fine += pf; z.atten += pa;
						if (z.kLo <= z.kHi && z.vLo <= z.vHi) pr.zones.push_back(z);
					}
				}
			}
			if (!pr.zones.empty()) presets_.push_back(pr);
		}
		ok_ = !presets_.empty(); Reset(); return ok_;
	}
	void SetRate(int r) { if (r > 0) sr_ = r; }
	void SetGmOnly(bool gm) { gm_only_ = gm; if (gm) { for (int c = 0; c < 16; c++) bank_[c] = (c == 9) ? 128 : 0; } }
	void Reset() {
		memset(v_, 0, sizeof(v_));
		for (int c = 0; c < 16; c++) { bank_[c] = (c == 9) ? 128 : 0; prog_[c] = 0; vol_[c] = 100; expr_[c] = 127; pan_[c] = 64; bend_[c] = 0; }
	}
	void Msg(uint8_t st, uint8_t d1, uint8_t d2) {
		if (!ok_) return;
		uint8_t cmd = st & 0xF0; int ch = st & 15;
		if (cmd == 0x90 && d2 > 0) NoteOn(ch, d1 & 127, d2 & 127);
		else if (cmd == 0x80 || (cmd == 0x90 && d2 == 0)) {
			for (int i = 0; i < 64; i++) if (v_[i].active && v_[i].ch == ch && v_[i].note == (d1 & 127)) v_[i].rel = true;
		} else if (cmd == 0xB0) {
			switch (d1 & 127) {
				case 0: if (ch != 9 && !gm_only_) bank_[ch] = d2 & 127; break;
				case 7: vol_[ch] = d2 & 127; break;
				case 10: pan_[ch] = d2 & 127; break;
				case 11: expr_[ch] = d2 & 127; break;
				case 120: for (int i = 0; i < 64; i++) if (v_[i].ch == ch) v_[i].active = false; break;
				case 121: expr_[ch] = 127; bend_[ch] = 0; break;
				case 123: for (int i = 0; i < 64; i++) if (v_[i].active && v_[i].ch == ch) v_[i].rel = true; break;
			}
		} else if (cmd == 0xC0) prog_[ch] = (ch == 9 && gm_only_) ? 0 : (d1 & 127);
		else if (cmd == 0xE0) bend_[ch] = (((d2 & 127) << 7 | (d1 & 127)) - 8192) / 4096.0f;
	}
	void Mix(int32_t* dst, int frames) {
		if (!ok_ || frames <= 0) return;
		for (int i = 0; i < 64; i++) {
			Voice& vc = v_[i]; if (!vc.active) continue;
			// 多重和音時にソフトリミッター(±26000)で歪んでザラつくのを防ぐため適正ヘッドルーム(0.13f)に設定
			float cg = (vol_[vc.ch] / 127.0f) * (expr_[vc.ch] / 127.0f) * 0.13f;
			double st = vc.step * pow(2.0, bend_[vc.ch] / 12.0);
			for (int f = 0; f < frames; f++) {
				if (vc.rel) vc.stage = 3;
				if (vc.stage == 0) { vc.env += vc.aInc; if (vc.env >= 1.0f) { vc.env = 1.0f; vc.stage = 1; } }
				else if (vc.stage == 1) { vc.env *= vc.dMul; if (vc.env <= vc.sLvl) { vc.env = vc.sLvl; vc.stage = 2; } }
				else if (vc.stage == 3) { vc.env *= vc.rMul; if (vc.env < 0.0005f) { vc.active = false; break; } }
				uint32_t idx = (uint32_t)vc.pos;
				if (idx >= vc.s1) {
					if ((vc.mode == 1 || (vc.mode == 3 && !vc.rel)) && vc.l1 > vc.l0) {
						vc.pos = vc.l0 + fmod(vc.pos - vc.l0, (double)(vc.l1 - vc.l0)); idx = (uint32_t)vc.pos;
					} else { vc.active = false; break; }
				}
				if (vc.mode == 1 && !vc.rel && idx >= vc.l1 && vc.l1 > vc.l0) { vc.pos -= (vc.l1 - vc.l0); idx = (uint32_t)vc.pos; }
				if (idx + 1 >= pcm_.size()) { vc.active = false; break; }
				double fr = vc.pos - idx;
				float s = (pcm_[idx] * (1.0f - (float)fr) + pcm_[idx + 1] * (float)fr) * vc.env * cg;
				dst[f * 2 + 0] += (int32_t)(s * vc.gL); dst[f * 2 + 1] += (int32_t)(s * vc.gR);
				vc.pos += st;
			}
		}
	}
private:
	struct Preset { uint16_t bank, prog; std::vector<Zone> zones; };
	void NoteOn(int ch, int note, int vel) {
		int bk = (ch == 9) ? 128 : (gm_only_ ? 0 : bank_[ch]), pg = (ch == 9 && gm_only_) ? 0 : prog_[ch];
		const Preset *pr = nullptr, *fb = nullptr;
		for (size_t i = 0; i < presets_.size(); i++) {
			if (presets_[i].bank == bk && presets_[i].prog == pg) { pr = &presets_[i]; break; }
			if (presets_[i].bank == (bk == 128 ? 128 : 0) && presets_[i].prog == pg) fb = &presets_[i];
		}
		if (!pr) pr = fb ? fb : (presets_.empty() ? nullptr : &presets_[0]);
		if (!pr) return;
		for (size_t zi = 0; zi < pr->zones.size(); zi++) {
			const Zone& z = pr->zones[zi];
			if (note < z.kLo || note > z.kHi || vel < z.vLo || vel > z.vHi) continue;
			const sfSmpl& sm = shdr_[z.smpID]; if (sm.type & 0x8000) continue;
			int sl = -1; for (int i = 0; i < 64; i++) if (!v_[i].active) { sl = i; break; }
			if (sl < 0) sl = (note + ch) & 63;
			Voice& vc = v_[sl];
			vc.s0 = sm.start + z.sOff + z.sCrs * 32768; vc.s1 = sm.end + z.eOff + z.eCrs * 32768;
			vc.l0 = sm.startloop + z.slOff + z.slCrs * 32768; vc.l1 = sm.endloop + z.elOff + z.elCrs * 32768;
			if (vc.s1 > pcm_.size()) vc.s1 = (uint32_t)pcm_.size();
			if (vc.s0 >= vc.s1) continue;
			vc.active = true; vc.rel = false; vc.ch = ch; vc.note = note; vc.mode = z.mode; vc.pos = vc.s0;
			int rt = (z.root >= 0) ? z.root : sm.pitch;
			vc.step = ((double)sm.rate / sr_) * pow(2.0, ((note - rt + z.coarse) + (z.fine + sm.corr) / 100.0) / 12.0);
			float ag = powf(10.0f, -z.atten / 20.0f) * (vel / 127.0f);
			float pn = (pan_[ch] - 64.0f) / 64.0f + z.pan; if (pn < -1) pn = -1; else if (pn > 1) pn = 1;
			vc.gL = ag * sqrtf(0.5f * (1.0f - pn)); vc.gR = ag * sqrtf(0.5f * (1.0f + pn));
			vc.env = 0; vc.stage = 0;
			vc.aInc = 1.0f / ((z.atk < 0.002f ? 0.002f : z.atk) * sr_);
			vc.dMul = powf(0.01f, 1.0f / ((z.dec < 0.01f ? 0.01f : z.dec) * sr_));
			vc.sLvl = z.sus < 0.001f ? 0.001f : (z.sus > 1.0f ? 1.0f : z.sus);
			vc.rMul = powf(0.001f, 1.0f / ((z.rel < 0.01f ? 0.01f : z.rel) * sr_));
		}
	}
	bool ok_, gm_only_; int sr_; std::vector<int16_t> pcm_; std::vector<sfSmpl> shdr_; std::vector<Preset> presets_;
	Voice v_[64]; int bank_[16], prog_[16], vol_[16], expr_[16], pan_[16]; float bend_[16];
};
class NullRep : public MT32Emu::ReportHandler { public: void showLCDMessage(const char*) {} };
}

struct XM6MidiSynth::Impl {
	int mode, rate, mlen, mexp; bool mt_ok, sf_ok, syx; uint8_t rs, mb[4];
	MT32Emu::Synth* mt; MT32Emu::DefaultMidiStreamParser* parser; NullRep rep; MT32Emu::FileStream *cs, *ps;
	const MT32Emu::ROMImage *cr, *pr; SF2Synth sf; double ph; int16_t prv[2]; float lp[2]; std::vector<MT32Emu::Bit16s> mt_buf;
	Impl() : mode(0), rate(44100), mlen(0), mexp(0), mt_ok(false), sf_ok(false), syx(false),
		rs(0), mt(nullptr), parser(nullptr), cs(nullptr), ps(nullptr), cr(nullptr), pr(nullptr), ph(0) {
		prv[0] = prv[1] = 0; lp[0] = lp[1] = 0.0f; memset(mb, 0, 4);
	}
};
XM6MidiSynth::XM6MidiSynth() : impl_(new Impl()) {}
XM6MidiSynth::~XM6MidiSynth() { Cleanup(); delete impl_; }
void XM6MidiSynth::SetOutputRate(int r) { if (r > 0) { impl_->rate = r; impl_->sf.SetRate(r); } }
void XM6MidiSynth::SetMode(int m) { impl_->mode = m; impl_->sf.SetGmOnly(m == 2); }
void XM6MidiSynth::Reset() {
	impl_->rs = 0; impl_->mlen = impl_->mexp = 0; impl_->syx = false;
	impl_->prv[0] = impl_->prv[1] = 0; impl_->lp[0] = impl_->lp[1] = 0.0f; impl_->ph = 0;
	impl_->sf.Reset(); impl_->sf.SetGmOnly(impl_->mode == 2);
	if (impl_->mt_ok && impl_->parser) {
		for (int ch = 0; ch < 16; ch++) {
			uint8_t msg[9] = { (uint8_t)(0xB0 | ch), 120, 0, (uint8_t)(0xB0 | ch), 123, 0, (uint8_t)(0xB0 | ch), 121, 0 };
			impl_->parser->parseStream(msg, sizeof(msg));
		}
	}
}
void XM6MidiSynth::Init(const char* rom_dir, int out_rate) {
	Cleanup(); impl_->rate = out_rate > 0 ? out_rate : 44100; impl_->sf.SetRate(impl_->rate);
	if (!rom_dir || !rom_dir[0]) return;
	std::string base = rom_dir;
	while (base.size() > 1 && (base.back() == '/' || base.back() == '\\')) base.pop_back();
	size_t ppos = base.find_last_of("/\\");
	std::string common_mdir = (ppos != std::string::npos && ppos > 0) ? (base.substr(0, ppos) + "/MIDI") : "";
	std::string mdir = base + "/MIDI";
	std::string cp = mdir + "/MT32_CONTROL.ROM", pp = mdir + "/MT32_PCM.ROM";
	if (!fexists(cp)) cp = base + "/MT32_CONTROL.ROM";
	if (!fexists(pp)) pp = base + "/MT32_PCM.ROM";
	if (!fexists(cp) && !common_mdir.empty()) cp = common_mdir + "/MT32_CONTROL.ROM";
	if (!fexists(pp) && !common_mdir.empty()) pp = common_mdir + "/MT32_PCM.ROM";
	if (fexists(cp) && fexists(pp)) {
		impl_->cs = new MT32Emu::FileStream(); impl_->ps = new MT32Emu::FileStream();
		if (impl_->cs->open(cp.c_str()) && impl_->ps->open(pp.c_str())) {
			impl_->cr = MT32Emu::ROMImage::makeROMImage(impl_->cs);
			impl_->pr = MT32Emu::ROMImage::makeROMImage(impl_->ps);
			if (impl_->cr && impl_->pr) {
				impl_->mt = new MT32Emu::Synth(&impl_->rep);
				if (impl_->mt->open(*impl_->cr, *impl_->pr)) { impl_->parser = new MT32Emu::DefaultMidiStreamParser(*impl_->mt); impl_->mt_ok = true; }
			}
		}
	}
	std::string sp = find_sf2(mdir);
	if (sp.empty()) sp = find_sf2(base);
	if (sp.empty() && !common_mdir.empty()) sp = find_sf2(common_mdir);
	if (!sp.empty()) { impl_->sf_ok = impl_->sf.Load(sp); impl_->sf.SetRate(impl_->rate); impl_->sf.SetGmOnly(impl_->mode == 2); }
}
void XM6MidiSynth::Cleanup() {
	delete impl_->parser; impl_->parser = nullptr; if (impl_->mt) { impl_->mt->close(); delete impl_->mt; impl_->mt = nullptr; }
	if (impl_->cr) { MT32Emu::ROMImage::freeROMImage(impl_->cr); impl_->cr = nullptr; }
	if (impl_->pr) { MT32Emu::ROMImage::freeROMImage(impl_->pr); impl_->pr = nullptr; }
	delete impl_->cs; impl_->cs = nullptr; delete impl_->ps; impl_->ps = nullptr;
	impl_->mt_ok = impl_->sf_ok = false;
}
void XM6MidiSynth::SendByte(uint8_t d) {
	if (impl_->mode == 0) return;
	if (impl_->mode == 1 && impl_->mt_ok && impl_->parser) { impl_->parser->parseStream(&d, 1); return; }
	if ((impl_->mode != 2 && impl_->mode != 3) || !impl_->sf_ok || d >= 0xF8) return;
	if (d == 0xF0) { impl_->syx = true; impl_->mlen = 0; return; }
	if (d == 0xF7) { impl_->syx = false; impl_->mlen = 0; return; }
	if (impl_->syx) return;
	auto elen = [](uint8_t s) { uint8_t c = s & 0xF0; return (c == 0xC0 || c == 0xD0) ? 2 : ((c >= 0x80 && c <= 0xE0) ? 3 : 0); };
	if (d & 0x80) {
		if (d >= 0xF0) { impl_->rs = 0; impl_->mlen = 0; return; }
		impl_->rs = d; impl_->mb[0] = d; impl_->mlen = 1; impl_->mexp = elen(d); return;
	}
	if (impl_->mlen == 0 && impl_->rs) { impl_->mb[0] = impl_->rs; impl_->mlen = 1; impl_->mexp = elen(impl_->rs); }
	if (impl_->mlen > 0 && impl_->mlen < 4) {
		impl_->mb[impl_->mlen++] = d;
		if (impl_->mlen >= impl_->mexp) { impl_->sf.Msg(impl_->mb[0], impl_->mb[1], impl_->mexp >= 3 ? impl_->mb[2] : 0); impl_->mlen = 0; }
	}
}
void XM6MidiSynth::MixAudio(int32_t* dst, int frames) {
	if (!dst || frames <= 0 || impl_->mode == 0) return;
	if (impl_->mode == 1 && impl_->mt_ok && impl_->mt) {
		const double out_sr = (impl_->rate > 0) ? (double)impl_->rate : 44100.0;
		const double step = 32000.0 / out_sr;
		double end_p = impl_->ph + (double)frames * step;
		int need = (int)end_p;
		size_t req_sz = (size_t)(need + 2) * 2;
		if (impl_->mt_buf.size() < req_sz) impl_->mt_buf.resize(req_sz);
		MT32Emu::Bit16s* src = impl_->mt_buf.data();
		src[0] = impl_->prv[0]; src[1] = impl_->prv[1];
		if (need > 0) impl_->mt->render(src + 2, (unsigned int)need);
		double p = impl_->ph;
		for (int i = 0; i < frames; i++) {
			int idx = (int)p; if (idx > need) idx = need;
			double fr = p - (double)idx;
			float raw_l = (float)(src[idx * 2 + 0] * (1.0 - fr) + src[(idx + 1) * 2 + 0] * fr) * (2.0f / 7.0f);
			float raw_r = (float)(src[idx * 2 + 1] * (1.0 - fr) + src[(idx + 1) * 2 + 1] * fr) * (2.0f / 7.0f);
			impl_->lp[0] += 0.65f * (raw_l - impl_->lp[0]);
			impl_->lp[1] += 0.65f * (raw_r - impl_->lp[1]);
			dst[i * 2 + 0] += (int32_t)impl_->lp[0];
			dst[i * 2 + 1] += (int32_t)impl_->lp[1];
			p += step;
		}
		impl_->prv[0] = src[need * 2 + 0]; impl_->prv[1] = src[need * 2 + 1];
		impl_->ph = end_p - (double)need;
	} else if ((impl_->mode == 2 || impl_->mode == 3) && impl_->sf_ok) {
		size_t req_sz = (size_t)frames * 2;
		if (impl_->mt_buf.size() < req_sz * 2) impl_->mt_buf.resize(req_sz * 2);
		int32_t* tmp = (int32_t*)impl_->mt_buf.data();
		memset(tmp, 0, req_sz * sizeof(int32_t));
		impl_->sf.Mix(tmp, frames);
		for (int i = 0; i < frames; i++) {
			impl_->lp[0] += 0.72f * ((float)tmp[i * 2 + 0] - impl_->lp[0]);
			impl_->lp[1] += 0.72f * ((float)tmp[i * 2 + 1] - impl_->lp[1]);
			dst[i * 2 + 0] += (int32_t)impl_->lp[0];
			dst[i * 2 + 1] += (int32_t)impl_->lp[1];
		}
	}
}
