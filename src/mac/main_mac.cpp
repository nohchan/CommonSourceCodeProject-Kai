#define SDL_MAIN_HANDLED
#include <SDL.h>
#include <dlfcn.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>
#include <string>
#include <algorithm>
#include "emu.h"
#include "Android/osd.h"

EMU* emu = NULL;
char documentDir[_MAX_PATH], emulatorDir[_MAX_PATH], applicationDir[_MAX_PATH], configPath[_MAX_PATH];
bool resetFlag = false;
static std::string fd_name[4], hdd_name[2], cd_name, tape_name, cart_name[2], qd_name;
static std::string base_name(const std::string& p) {
    size_t pos = p.find_last_of("/\\");
    return (pos == std::string::npos) ? p : p.substr(pos + 1);
}


// =========================================================================
// ファイルパスから拡張子を取得し、大文字・小文字を区別しないよう小文字正規化する
// 【仕様・修正理由】
// ・全機種共通のドラッグ＆ドロップ（D&D）判定および保存ダイアログ拡張子補完で、
//   ".XDF" / ".D88" / ".HDF" / ".ROM" 等の大文字・混在拡張子を小文字へ統一する。
// ・".D88.GZ" や ".xdf.gz" のような gzip 圧縮二重拡張子の場合は、末尾の ".gz" を
//   取り除いた本来のメディア拡張子（".d88" / ".xdf" 等）を返すことで、
//   fileio.cpp の自動展開機能と連携して正しくメディア種別を判定できるようにする。
// =========================================================================
static std::string get_ext_lower(const char* p) {
    if (!p) return "";
    std::string path(p);
    // パス区切り以降のファイル名部分のみを対象にする（ディレクトリ名中のドット誤認防止）
    size_t slash = path.find_last_of("/\\");
    std::string fname = (slash == std::string::npos) ? path : path.substr(slash + 1);
    size_t dot = fname.find_last_of('.');
    if (dot == std::string::npos) return "";
    std::string e = fname.substr(dot);
    std::transform(e.begin(), e.end(), e.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    if (e == ".gz" && dot > 0) {
        std::string inner = fname.substr(0, dot);
        size_t dot2 = inner.find_last_of('.');
        if (dot2 != std::string::npos) {
            e = inner.substr(dot2);
            std::transform(e.begin(), e.end(), e.begin(), [](unsigned char c) { return (char)std::tolower(c); });
        }
    }
    return e;
}

static std::string g_last_media_dir;
static std::string g_last_fd_dir;
static std::string g_last_tape_dir;

static std::string get_parent_dir(const std::string& p) {
    size_t pos = p.find_last_of("/\\");
    return (pos != std::string::npos && pos > 0) ? p.substr(0, pos) : "";
}

static std::string get_media_fixed_dir(const char* sub_dir) {
    std::string base = get_application_path();
    while (!base.empty() && base.back() == '/') base.pop_back();
    std::string target = base + "/" + sub_dir;
    mkdir(target.c_str(), 0755);
    return (access(target.c_str(), F_OK) == 0) ? target : base;
}

static std::string open_mac_file_dialog(const char* title, const char* def_dir = nullptr) {
    std::string dir = def_dir ? def_dir : (!g_last_media_dir.empty() ? g_last_media_dir : get_application_path());
    while (dir.size() > 1 && dir.back() == '/') dir.pop_back();
    char cmd[2048], buf[1024] = {0};
    snprintf(cmd, sizeof(cmd), "%s/mac_file_dialog.sh \"%s\" \"%s\"", getenv("HOME"), title, dir.c_str());
    FILE* fp = popen(cmd, "r");
    if (!fp) return "";
    if (fgets(buf, sizeof(buf), fp)) {
        size_t l = strlen(buf);
        while (l > 0 && (buf[l - 1] == '\n' || buf[l - 1] == '\r')) buf[--l] = '\0';
    }
    pclose(fp);
    if (buf[0]) {
        std::string chosen(buf);
        size_t pos = chosen.find_last_of("/\\");
        if (pos != std::string::npos && pos > 0) g_last_media_dir = chosen.substr(0, pos);
    }
    return buf;
}

static int sdl_to_vk(SDL_Keycode sym, SDL_Scancode sc = SDL_SCANCODE_UNKNOWN, bool* ext = nullptr) {
    if (ext) *ext = false;
    // JIS物理スキャンコード優先マッピング (Apple JISキーボード実測値)
    if (sc == SDL_SCANCODE_EQUALS) return VK_OEM_7;          // JIS ^ / ~ (0xDE -> X68k 0x0D)
    if (sc == SDL_SCANCODE_INTERNATIONAL3) return VK_OEM_5;  // JIS ¥ / | (0xDC -> X68k 0x0E)
    if (sc == SDL_SCANCODE_LEFTBRACKET) return VK_OEM_3;     // JIS @ / ` (0xC0 -> X68k 0x1B)
    if (sc == SDL_SCANCODE_RIGHTBRACKET) return VK_OEM_4;    // JIS [ / { (0xDB -> X68k 0x1C)
    if (sc == SDL_SCANCODE_BACKSLASH || sc == SDL_SCANCODE_NONUSHASH) return VK_OEM_6; // JIS ] / } (0xDD -> X68k 0x29)
    if (sc == SDL_SCANCODE_INTERNATIONAL1) return 0xE2;      // JIS ろ / _ (0xE2 -> X68k 0x34)
    if (sc == SDL_SCANCODE_LANG1) return 0x15;               // JIS かな
    if (sc == SDL_SCANCODE_LANG2) return 0x19;               // JIS 英数 (全角)
    if (sym >= SDLK_a && sym <= SDLK_z) return 'A' + (sym - SDLK_a);
    if (sym >= SDLK_0 && sym <= SDLK_9) return '0' + (sym - SDLK_0);
    // Apple JIS テンキー付きキーボード(MB110J/A)対応: SDL_Scancode でテンキー入力を確実に捕捉する
    if (sc >= SDL_SCANCODE_KP_1 && sc <= SDL_SCANCODE_KP_9) return VK_NUMPAD1 + (sc - SDL_SCANCODE_KP_1);
    if (sc == SDL_SCANCODE_KP_0) return VK_NUMPAD0;
    if (sc == SDL_SCANCODE_KP_ENTER) { if (ext) *ext = true; return VK_RETURN; }
    if (sc == SDL_SCANCODE_KP_EQUALS) return 0x92;
    if (sc == SDL_SCANCODE_KP_COMMA) return 0x93;
    if (sc == SDL_SCANCODE_KP_PERIOD) return VK_DECIMAL;
    if (sc == SDL_SCANCODE_KP_PLUS) return VK_ADD;
    if (sc == SDL_SCANCODE_KP_MINUS) return VK_SUBTRACT;
    if (sc == SDL_SCANCODE_KP_MULTIPLY) return VK_MULTIPLY;
    if (sc == SDL_SCANCODE_KP_DIVIDE) { if (ext) *ext = true; return VK_DIVIDE; }
    if (sym >= SDLK_KP_0 && sym <= SDLK_KP_9) return VK_NUMPAD0 + (sym - SDLK_KP_0);
    if (sym >= SDLK_F1 && sym <= SDLK_F10) return VK_F1 + (sym - SDLK_F1);
    switch (sym) {
        case SDLK_F11: return VK_PAUSE;
        case SDLK_F12: case SDLK_F15: return VK_F12;
        case SDLK_F13: return 0x7C;
        case SDLK_F14: return 0x7D;
        case SDLK_PAUSE: return VK_PAUSE;
        case SDLK_PRINTSCREEN: return VK_SNAPSHOT;
        case SDLK_NUMLOCKCLEAR: return VK_NUMLOCK;
        case SDLK_KP_ENTER: if (ext) *ext = true; return VK_RETURN;
        case SDLK_KP_EQUALS: return 0x92;
        case SDLK_KP_PERIOD: return VK_DECIMAL;
        case SDLK_KP_PLUS: return VK_ADD;
        case SDLK_KP_MINUS: return VK_SUBTRACT;
        case SDLK_KP_MULTIPLY: return VK_MULTIPLY;
        case SDLK_KP_DIVIDE: if (ext) *ext = true; return VK_DIVIDE;
        case SDLK_RETURN: return VK_RETURN;
        case SDLK_ESCAPE: return VK_ESCAPE;
        case SDLK_BACKSPACE: return VK_BACK;
        case SDLK_TAB: return VK_TAB;
        case SDLK_SPACE: return VK_SPACE;
        case SDLK_UP: if (ext) *ext = true; return VK_UP;
        case SDLK_DOWN: if (ext) *ext = true; return VK_DOWN;
        case SDLK_LEFT: if (ext) *ext = true; return VK_LEFT;
        case SDLK_RIGHT: if (ext) *ext = true; return VK_RIGHT;
        case SDLK_INSERT: if (ext) *ext = true; return VK_INSERT;
        case SDLK_DELETE: if (ext) *ext = true; return VK_DELETE;
        case SDLK_HOME: if (ext) *ext = true; return VK_HOME;
        case SDLK_END: if (ext) *ext = true; return VK_END;
        case SDLK_PAGEUP: if (ext) *ext = true; return VK_PRIOR;
        case SDLK_PAGEDOWN: if (ext) *ext = true; return VK_NEXT;
        case SDLK_LSHIFT: case SDLK_RSHIFT: return VK_SHIFT;
        case SDLK_LCTRL: return VK_CONTROL;
        case SDLK_RCTRL: if (ext) *ext = true; return VK_CONTROL;
        case SDLK_LALT: return VK_MENU;
        case SDLK_RALT: if (ext) *ext = true; return 0xA5;
        case SDLK_CAPSLOCK: return VK_CAPITAL;
        case SDLK_MINUS: return VK_OEM_MINUS;
        case SDLK_EQUALS: return VK_OEM_7;
        case SDLK_COMMA: return VK_OEM_COMMA;
        case SDLK_PERIOD: return VK_OEM_PERIOD;
        case SDLK_SLASH: return VK_OEM_2;
        case SDLK_SEMICOLON: return VK_OEM_PLUS;
        case SDLK_COLON: return VK_OEM_1;
        case SDLK_AT: return VK_OEM_3;
        case SDLK_CARET: return VK_OEM_7;
        case SDLK_UNDERSCORE: return 0xE2;
        case SDLK_QUOTE: return VK_OEM_1;
        case SDLK_BACKQUOTE: return VK_OEM_3;
        case SDLK_LEFTBRACKET: return VK_OEM_4;
        case SDLK_BACKSLASH: return VK_OEM_5;
        case SDLK_RIGHTBRACKET: return VK_OEM_6;
        default: return 0;
    }
}


#include <map>
#include <deque>

struct KanaStroke { int vk; bool shift; };
static bool g_romaji_mode = false;
static bool g_kana_locked = false;
static std::string g_romaji_buf;

struct QueuedKey { int vk; bool shift; int hold_frames; };
static std::deque<QueuedKey> g_key_queue;

static void send_vk_tap(EMU* emu, int vk, bool shift) {
    (void)emu;
    g_key_queue.push_back({vk, shift, 2});
}

static const std::map<std::string, std::vector<KanaStroke>>& get_romaji_table_jis() {
    static const std::map<std::string, std::vector<KanaStroke>> tbl = {
        {"A",{{0x33,false}}},{"I",{{0x45,false}}},{"U",{{0x34,false}}},{"E",{{0x35,false}}},{"O",{{0x36,false}}},
        {"KA",{{0x54,false}}},{"KI",{{0x47,false}}},{"KU",{{0x48,false}}},{"KE",{{0xBA,false}}},{"KO",{{0x42,false}}},
        {"SA",{{0x58,false}}},{"SHI",{{0x44,false}}},{"SI",{{0x44,false}}},{"SU",{{0x52,false}}},{"SE",{{0x50,false}}},{"SO",{{0x43,false}}},
        {"TA",{{0x51,false}}},{"CHI",{{0x41,false}}},{"TI",{{0x41,false}}},{"TSU",{{0x5A,false}}},{"TU",{{0x5A,false}}},{"TE",{{0x57,false}}},{"TO",{{0x53,false}}},
        {"NA",{{0x55,false}}},{"NI",{{0x49,false}}},{"NU",{{0x31,false}}},{"NE",{{0xBC,false}}},{"NO",{{0x4B,false}}},
        {"HA",{{0x46,false}}},{"HI",{{0x56,false}}},{"FU",{{0x32,false}}},{"HU",{{0x32,false}}},{"HE",{{0xDE,false}}},{"HO",{{0xBD,false}}},
        {"MA",{{0x4A,false}}},{"MI",{{0x4E,false}}},{"MU",{{0xDD,false}}},{"ME",{{0xBF,false}}},{"MO",{{0x4D,false}}},
        {"YA",{{0x37,false}}},{"YU",{{0x38,false}}},{"YO",{{0x39,false}}},
        {"RA",{{0x4F,false}}},{"RI",{{0x4C,false}}},{"RU",{{0xBE,false}}},{"RE",{{0xBB,false}}},{"RO",{{0xE2,false}}},
        {"WA",{{0x30,false}}},{"WO",{{0x30,true}}},{"NN",{{0x59,false}}},{"N'",{{0x59,false}}},{"-",{{0xDC,false}}},
        {"GA",{{0x54,false},{0xC0,false}}},{"GI",{{0x47,false},{0xC0,false}}},{"GU",{{0x48,false},{0xC0,false}}},{"GE",{{0xBA,false},{0xC0,false}}},{"GO",{{0x42,false},{0xC0,false}}},
        {"ZA",{{0x58,false},{0xC0,false}}},{"JI",{{0x44,false},{0xC0,false}}},{"ZI",{{0x44,false},{0xC0,false}}},{"ZU",{{0x52,false},{0xC0,false}}},{"ZE",{{0x50,false},{0xC0,false}}},{"ZO",{{0x43,false},{0xC0,false}}},
        {"DA",{{0x51,false},{0xC0,false}}},{"DI",{{0x41,false},{0xC0,false}}},{"DU",{{0x5A,false},{0xC0,false}}},{"DE",{{0x57,false},{0xC0,false}}},{"DO",{{0x53,false},{0xC0,false}}},
        {"BA",{{0x46,false},{0xC0,false}}},{"BI",{{0x56,false},{0xC0,false}}},{"BU",{{0x32,false},{0xC0,false}}},{"BE",{{0xDE,false},{0xC0,false}}},{"BO",{{0xBD,false},{0xC0,false}}},
        {"PA",{{0x46,false},{0xDB,false}}},{"PI",{{0x56,false},{0xDB,false}}},{"PU",{{0x32,false},{0xDB,false}}},{"PE",{{0xDE,false},{0xDB,false}}},{"PO",{{0xBD,false},{0xDB,false}}},
        {"VU",{{0x34,false},{0xC0,false}}},
        {"KYA",{{0x47,false},{0x37,true}}},{"KYU",{{0x47,false},{0x38,true}}},{"KYO",{{0x47,false},{0x39,true}}},
        {"SHA",{{0x44,false},{0x37,true}}},{"SHU",{{0x44,false},{0x38,true}}},{"SHO",{{0x44,false},{0x39,true}}},
        {"SYA",{{0x44,false},{0x37,true}}},{"SYU",{{0x44,false},{0x38,true}}},{"SYO",{{0x44,false},{0x39,true}}},
        {"CHA",{{0x41,false},{0x37,true}}},{"CHU",{{0x41,false},{0x38,true}}},{"CHO",{{0x41,false},{0x39,true}}},
        {"TYA",{{0x41,false},{0x37,true}}},{"TYU",{{0x41,false},{0x38,true}}},{"TYO",{{0x41,false},{0x39,true}}},
        {"NYA",{{0x49,false},{0x37,true}}},{"NYU",{{0x49,false},{0x38,true}}},{"NYO",{{0x49,false},{0x39,true}}},
        {"HYA",{{0x56,false},{0x37,true}}},{"HYU",{{0x56,false},{0x38,true}}},{"HYO",{{0x56,false},{0x39,true}}},
        {"MYA",{{0x4E,false},{0x37,true}}},{"MYU",{{0x4E,false},{0x38,true}}},{"MYO",{{0x4E,false},{0x39,true}}},
        {"RYA",{{0x4C,false},{0x37,true}}},{"RYU",{{0x4C,false},{0x38,true}}},{"RYO",{{0x4C,false},{0x39,true}}},
        {"GYA",{{0x47,false},{0xC0,false},{0x37,true}}},{"GYU",{{0x47,false},{0xC0,false},{0x38,true}}},{"GYO",{{0x47,false},{0xC0,false},{0x39,true}}},
        {"JA",{{0x44,false},{0xC0,false},{0x37,true}}},{"JU",{{0x44,false},{0xC0,false},{0x38,true}}},{"JO",{{0x44,false},{0xC0,false},{0x39,true}}},
        {"JYA",{{0x44,false},{0xC0,false},{0x37,true}}},{"JYU",{{0x44,false},{0xC0,false},{0x38,true}}},{"JYO",{{0x44,false},{0xC0,false},{0x39,true}}},
        {"ZYA",{{0x44,false},{0xC0,false},{0x37,true}}},{"ZYU",{{0x44,false},{0xC0,false},{0x38,true}}},{"ZYO",{{0x44,false},{0xC0,false},{0x39,true}}},
        {"DYA",{{0x41,false},{0xC0,false},{0x37,true}}},{"DYU",{{0x41,false},{0xC0,false},{0x38,true}}},{"DYO",{{0x41,false},{0xC0,false},{0x39,true}}},
        {"BYA",{{0x56,false},{0xC0,false},{0x37,true}}},{"BYU",{{0x56,false},{0xC0,false},{0x38,true}}},{"BYO",{{0x56,false},{0xC0,false},{0x39,true}}},
        {"PYA",{{0x56,false},{0xDB,false},{0x37,true}}},{"PYU",{{0x56,false},{0xDB,false},{0x38,true}}},{"PYO",{{0x56,false},{0xDB,false},{0x39,true}}},
        {"FA",{{0x32,false},{0x33,true}}},{"FI",{{0x32,false},{0x45,true}}},{"FE",{{0x32,false},{0x35,true}}},{"FO",{{0x32,false},{0x36,true}}},
        {"WI",{{0x34,false},{0x45,true}}},{"WE",{{0x34,false},{0x35,true}}},
        {"XA",{{0x33,true}}},{"XI",{{0x45,true}}},{"XU",{{0x34,true}}},{"XE",{{0x35,true}}},{"XO",{{0x36,true}}},
        {"LA",{{0x33,true}}},{"LI",{{0x45,true}}},{"LU",{{0x34,true}}},{"LE",{{0x35,true}}},{"LO",{{0x36,true}}},
        {"XTSU",{{0x5A,true}}},{"LTSU",{{0x5A,true}}},{"XTU",{{0x5A,true}}},{"LTU",{{0x5A,true}}},
        {"XYA",{{0x37,true}}},{"XYU",{{0x38,true}}},{"XYO",{{0x39,true}}},
        {"LYA",{{0x37,true}}},{"LYU",{{0x38,true}}},{"LYO",{{0x39,true}}}
    };
    return tbl;
}

// =========================================================================
// ローマ字→かな変換テーブル取得（JISかな配列ベース）
// 【仕様・修正理由】
// ・以前は X68000 以外の全機種に X1 50音配列テーブルを返していたため、
//   PC-9801RA や PC-88 / FM-7 / MSX 等でローマ字入力すると誤った文字（変なカナ）になっていた。
// ・USE_AUTO_KEY 搭載機種では EMU::key_char()（全機種共通エンジン）を優先使用し、
//   X68000 等の USE_AUTO_KEY 非搭載機種では JISかな配列テーブルを使用する。
// =========================================================================
// =========================================================================
// 機種別キー配列判定（X1系のみ50音配列、PC-9801/X68000/PC-88/FM-7/MSX等はJISかな配列）
// 【仕様・修正理由】
// ・X1系以外はJISかな配列のため、X1のみ50音テーブル、その他全機種はJISかなテーブルを返す。
// =========================================================================
static inline bool is_x1_50on_machine() { return (strncmp(CONFIG_NAME, "x1", 2) == 0); }
static const std::map<std::string, std::vector<KanaStroke>>& get_romaji_table() {
    if (!is_x1_50on_machine()) return get_romaji_table_jis();
    static const std::map<std::string, std::vector<KanaStroke>> tbl = {
        {"A", {{0x31,false}}},
        {"I", {{0x32,false}}},
        {"U", {{0x33,false}}},
        {"E", {{0x34,false}}},
        {"O", {{0x35,false}}},
        {"KA", {{0x51,false}}},
        {"KI", {{0x57,false}}},
        {"KU", {{0x45,false}}},
        {"KE", {{0x52,false}}},
        {"KO", {{0x54,false}}},
        {"SA", {{0x41,false}}},
        {"SHI", {{0x53,false}}},
        {"SI", {{0x53,false}}},
        {"SU", {{0x44,false}}},
        {"SE", {{0x46,false}}},
        {"SO", {{0x47,false}}},
        {"TA", {{0x5A,false}}},
        {"CHI", {{0x58,false}}},
        {"TI", {{0x58,false}}},
        {"TSU", {{0x43,false}}},
        {"TU", {{0x43,false}}},
        {"TE", {{0x56,false}}},
        {"TO", {{0x42,false}}},
        {"NA", {{0x36,false}}},
        {"NI", {{0x37,false}}},
        {"NU", {{0x38,false}}},
        {"NE", {{0x39,false}}},
        {"NO", {{0x30,false}}},
        {"HA", {{0x59,false}}},
        {"HI", {{0x55,false}}},
        {"FU", {{0x49,false}}},
        {"HU", {{0x49,false}}},
        {"HE", {{0x4F,false}}},
        {"HO", {{0x50,false}}},
        {"MA", {{0x48,false}}},
        {"MI", {{0x4A,false}}},
        {"MU", {{0x4B,false}}},
        {"ME", {{0x4C,false}}},
        {"MO", {{0xBB,false}}},
        {"YA", {{0x4E,false}}},
        {"YU", {{0x4D,false}}},
        {"YO", {{0xBC,false}}},
        {"RA", {{0xBD,false}}},
        {"RI", {{0xDE,false}}},
        {"RU", {{0xDC,false}}},
        {"RE", {{0xC0,false}}},
        {"RO", {{0xDB,false}}},
        {"WA", {{0xBE,false}}},
        {"WO", {{0xBF,false}}},
        {"NN", {{0xE2,false}}},
        {"N'", {{0xE2,false}}},
        {"-", {{0xBA,true}}},
        {"GA", {{0x51,false},{0xBA,false}}},
        {"GI", {{0x57,false},{0xBA,false}}},
        {"GU", {{0x45,false},{0xBA,false}}},
        {"GE", {{0x52,false},{0xBA,false}}},
        {"GO", {{0x54,false},{0xBA,false}}},
        {"ZA", {{0x41,false},{0xBA,false}}},
        {"JI", {{0x53,false},{0xBA,false}}},
        {"ZI", {{0x53,false},{0xBA,false}}},
        {"ZU", {{0x44,false},{0xBA,false}}},
        {"ZE", {{0x46,false},{0xBA,false}}},
        {"ZO", {{0x47,false},{0xBA,false}}},
        {"DA", {{0x5A,false},{0xBA,false}}},
        {"DI", {{0x58,false},{0xBA,false}}},
        {"DU", {{0x43,false},{0xBA,false}}},
        {"DE", {{0x56,false},{0xBA,false}}},
        {"DO", {{0x42,false},{0xBA,false}}},
        {"BA", {{0x59,false},{0xBA,false}}},
        {"BI", {{0x55,false},{0xBA,false}}},
        {"BU", {{0x49,false},{0xBA,false}}},
        {"BE", {{0x4F,false},{0xBA,false}}},
        {"BO", {{0x50,false},{0xBA,false}}},
        {"PA", {{0x59,false},{0xDD,false}}},
        {"PI", {{0x55,false},{0xDD,false}}},
        {"PU", {{0x49,false},{0xDD,false}}},
        {"PE", {{0x4F,false},{0xDD,false}}},
        {"PO", {{0x50,false},{0xDD,false}}},
        {"VU", {{0x33,false},{0xBA,false}}},
        {"KYA", {{0x57,false},{0x4E,true}}},
        {"KYU", {{0x57,false},{0x4D,true}}},
        {"KYO", {{0x57,false},{0xBC,true}}},
        {"SHA", {{0x53,false},{0x4E,true}}},
        {"SHU", {{0x53,false},{0x4D,true}}},
        {"SHO", {{0x53,false},{0xBC,true}}},
        {"SYA", {{0x53,false},{0x4E,true}}},
        {"SYU", {{0x53,false},{0x4D,true}}},
        {"SYO", {{0x53,false},{0xBC,true}}},
        {"CHA", {{0x58,false},{0x4E,true}}},
        {"CHU", {{0x58,false},{0x4D,true}}},
        {"CHO", {{0x58,false},{0xBC,true}}},
        {"TYA", {{0x58,false},{0x4E,true}}},
        {"TYU", {{0x58,false},{0x4D,true}}},
        {"TYO", {{0x58,false},{0xBC,true}}},
        {"NYA", {{0x37,false},{0x4E,true}}},
        {"NYU", {{0x37,false},{0x4D,true}}},
        {"NYO", {{0x37,false},{0xBC,true}}},
        {"HYA", {{0x55,false},{0x4E,true}}},
        {"HYU", {{0x55,false},{0x4D,true}}},
        {"HYO", {{0x55,false},{0xBC,true}}},
        {"MYA", {{0x4A,false},{0x4E,true}}},
        {"MYU", {{0x4A,false},{0x4D,true}}},
        {"MYO", {{0x4A,false},{0xBC,true}}},
        {"RYA", {{0xDE,false},{0x4E,true}}},
        {"RYU", {{0xDE,false},{0x4D,true}}},
        {"RYO", {{0xDE,false},{0xBC,true}}},
        {"GYA", {{0x57,false},{0xBA,false},{0x4E,true}}},
        {"GYU", {{0x57,false},{0xBA,false},{0x4D,true}}},
        {"GYO", {{0x57,false},{0xBA,false},{0xBC,true}}},
        {"JA", {{0x53,false},{0xBA,false},{0x4E,true}}},
        {"JU", {{0x53,false},{0xBA,false},{0x4D,true}}},
        {"JO", {{0x53,false},{0xBA,false},{0xBC,true}}},
        {"JYA", {{0x53,false},{0xBA,false},{0x4E,true}}},
        {"JYU", {{0x53,false},{0xBA,false},{0x4D,true}}},
        {"JYO", {{0x53,false},{0xBA,false},{0xBC,true}}},
        {"ZYA", {{0x53,false},{0xBA,false},{0x4E,true}}},
        {"ZYU", {{0x53,false},{0xBA,false},{0x4D,true}}},
        {"ZYO", {{0x53,false},{0xBA,false},{0xBC,true}}},
        {"DYA", {{0x58,false},{0xBA,false},{0x4E,true}}},
        {"DYU", {{0x58,false},{0xBA,false},{0x4D,true}}},
        {"DYO", {{0x58,false},{0xBA,false},{0xBC,true}}},
        {"BYA", {{0x55,false},{0xBA,false},{0x4E,true}}},
        {"BYU", {{0x55,false},{0xBA,false},{0x4D,true}}},
        {"BYO", {{0x55,false},{0xBA,false},{0xBC,true}}},
        {"PYA", {{0x55,false},{0xDD,false},{0x4E,true}}},
        {"PYU", {{0x55,false},{0xDD,false},{0x4D,true}}},
        {"PYO", {{0x55,false},{0xDD,false},{0xBC,true}}},
        {"FA", {{0x49,false},{0x31,true}}},
        {"FI", {{0x49,false},{0x32,true}}},
        {"FE", {{0x49,false},{0x34,true}}},
        {"FO", {{0x49,false},{0x35,true}}},
        {"WI", {{0x33,false},{0x32,true}}},
        {"WE", {{0x33,false},{0x34,true}}},
        {"XA", {{0x31,true}}},
        {"XI", {{0x32,true}}},
        {"XU", {{0x33,true}}},
        {"XE", {{0x34,true}}},
        {"XO", {{0x35,true}}},
        {"LA", {{0x31,true}}},
        {"LI", {{0x32,true}}},
        {"LU", {{0x33,true}}},
        {"LE", {{0x34,true}}},
        {"LO", {{0x35,true}}},
        {"XTSU", {{0x43,true}}},
        {"LTSU", {{0x43,true}}},
        {"XTU", {{0x43,true}}},
        {"LTU", {{0x43,true}}},
        {"XYA", {{0x4E,true}}},
        {"XYU", {{0x4D,true}}},
        {"XYO", {{0xBC,true}}},
        {"LYA", {{0x4E,true}}},
        {"LYU", {{0x4D,true}}},
        {"LYO", {{0xBC,true}}}
    };
    return tbl;
}

static bool translate_jis_kana_to_x1b(int vk, bool is_shift, KanaStroke& out) {
    static const std::map<std::pair<int, bool>, KanaStroke> tbl = {
        {{0x30, false}, {0xBE, false}},
        {{0x31, false}, {0x38, false}},
        {{0x32, false}, {0x49, false}},
        {{0x33, false}, {0x31, false}},
        {{0x34, false}, {0x33, false}},
        {{0x35, false}, {0x34, false}},
        {{0x36, false}, {0x35, false}},
        {{0x37, false}, {0x4E, false}},
        {{0x38, false}, {0x4D, false}},
        {{0x39, false}, {0xBC, false}},
        {{0x41, false}, {0x58, false}},
        {{0x42, false}, {0x54, false}},
        {{0x43, false}, {0x47, false}},
        {{0x44, false}, {0x53, false}},
        {{0x45, false}, {0x32, false}},
        {{0x46, false}, {0x59, false}},
        {{0x47, false}, {0x57, false}},
        {{0x48, false}, {0x45, false}},
        {{0x49, false}, {0x37, false}},
        {{0x4A, false}, {0x48, false}},
        {{0x4B, false}, {0x30, false}},
        {{0x4C, false}, {0xDE, false}},
        {{0x4D, false}, {0xBB, false}},
        {{0x4E, false}, {0x4A, false}},
        {{0x4F, false}, {0xBD, false}},
        {{0x50, false}, {0x46, false}},
        {{0x51, false}, {0x5A, false}},
        {{0x52, false}, {0x44, false}},
        {{0x53, false}, {0x42, false}},
        {{0x54, false}, {0x51, false}},
        {{0x55, false}, {0x36, false}},
        {{0x56, false}, {0x55, false}},
        {{0x57, false}, {0x56, false}},
        {{0x58, false}, {0x41, false}},
        {{0x59, false}, {0xE2, false}},
        {{0x5A, false}, {0x43, false}},
        {{0x6C, false}, {0x39, false}},
        {{0x6F, false}, {0x4C, false}},
        {{0xBA, false}, {0x52, false}},
        {{0xBB, false}, {0xC0, false}},
        {{0xBC, false}, {0x39, false}},
        {{0xBD, false}, {0x50, false}},
        {{0xBE, false}, {0xDC, false}},
        {{0xBF, false}, {0x4C, false}},
        {{0xC0, false}, {0xBA, false}},
        {{0xDB, false}, {0xDD, false}},
        {{0xDC, false}, {0xBA, true}},
        {{0xDD, false}, {0x4B, false}},
        {{0xDE, false}, {0x4F, false}},
        {{0xE2, false}, {0xDB, false}},
        {{0x30, true}, {0xBF, false}},
        {{0x31, true}, {0x38, false}},
        {{0x32, true}, {0x49, false}},
        {{0x33, true}, {0x31, true}},
        {{0x34, true}, {0x33, true}},
        {{0x35, true}, {0x34, true}},
        {{0x36, true}, {0x35, true}},
        {{0x37, true}, {0x4E, true}},
        {{0x38, true}, {0x4D, true}},
        {{0x39, true}, {0xBC, true}},
        {{0x41, true}, {0x58, false}},
        {{0x42, true}, {0x54, false}},
        {{0x43, true}, {0x47, false}},
        {{0x44, true}, {0x53, false}},
        {{0x45, true}, {0x32, true}},
        {{0x46, true}, {0x59, false}},
        {{0x47, true}, {0x57, false}},
        {{0x48, true}, {0x45, false}},
        {{0x49, true}, {0x37, false}},
        {{0x4A, true}, {0x48, false}},
        {{0x4B, true}, {0x30, false}},
        {{0x4C, true}, {0xDE, false}},
        {{0x4D, true}, {0xBB, false}},
        {{0x4E, true}, {0x4A, false}},
        {{0x4F, true}, {0xBD, false}},
        {{0x50, true}, {0x46, false}},
        {{0x51, true}, {0x5A, false}},
        {{0x52, true}, {0x44, false}},
        {{0x53, true}, {0x42, false}},
        {{0x54, true}, {0x51, false}},
        {{0x55, true}, {0x36, false}},
        {{0x56, true}, {0x55, false}},
        {{0x57, true}, {0x56, false}},
        {{0x58, true}, {0x41, false}},
        {{0x59, true}, {0xE2, false}},
        {{0x5A, true}, {0x43, true}},
        {{0x6C, true}, {0x6C, true}},
        {{0x6F, true}, {0x6F, true}},
        {{0xBA, true}, {0x52, false}},
        {{0xBB, true}, {0xC0, false}},
        {{0xBC, true}, {0x6C, true}},
        {{0xBD, true}, {0x50, false}},
        {{0xBE, true}, {0xBF, true}},
        {{0xBF, true}, {0x6F, true}},
        {{0xC0, true}, {0xBA, false}},
        {{0xDB, true}, {0xDB, true}},
        {{0xDC, true}, {0xBA, true}},
        {{0xDD, true}, {0xDD, true}},
        {{0xDE, true}, {0x4F, false}},
        {{0xE2, true}, {0xDB, false}}
    };
    auto it = tbl.find({vk, is_shift});
    if (it != tbl.end()) {
        out = it->second;
        return true;
    }
    return false;
}

static bool translate_jis_kana_to_vm(int vk, bool is_shift, KanaStroke& out) {
    // X1系のみ50音配列変換、PC-9801/X68000/PC-88/FM-7/MSX等はJISかな配列のまま送信
    if (is_x1_50on_machine()) return translate_jis_kana_to_x1b(vk, is_shift, out);
    out = {vk, is_shift};
    return true;
}

// =========================================================================
// 全機種共通 ローマ字かな入力ハンドラ（Shift+かな でON/OFF）
// 【仕様・修正理由】
// ・EMU::key_char() の非同期オートキーは実機のカナロック(0x15)と食い違い英字や変なカナが
//   混ざるため使用せず、全70機種共通で同期テーブル＋g_key_queue を使用する。
// =========================================================================
static void set_mac_romaji_mode(EMU* emu, bool enable) {
    (void)emu;
    if (g_romaji_mode == enable) return;
    g_romaji_mode = enable;
    g_romaji_buf.clear();
    config.romaji_to_kana = false;
    if (enable && !g_kana_locked) {
        g_kana_locked = true;
        g_key_queue.push_back({0x15, false, 2});
    }
}

static bool process_romaji_key(EMU* emu, int vk) {
    bool is_x1 = is_x1_50on_machine();
    if (vk == 0xBD) { g_romaji_buf.clear(); send_vk_tap(emu, is_x1 ? 0xBA : 0xDC, is_x1); return true; }
    if (vk == 0xBC || vk == 0xBE || vk == 0xBF || vk == 0xDB || vk == 0xDD) {
        g_romaji_buf.clear(); send_vk_tap(emu, vk, true); return true;
    }
    if (vk < 'A' || vk > 'Z') {
        if (vk == 0x08 && !g_romaji_buf.empty()) { g_romaji_buf.pop_back(); return true; }
        g_romaji_buf.clear();
        return false;
    }
    char ch = (char)vk;
    const auto& tbl = get_romaji_table();
    if (g_romaji_buf.size() == 1 && g_romaji_buf[0] == ch && ch != 'N' && ch != 'A' && ch != 'I' && ch != 'U' && ch != 'E' && ch != 'O') {
        send_vk_tap(emu, is_x1 ? 0x43 : 0x5A, true); // ッ
        return true;
    }
    if (g_romaji_buf == "N" && ch != 'A' && ch != 'I' && ch != 'U' && ch != 'E' && ch != 'O' && ch != 'Y' && ch != 'N') {
        send_vk_tap(emu, is_x1 ? 0xE2 : 0x59, false); // ン
        g_romaji_buf.clear();
    }
    g_romaji_buf.push_back(ch);
    auto it = tbl.find(g_romaji_buf);
    if (it != tbl.end()) {
        for (const auto& st : it->second) send_vk_tap(emu, st.vk, st.shift);
        g_romaji_buf.clear();
        return true;
    }
    bool prefix_ok = false;
    for (const auto& kv : tbl) {
        if (kv.first.rfind(g_romaji_buf, 0) == 0) { prefix_ok = true; break; }
    }
    if (!prefix_ok) {
        g_romaji_buf.clear();
        g_romaji_buf.push_back(ch);
        auto it2 = tbl.find(g_romaji_buf);
        if (it2 != tbl.end()) {
            for (const auto& st : it2->second) send_vk_tap(emu, st.vk, st.shift);
            g_romaji_buf.clear();
        }
    }
    return true;
}

static void focus_sdl_window(SDL_Window* window) {
    SDL_RaiseWindow(window);
    SDL_SetModState(KMOD_NONE);
    char cmd[256];
    snprintf(cmd, sizeof(cmd), "osascript -e 'tell application \"System Events\" to set frontmost of the first process whose unix id is %d to true' >/dev/null 2>&1 &", (int)getpid());
    system(cmd);
}

// X68000固有ブリッジAPIへの動的バインディング (他機種ビルド互換維持のためdlsym使用)
static void* get_x68k_handle() {
    if (strcmp(CONFIG_NAME, "x68000") != 0 || !emu) return nullptr;
    typedef void* (*Fn)();
    static Fn fn = (Fn)dlsym(RTLD_DEFAULT, "x68k_get_active_xm6");
    return fn ? fn() : nullptr;
}

static std::string g_fd_fullpath[2];
static std::string g_hdd_fullpath[2];
static std::string g_tape_fullpath;
static std::string g_cart_fullpath[2];
static std::string g_qd_fullpath;
static std::string g_cd_fullpath;

// .ini ファイルへ全設定（共通config ＋ X68000固有設定）を即時保存する
// 【意図】右クリックメニューやメディア挿入/イジェクト時に即座にディスクへ書き出し、
// 次回起動時にも同じ環境（ジョイスティック種別・高速FDD・ライトプロテクト・挿入ディスク）を復元する。
static void save_mac_ini() {
    const _TCHAR* ini_path = create_local_path(_T("%s.ini"), _T(CONFIG_NAME));
    std::string fd_dir = !g_last_fd_dir.empty() ? g_last_fd_dir : g_last_media_dir;
    if (!fd_dir.empty()) {
#ifdef USE_FLOPPY_DISK
        snprintf(config.initial_floppy_disk_dir, _MAX_PATH, "%s", fd_dir.c_str());
#endif
#ifdef USE_QUICK_DISK
        snprintf(config.initial_quick_disk_dir, _MAX_PATH, "%s", fd_dir.c_str());
#endif
    }
#ifdef USE_TAPE
    if (!g_last_tape_dir.empty()) {
        snprintf(config.initial_tape_dir, _MAX_PATH, "%s", g_last_tape_dir.c_str());
    }
#endif
    for (int i = 0; i < 2; i++) {
        if (!g_fd_fullpath[i].empty()) {
            snprintf(config.recent_floppy_disk_path[i][0], _MAX_PATH, "%s", g_fd_fullpath[i].c_str());
        }
    }
    if (!g_hdd_fullpath[0].empty()) {
        snprintf(config.recent_hard_disk_path[0][0], _MAX_PATH, "%s", g_hdd_fullpath[0].c_str());
        std::string hdir = get_parent_dir(g_hdd_fullpath[0]);
        if (!hdir.empty()) snprintf(config.initial_hard_disk_dir, _MAX_PATH, "%s", hdir.c_str());
    }
    void* xh = get_x68k_handle();
    if (xh) {
        static auto is_wp   = (bool(*)(void*, int))dlsym(RTLD_DEFAULT, "xm6_is_fdd_protect");
        static auto get_spd = (bool(*)(void*))dlsym(RTLD_DEFAULT, "xm6_get_floppy_speed");
        static auto get_joy = (int(*)(void*, int))dlsym(RTLD_DEFAULT, "xm6_get_joy_type");
        static auto get_mspd = (int(*)(void*))dlsym(RTLD_DEFAULT, "xm6_get_mouse_speed");
        static auto get_clk  = (int(*)(void*))dlsym(RTLD_DEFAULT, "xm6_get_cpu_clock");
        static auto get_midi = (int(*)(void*))dlsym(RTLD_DEFAULT, "xm6_get_midi_mode");
        if (get_mspd) MyWritePrivateProfileString(_T("X68000"), _T("MouseSpeed"), create_string(_T("%d"), get_mspd(xh)), ini_path);
        if (get_clk)  MyWritePrivateProfileString(_T("X68000"), _T("CpuClock"), create_string(_T("%d"), get_clk(xh)), ini_path);
        if (get_midi) MyWritePrivateProfileString(_T("X68000"), _T("MidiMode"), create_string(_T("%d"), get_midi(xh)), ini_path);
        if (get_joy) {
            MyWritePrivateProfileString(_T("X68000"), _T("JoyType1"), create_string(_T("%d"), get_joy(xh, 0)), ini_path);
        }
        if (get_spd) {
            MyWritePrivateProfileString(_T("X68000"), _T("FastFDD"), get_spd(xh) ? _T("1") : _T("0"), ini_path);
        }
        if (is_wp) {
            MyWritePrivateProfileString(_T("X68000"), _T("FD1Protect"), is_wp(xh, 0) ? _T("1") : _T("0"), ini_path);
            MyWritePrivateProfileString(_T("X68000"), _T("FD2Protect"), is_wp(xh, 1) ? _T("1") : _T("0"), ini_path);
        }
        MyWritePrivateProfileString(_T("X68000"), _T("LastFD1Path"), g_fd_fullpath[0].c_str(), ini_path);
        MyWritePrivateProfileString(_T("X68000"), _T("LastFD2Path"), g_fd_fullpath[1].c_str(), ini_path);
        MyWritePrivateProfileString(_T("X68000"), _T("LastHDD1Path"), g_hdd_fullpath[0].c_str(), ini_path);
    }
    // 全70機種共通の挿入メディア履歴保存 ([Media] セクション)
    MyWritePrivateProfileString(_T("Media"), _T("LastFD1Path"), g_fd_fullpath[0].c_str(), ini_path);
    MyWritePrivateProfileString(_T("Media"), _T("LastFD2Path"), g_fd_fullpath[1].c_str(), ini_path);
    MyWritePrivateProfileString(_T("Media"), _T("LastHDD1Path"), g_hdd_fullpath[0].c_str(), ini_path);
    MyWritePrivateProfileString(_T("Media"), _T("LastHDD2Path"), g_hdd_fullpath[1].c_str(), ini_path);
    MyWritePrivateProfileString(_T("Media"), _T("LastCDPath"), g_cd_fullpath.c_str(), ini_path);
    MyWritePrivateProfileString(_T("Media"), _T("LastTapePath"), g_tape_fullpath.c_str(), ini_path);
    MyWritePrivateProfileString(_T("Media"), _T("LastCart1Path"), g_cart_fullpath[0].c_str(), ini_path);
    MyWritePrivateProfileString(_T("Media"), _T("LastCart2Path"), g_cart_fullpath[1].c_str(), ini_path);
    MyWritePrivateProfileString(_T("Media"), _T("LastQDPath"), g_qd_fullpath.c_str(), ini_path);
#ifdef USE_MIDI
    {
        static auto get_cmidi = (int(*)())dlsym(RTLD_DEFAULT, "cscp_get_common_midi_mode");
        if (get_cmidi) {
            MyWritePrivateProfileString(_T("MIDI"), _T("MidiMode"), create_string(_T("%d"), get_cmidi()), ini_path);
        }
    }
#endif
    save_config(ini_path);
}

// 起動時に .ini から全機種共通の挿入メディア＆MIDI音源設定を復元する
static void restore_common_from_ini(bool has_cli_fd1, bool has_cli_fd2) {
    if (get_x68k_handle()) return;
    const _TCHAR* ini_path = create_local_path(_T("%s.ini"), _T(CONFIG_NAME));
    _TCHAR buf[_MAX_PATH];
#ifdef USE_FLOPPY_DISK
    if (!has_cli_fd1) {
        MyGetPrivateProfileString(_T("Media"), _T("LastFD1Path"), _T(""), buf, _MAX_PATH, ini_path);
        if (buf[0] != '\0' && access(buf, R_OK) == 0) {
            emu->open_floppy_disk(0, buf, 0); g_fd_fullpath[0] = buf; fd_name[0] = base_name(buf);
        }
    }
    if (!has_cli_fd2 && USE_FLOPPY_DISK >= 2) {
        MyGetPrivateProfileString(_T("Media"), _T("LastFD2Path"), _T(""), buf, _MAX_PATH, ini_path);
        if (buf[0] != '\0' && access(buf, R_OK) == 0) {
            emu->open_floppy_disk(1, buf, 0); g_fd_fullpath[1] = buf; fd_name[1] = base_name(buf);
        }
    }
#else
    (void)has_cli_fd1; (void)has_cli_fd2;
#endif
#ifdef USE_HARD_DISK
    for (int hd = 0; hd < ((USE_HARD_DISK >= 2) ? 2 : 1); hd++) {
        MyGetPrivateProfileString(_T("Media"), hd == 0 ? _T("LastHDD1Path") : _T("LastHDD2Path"), _T(""), buf, _MAX_PATH, ini_path);
        if (buf[0] != '\0' && access(buf, R_OK) == 0) {
            emu->open_hard_disk(hd, buf); g_hdd_fullpath[hd] = buf; hdd_name[hd] = base_name(buf);
        }
    }
#endif
#ifdef USE_COMPACT_DISC
    MyGetPrivateProfileString(_T("Media"), _T("LastCDPath"), _T(""), buf, _MAX_PATH, ini_path);
    if (buf[0] != '\0' && access(buf, R_OK) == 0) {
        emu->open_compact_disc(0, buf); g_cd_fullpath = buf; cd_name = base_name(buf);
    }
#endif
#ifdef USE_TAPE
    MyGetPrivateProfileString(_T("Media"), _T("LastTapePath"), _T(""), buf, _MAX_PATH, ini_path);
    if (buf[0] != '\0' && access(buf, R_OK) == 0) {
        emu->play_tape(0, buf); g_tape_fullpath = buf; tape_name = base_name(buf);
    }
#endif
#ifdef USE_CART
    for (int cd = 0; cd < ((USE_CART >= 2) ? 2 : 1); cd++) {
        MyGetPrivateProfileString(_T("Media"), cd == 0 ? _T("LastCart1Path") : _T("LastCart2Path"), _T(""), buf, _MAX_PATH, ini_path);
        if (buf[0] != '\0' && access(buf, R_OK) == 0) {
            emu->open_cart(cd, buf); g_cart_fullpath[cd] = buf; cart_name[cd] = base_name(buf);
        }
    }
#endif
#ifdef USE_QUICK_DISK
    MyGetPrivateProfileString(_T("Media"), _T("LastQDPath"), _T(""), buf, _MAX_PATH, ini_path);
    if (buf[0] != '\0' && access(buf, R_OK) == 0) {
        emu->open_quick_disk(0, buf); g_qd_fullpath = buf; qd_name = base_name(buf);
    }
#endif
#ifdef USE_MIDI
    static auto set_cmidi = (void(*)(int))dlsym(RTLD_DEFAULT, "cscp_set_common_midi_mode");
    int midi_m = MyGetPrivateProfileInt(_T("MIDI"), _T("MidiMode"), 0, ini_path);
    if (set_cmidi) {
        set_cmidi(midi_m);
#if defined(USE_SERIAL_TYPE) && defined(SERIAL_TYPE_DEFAULT)
        config.serial_type = (midi_m > 0) ? 2 : SERIAL_TYPE_DEFAULT;
#endif
        // 【修正理由】serial_type変更時はemu->reset()内部でVM再生成が行われるためupdate_config()は不要(全機種共通)
        if (midi_m > 0 && emu) {
            emu->reset();
        }
    }
#endif
}

// 起動時に .ini ファイルから X68000 固有設定と前回挿入メディアを復元する
static void restore_x68k_from_ini(bool has_cli_fd1, bool has_cli_fd2) {
    const _TCHAR* ini_path = create_local_path(_T("%s.ini"), _T(CONFIG_NAME));
    if (config.initial_floppy_disk_dir[0] != '\0') {
        if (g_last_fd_dir.empty()) g_last_fd_dir = config.initial_floppy_disk_dir;
        if (g_last_media_dir.empty()) g_last_media_dir = config.initial_floppy_disk_dir;
    }
#ifdef USE_TAPE
    if (config.initial_tape_dir[0] != '\0' && g_last_tape_dir.empty()) {
        g_last_tape_dir = config.initial_tape_dir;
    }
#endif
    void* xh = get_x68k_handle();
    if (!xh) return;
    static auto set_wp  = (void(*)(void*, int, bool))dlsym(RTLD_DEFAULT, "xm6_set_fdd_protect");
    static auto set_spd = (void(*)(void*, bool))dlsym(RTLD_DEFAULT, "xm6_set_floppy_speed");
    static auto set_joy = (void(*)(void*, int, int))dlsym(RTLD_DEFAULT, "xm6_set_joy_type");
    static auto set_mspd = (void(*)(void*, int))dlsym(RTLD_DEFAULT, "xm6_set_mouse_speed");
    static auto set_clk  = (void(*)(void*, int))dlsym(RTLD_DEFAULT, "xm6_set_cpu_clock");
    static auto set_midi = (void(*)(void*, int))dlsym(RTLD_DEFAULT, "xm6_set_midi_mode");
    int mspd = MyGetPrivateProfileInt(_T("X68000"), _T("MouseSpeed"), 128, ini_path);
    if (set_mspd) set_mspd(xh, mspd);
    int clk = MyGetPrivateProfileInt(_T("X68000"), _T("CpuClock"), 0, ini_path);
    if (set_clk) set_clk(xh, clk);
    int midi_m = MyGetPrivateProfileInt(_T("X68000"), _T("MidiMode"), 0, ini_path);
    if (set_midi) {
        set_midi(xh, midi_m);
        if (midi_m > 0) emu->reset();
    }
    int joy0 = MyGetPrivateProfileInt(_T("X68000"), _T("JoyType1"), 2, ini_path);
    bool fast_fdd = (MyGetPrivateProfileInt(_T("X68000"), _T("FastFDD"), 0, ini_path) != 0);
    // ライトプロテクト状態は全機種共通の writable_disks.txt ホワイトリストで管理するため、.ini からの強制上書きを無効化
    (void)set_wp;
    if (set_joy) set_joy(xh, 0, joy0);
    if (set_spd) set_spd(xh, fast_fdd);
    _TCHAR buf[_MAX_PATH];
    if (!has_cli_fd1) {
        MyGetPrivateProfileString(_T("X68000"), _T("LastFD1Path"), _T(""), buf, _MAX_PATH, ini_path);
        if (buf[0] != '\0' && access(buf, R_OK) == 0) {
            emu->open_floppy_disk(0, buf, 0);
            g_fd_fullpath[0] = buf;
            fd_name[0] = base_name(buf);
        }
    }
    if (!has_cli_fd2) {
        MyGetPrivateProfileString(_T("X68000"), _T("LastFD2Path"), _T(""), buf, _MAX_PATH, ini_path);
        if (buf[0] != '\0' && access(buf, R_OK) == 0) {
            emu->open_floppy_disk(1, buf, 0);
            g_fd_fullpath[1] = buf;
            fd_name[1] = base_name(buf);
        }
    }
    MyGetPrivateProfileString(_T("X68000"), _T("LastHDD1Path"), _T(""), buf, _MAX_PATH, ini_path);
    if (buf[0] != '\0' && access(buf, R_OK) == 0) {
        emu->open_hard_disk(0, buf);
        g_hdd_fullpath[0] = buf;
        hdd_name[0] = base_name(buf);
    }

}

// 【変更意図】現在挿入中のディスクのフォルダ(def_dir)を優先して保存ダイアログを開く
static std::string save_mac_file_dialog(const char* title, const char* def_name, const char* def_dir = nullptr) {
    std::string dir = (def_dir && def_dir[0]) ? def_dir : (!g_last_media_dir.empty() ? g_last_media_dir : get_application_path());
    while (dir.size() > 1 && dir.back() == '/') dir.pop_back();
    char cmd[2048], buf[1024] = {0};
    snprintf(cmd, sizeof(cmd),
        "osascript -e 'tell application \"System Events\" to activate' "
        "-e 'try' "
        "-e 'POSIX path of (choose file name with prompt \"%s\" default name \"%s\" default location POSIX file \"%s\")' "
        "-e 'on error' -e '\"\"' -e 'end try'",
        title, def_name, dir.c_str());
    FILE* fp = popen(cmd, "r");
    if (!fp) return "";
    if (fgets(buf, sizeof(buf), fp)) {
        size_t l = strlen(buf);
        while (l > 0 && (buf[l - 1] == '\n' || buf[l - 1] == '\r')) buf[--l] = '\0';
    }
    pclose(fp);
    if (buf[0]) {
        std::string chosen(buf);
        size_t pos = chosen.find_last_of("/\\");
        if (pos != std::string::npos && pos > 0) g_last_media_dir = chosen.substr(0, pos);
    }
    return buf;
}

static void create_and_insert_blank_disk(int s, SDL_Window* w) {
    if (s < 0 || s >= 2 || !get_x68k_handle()) return;
    typedef bool (*CreateFn)(const char*);
    static CreateFn create_fn = (CreateFn)dlsym(RTLD_DEFAULT, "xm6_create_blank_xdf");
    if (!create_fn) return;
    char def_name[64];
    snprintf(def_name, sizeof(def_name), "blank_fd%d.xdf", s + 1);
    // 直前にD&Dやショートカットで開いたFDフォルダを優先し、未設定時のみDISKフォルダを開く
    std::string cur_dir = !g_last_fd_dir.empty() ? g_last_fd_dir : get_parent_dir(g_fd_fullpath[s]);
    if (cur_dir.empty()) cur_dir = get_parent_dir(g_fd_fullpath[1 - s]);
    if (cur_dir.empty()) cur_dir = get_media_fixed_dir("DISK");
    std::string p = save_mac_file_dialog(
        s == 0 ? "Create Blank 2HD for FD1" : "Create Blank 2HD for FD2",
        def_name,
        cur_dir.empty() ? nullptr : cur_dir.c_str());
    focus_sdl_window(w);
    if (p.empty()) return;
    if (get_ext_lower(p.c_str()) != ".xdf") p += ".xdf";
    if (create_fn(p.c_str())) {
        emu->open_floppy_disk(s, p.c_str(), 0);
        g_fd_fullpath[s] = p;
        fd_name[s] = base_name(p);
        save_mac_ini();
        std::string pdir = get_parent_dir(p);
        if (!pdir.empty()) g_last_fd_dir = pdir;
        save_mac_ini();
        printf("[BLANK] Created & inserted FD%d: %s\n", s + 1, p.c_str());
    }
    fflush(stdout);
}

// AppleScript ダイアログで SASI(10〜1024MB) / SCSI(10〜8192MB) の容量(MB)を入力させる
static int prompt_hdd_size_mb(bool is_scsi) {
    int min_mb = 10, max_mb = is_scsi ? 8192 : 1024, def_mb = is_scsi ? 100 : 40;
    char cmd[1024], buf[256] = {0};
    snprintf(cmd, sizeof(cmd),
        "osascript -e 'tell application \"System Events\" to activate' "
        "-e 'try' "
        "-e 'text returned of (display dialog \"%s HDD 容量 (MB) (%d〜%d):\" default answer \"%d\" with title \"Create Blank %s HDD\")' "
        "-e 'on error' -e '\"\"' -e 'end try'",
        is_scsi ? "SCSI" : "SASI", min_mb, max_mb, def_mb, is_scsi ? "SCSI" : "SASI");
    FILE* fp = popen(cmd, "r");
    if (!fp) return -1;
    if (fgets(buf, sizeof(buf), fp)) {
        size_t l = strlen(buf);
        while (l > 0 && (buf[l - 1] == '\n' || buf[l - 1] == '\r')) buf[--l] = '\0';
    }
    pclose(fp);
    if (!buf[0]) return -1;
    int val = atoi(buf);
    if (val < min_mb) val = min_mb;
    if (val > max_mb) val = max_mb;
    return val;
}

// 任意容量のブランク SASI(.hdf) / SCSI(.hds) HDD を /HDD に作成してマウント(強制リセットなし)
// 【修正理由】SCSI作成時はSCSIINROM.DAT等の存在を確認し、ROMが無い場合は容量入力ダイアログを出さない。
static void create_and_mount_blank_hdd(bool is_scsi, SDL_Window* w) {
    if (!get_x68k_handle()) return;
    if (is_scsi) {
        typedef bool (*HasScsiRomFn)();
        static HasScsiRomFn has_rom_fn = (HasScsiRomFn)dlsym(RTLD_DEFAULT, "xm6_has_scsi_rom");
        if (!has_rom_fn || !has_rom_fn()) return;
    }
    typedef bool (*CreateHddFn)(const char*, int, bool);
    static CreateHddFn create_fn = (CreateHddFn)dlsym(RTLD_DEFAULT, "xm6_create_blank_hdd");
    if (!create_fn) return;
    int size_mb = prompt_hdd_size_mb(is_scsi);
    focus_sdl_window(w);
    if (size_mb < 10) return;
    char def_name[64];
    snprintf(def_name, sizeof(def_name), "blank_%s_%dmb%s", is_scsi ? "scsi" : "sasi", size_mb, is_scsi ? ".hds" : ".hdf");
    std::string cur_dir = get_media_fixed_dir("HDD");
    std::string p = save_mac_file_dialog(is_scsi ? "Create Blank SCSI HDD" : "Create Blank SASI HDD", def_name, cur_dir.c_str());
    focus_sdl_window(w);
    if (p.empty()) return;
    std::string cur_ext = get_ext_lower(p.c_str());
    if (is_scsi) { if (cur_ext != ".hds" && cur_ext != ".nhd") p += ".hds"; }
    else { if (cur_ext != ".hdf") p += ".hdf"; }
    if (create_fn(p.c_str(), size_mb, is_scsi)) {
        emu->open_hard_disk(0, p.c_str());
        g_hdd_fullpath[0] = p;
        hdd_name[0] = base_name(p);
        save_mac_ini();
        printf("[BLANK_HDD] Created & mounted %s (%dMB): %s\n", is_scsi ? "SCSI" : "SASI", size_mb, p.c_str());
    }
    fflush(stdout);
}

// macOS ネイティブ階層コンテキストメニュー (NSMenu) ヘルパーを読み込み
#include "mac_nsmenu.inc"
#ifdef __APPLE__
static objc_id g_bottom_status_label = nullptr;
static void update_mac_bottom_status(const char* text, int win_w) {
    if (!g_objc.init()) return;
    auto alloc_fn  = (objc_id(*)(objc_cls, objc_sel))g_objc.msgSend_ptr;
    auto get_id_fn = (objc_id(*)(objc_id, objc_sel))g_objc.msgSend_ptr;
    auto set_id_fn = (void(*)(objc_id, objc_sel, objc_id))g_objc.msgSend_ptr;
    auto bool_fn   = (void(*)(objc_id, objc_sel, signed char))g_objc.msgSend_ptr;
    objc_id nsapp  = alloc_fn(g_objc.getClass("NSApplication"), g_objc.registerName("sharedApplication"));
    objc_id ns_win = get_id_fn(nsapp, g_objc.registerName("keyWindow"));
    if (!ns_win) return;
    objc_id view = get_id_fn(ns_win, g_objc.registerName("contentView"));
    if (!view) return;
    struct CGRect64 { double x, y, w, h; };
    CGRect64 r = { 0.0, 0.0, (double)(win_w > 0 ? win_w : 768), 22.0 };
    if (!g_bottom_status_label) {
        objc_id tf = alloc_fn(g_objc.getClass("NSTextField"), g_objc.registerName("alloc"));
        tf = ((objc_id(*)(objc_id, objc_sel, CGRect64))g_objc.msgSend_ptr)(tf, g_objc.registerName("initWithFrame:"), r);
        bool_fn(tf, g_objc.registerName("setEditable:"), 0);
        bool_fn(tf, g_objc.registerName("setSelectable:"), 0);
        bool_fn(tf, g_objc.registerName("setBezeled:"), 0);
        bool_fn(tf, g_objc.registerName("setDrawsBackground:"), 1);
        ((void(*)(objc_id, objc_sel, unsigned long))g_objc.msgSend_ptr)(tf, g_objc.registerName("setAutoresizingMask:"), 2UL);
        objc_id bg = ((objc_id(*)(objc_cls, objc_sel, double, double))g_objc.msgSend_ptr)(g_objc.getClass("NSColor"), g_objc.registerName("colorWithCalibratedWhite:alpha:"), 0.12, 0.96);
        objc_id fg = ((objc_id(*)(objc_cls, objc_sel, double, double))g_objc.msgSend_ptr)(g_objc.getClass("NSColor"), g_objc.registerName("colorWithCalibratedWhite:alpha:"), 0.92, 1.0);
        set_id_fn(tf, g_objc.registerName("setBackgroundColor:"), bg);
        set_id_fn(tf, g_objc.registerName("setTextColor:"), fg);
        ((void(*)(objc_id, objc_sel, objc_id))g_objc.msgSend_ptr)(view, g_objc.registerName("addSubview:"), tf);
        g_bottom_status_label = tf;
    } else {
        ((void(*)(objc_id, objc_sel, CGRect64))g_objc.msgSend_ptr)(g_bottom_status_label, g_objc.registerName("setFrame:"), r);
    }
    set_id_fn(g_bottom_status_label, g_objc.registerName("setStringValue:"), nsstr(text));
}
#endif

// 相対マウスキャプチャ状態管理 (X68000 / SX-Window / マウス対応ソフト用)
static bool g_mouse_captured = false;
static bool g_mouse_btn_l = false;
static bool g_mouse_btn_r = false;
static int  g_mouse_hold_l = 0;
static int  g_mouse_hold_r = 0;

static void send_x68k_mouse(int dx, int dy, bool l, bool r) {
    void* xh = get_x68k_handle();
    if (xh) {
        typedef void (*MouseFn)(void*, int, int, bool, bool);
        static MouseFn fn = (MouseFn)dlsym(RTLD_DEFAULT, "xm6_mouse_move");
        if (fn) fn(xh, dx, dy, l, r);
        return;
    }
#ifdef USE_MOUSE
    // X68000以外の全USE_MOUSE機種 (PC-9801 / PC-8801 / X1 / FM-7 等) 共通の相対マウス入力転送
    if (emu && emu->get_osd()) {
        int32_t* mb = emu->get_osd()->get_input_mouse_buffer();
        if (mb) {
            mb[0] += dx;
            mb[1] += dy;
            mb[2] = (l ? 1 : 0) | (r ? 2 : 0);
        }
    }
#else
    (void)dx; (void)dy; (void)l; (void)r;
#endif
}

static void set_mouse_capture(SDL_Window* window, bool enable) {
    bool is_x68k = (strcmp(CONFIG_NAME, "x68000") == 0);
#ifndef USE_MOUSE
    if (!is_x68k) return;
#endif
    if (g_mouse_captured == enable) return;
    g_mouse_captured = enable;
    if (!enable) {
        g_mouse_btn_l = false;
        g_mouse_btn_r = false;
        g_mouse_hold_l = 0;
        g_mouse_hold_r = 0;
        send_x68k_mouse(0, 0, false, false);
    }
    // macOSで相対マウス移動中にカーソルが画面端へ飛び出してウィンドウ移動/クリック誤爆するのを防ぐ
    SDL_SetHint(SDL_HINT_MOUSE_RELATIVE_MODE_WARP, "0");
    if (enable) {
        if (window) SDL_SetWindowGrab(window, SDL_TRUE);
        SDL_ShowCursor(SDL_DISABLE);
        SDL_SetRelativeMouseMode(SDL_TRUE);
    } else {
        SDL_SetRelativeMouseMode(SDL_FALSE);
        SDL_ShowCursor(SDL_ENABLE);
        if (window) SDL_SetWindowGrab(window, SDL_FALSE);
    }
    printf("[MOUSE] Capture %s\n", enable ? "ON (Option+M or F12 to release)" : "OFF");
    fflush(stdout);
}

// 右クリック設定メニュー表示＆選択結果の反映処理
// 【意図】他機種(PC-88/X1/FM-7等)ビルドのリンク互換性を保つため、
// X68000専用ブリッジAPIは dlsym(RTLD_DEFAULT, ...) 経由で動的解決して呼び出す。
static void open_context_menu(SDL_Window* w) {
    void* xh = get_x68k_handle();
    if (!xh) {
#ifdef __APPLE__
        CommonMenuSpec sp = {};
#ifdef USE_FLOPPY_DISK
        sp.has_fd1 = true;
        sp.has_fd2 = (USE_FLOPPY_DISK >= 2);
        if (emu && emu->is_floppy_disk_inserted(0)) sp.wp0 = emu->is_floppy_disk_protected(0);
        if (sp.has_fd2 && emu && emu->is_floppy_disk_inserted(1)) sp.wp1 = emu->is_floppy_disk_protected(1);
#endif
#ifdef USE_CPU_TYPE
        // 【設計意図】CPU種別(80386/V30等)と動作クロック(20MHz/16MHz等)を独立したメニュー項目に分離して表示する
#if defined(_PC9801RA)
        static const char* kArchLbl[2] = { "80386 (メインCPU)", "V30 (互換サブCPU)" };
        static const char* kClk386[2]  = { "20MHz (High)", "16MHz (Low)" };
        static const char* kClkV30[2]  = { "10MHz (High)", "8MHz (Low)" };
        int arch = (config.cpu_type >= 2) ? 1 : 0;
        sp.cpu_arch_cnt = 2; sp.cur_cpu_arch = arch; sp.cpu_arch_labels = kArchLbl;
        sp.cpu_clk_cnt  = 2; sp.cur_cpu_clk  = (config.cpu_type & 1); sp.cpu_clk_labels = (arch == 0) ? kClk386 : kClkV30;
#elif defined(_PC9801VX)
        static const char* kArchLbl[2] = { "80286 (メインCPU)", "V30 (互換サブCPU)" };
        static const char* kClk286[2]  = { "10MHz (High)", "8MHz (Low)" };
        static const char* kClkV30[2]  = { "10MHz (High)", "8MHz (Low)" };
        int arch = (config.cpu_type >= 2) ? 1 : 0;
        sp.cpu_arch_cnt = 2; sp.cur_cpu_arch = arch; sp.cpu_arch_labels = kArchLbl;
        sp.cpu_clk_cnt  = 2; sp.cur_cpu_clk  = (config.cpu_type & 1); sp.cpu_clk_labels = (arch == 0) ? kClk286 : kClkV30;
#elif defined(_PC9801RL)
        static const char* kClkRL[2]   = { "20MHz (High)", "16MHz (Low)" };
        sp.cpu_clk_cnt = 2; sp.cur_cpu_clk = (config.cpu_type & 1); sp.cpu_clk_labels = kClkRL;
#elif defined(_PC9801VM) || defined(_PC98DO) || defined(_PC98XL)
        static const char* kClkVM[2]   = { "10MHz (High)", "8MHz (Low)" };
        sp.cpu_clk_cnt = 2; sp.cur_cpu_clk = (config.cpu_type & 1); sp.cpu_clk_labels = kClkVM;
#elif defined(_PC98DOPLUS)
        static const char* kClkDO[2]   = { "16MHz (High)", "8MHz (Low)" };
        sp.cpu_clk_cnt = 2; sp.cur_cpu_clk = (config.cpu_type & 1); sp.cpu_clk_labels = kClkDO;
#elif defined(_PC9801E)
        static const char* kClkE[2]    = { "8MHz (High)", "5MHz (Low)" };
        sp.cpu_clk_cnt = 2; sp.cur_cpu_clk = (config.cpu_type & 1); sp.cpu_clk_labels = kClkE;
#else
        static const char* kClkGen[4]  = { "High Clock", "Low Clock", "Sub High", "Sub Low" };
        sp.cpu_clk_cnt = USE_CPU_TYPE; sp.cur_cpu_clk = config.cpu_type; sp.cpu_clk_labels = kClkGen;
#endif
#endif
#ifdef USE_MONITOR_TYPE
        // 【設計意図】PC-98では本来のハードウェア仕様通り 0=Standard(24kHz 640x400), 1=Low Res(15kHz 640x200) と表記する
        sp.mon_cnt = USE_MONITOR_TYPE;
        sp.cur_mon = config.monitor_type;
#if defined(_PC9801) || defined(_PC9801E) || defined(_PC9801U) || defined(_PC9801VF) || defined(_PC9801VM) || defined(_PC9801VX) || defined(_PC9801RA) || defined(_PC98DO) || defined(_PC98DOPLUS)
        static const char* kMonLbl[2] = { "Standard (24kHz / 640x400)", "Low Resolution (15kHz / 640x200)" };
        sp.mon_labels = kMonLbl;
#endif
#endif
#ifdef USE_SCANLINE
        sp.has_scanline = true;
        sp.cur_scanline = config.scan_line;
#endif
#if defined(_PC9801) || defined(_PC9801E) || defined(_PC9801F) || defined(_PC9801M) || defined(_PC9801U) || defined(_PC9801VF) || defined(_PC9801VM) || defined(_PC9801VX) || defined(_PC9801RA) || defined(_PC98XL) || defined(_PC98XL2) || defined(_PC98RL) || defined(_PC98DO) || defined(_PC98DOPLUS)
        sp.has_pc98_gdc = true;
        sp.cur_gdc_5mhz = ((config.dipswitch & 0x800000) != 0);
#endif
#ifdef USE_MOUSE
        sp.has_mouse = true;
#endif
#ifdef USE_SOUND_TYPE
        // 【設計意図】サウンドボードは5択ではなく「レ点あり=有効(0) / レ点なし=無効(USE_SOUND_TYPE-1)」の1項目チェックで直感化する
        sp.has_sound_toggle = true;
        sp.sound_enabled = (config.sound_type != (USE_SOUND_TYPE - 1));
#if defined(_PC9801) || defined(_PC9801E) || defined(_PC9801U) || defined(_PC9801VF) || defined(_PC9801VM) || defined(_PC9801VX) || defined(_PC9801RA) || defined(_PC98XA) || defined(_PC98XL) || defined(_PC98RL) || defined(_PC98DO) || defined(_PC98DOPLUS)
        sp.sound_label = "内蔵サウンドボード (PC-9801-86/26K)";
#else
        sp.sound_label = "内蔵拡張サウンドボード";
#endif
#endif
#ifdef USE_MIDI
        sp.has_midi = true;
        static auto get_cmidi = (int(*)())dlsym(RTLD_DEFAULT, "cscp_get_common_midi_mode");
        static auto set_cmidi = (void(*)(int))dlsym(RTLD_DEFAULT, "cscp_set_common_midi_mode");
        sp.cur_midi = get_cmidi ? get_cmidi() : 0;
#endif
#ifdef USE_SPECIAL_RESET
        sp.has_special_reset = true;
#endif
        int tag = show_common_native_menu(sp);
#ifdef USE_FLOPPY_DISK
        if (tag == 101 && emu && emu->is_floppy_disk_inserted(0)) {
            emu->is_floppy_disk_protected(0, !sp.wp0);
        } else if (tag == 102 && sp.has_fd2 && emu && emu->is_floppy_disk_inserted(1)) {
            emu->is_floppy_disk_protected(1, !sp.wp1);
        }
#endif
#ifdef USE_CPU_TYPE
        // CPU種別変更(200〜207)および動作クロック変更(220〜227)を config.cpu_type に反映してリセットする
        if (tag >= 200 && tag < 208) {
#if defined(_PC9801RA) || defined(_PC9801VX)
            config.cpu_type = (tag - 200) * 2 + (config.cpu_type & 1);
#else
            config.cpu_type = tag - 200;
#endif
            if (emu) { emu->reset(); }
        } else if (tag >= 220 && tag < 228) {
#if defined(_PC9801RA) || defined(_PC9801VX)
            int cur_arch = (config.cpu_type >= 2) ? 1 : 0;
            config.cpu_type = cur_arch * 2 + (tag - 220);
#else
            config.cpu_type = tag - 220;
#endif
            if (emu) { emu->reset(); }
        }
#endif
#ifdef USE_MONITOR_TYPE
        if (tag >= 250 && tag < 250 + USE_MONITOR_TYPE) {
            config.monitor_type = tag - 250;
            if (emu) { emu->reset(); }
        }
#endif
#ifdef USE_SCANLINE
        if (tag == 290) {
            config.scan_line = !config.scan_line;
            if (emu) emu->update_config();
        }
#endif
        if (tag == 295 || tag == 296) {
            // PC-9801 GDC クロック切替 (bit23 = 0x800000: 0=2.5MHz, 1=5MHz)
            if (tag == 296) config.dipswitch |= 0x800000;
            else config.dipswitch &= ~0x800000;
            if (emu) emu->reset();
        }
        if (tag == 402) {
            set_mouse_capture(w, true);
        }
#ifdef USE_SOUND_TYPE
        if (tag == 300) {
            // レ点ONで標準FM音源(0)、レ点OFFでサウンドボードなし(USE_SOUND_TYPE - 1)へ切替
            config.sound_type = sp.sound_enabled ? (USE_SOUND_TYPE - 1) : 0;
            if (emu) { emu->reset(); }
        }
#endif
#ifdef USE_MIDI
        if (tag >= 350 && tag <= 353 && set_cmidi) {
            int m = tag - 350;
            set_cmidi(m);
#if defined(USE_SERIAL_TYPE) && defined(SERIAL_TYPE_DEFAULT)
            // 【修正理由】serial_type変更時はemu->reset()のみを呼んでVM再生成を行い不整合を防ぐ(全機種共通)
            config.serial_type = (m > 0) ? 2 : SERIAL_TYPE_DEFAULT;
#endif
            if (emu) emu->reset();
        }
#endif
        if (tag == 501 && emu) {
#ifdef USE_MIDI
            static auto rst_cmidi = (void(*)())dlsym(RTLD_DEFAULT, "cscp_reset_common_midi");
            if (rst_cmidi) rst_cmidi();
#endif
            emu->reset();
        } else if (tag == 502 && emu) {
#ifdef USE_SPECIAL_RESET
            emu->special_reset();
#else
            emu->reset();
#endif
        }
        if (tag > 0) save_mac_ini();
#else
        (void)w;
#endif
        return;
    }

    // X68000ブリッジ関数ポインタの動的取得 (初回のみ解決)
    static auto set_wp   = (void(*)(void*, int, bool))dlsym(RTLD_DEFAULT, "xm6_set_fdd_protect");
    static auto is_wp    = (bool(*)(void*, int))dlsym(RTLD_DEFAULT, "xm6_is_fdd_protect");
    static auto get_ram  = (int(*)(void*))dlsym(RTLD_DEFAULT, "xm6_get_ram_size");
    static auto set_ram  = (void(*)(void*, int))dlsym(RTLD_DEFAULT, "xm6_set_ram_size");
    static auto get_spd  = (bool(*)(void*))dlsym(RTLD_DEFAULT, "xm6_get_floppy_speed");
    static auto set_spd  = (void(*)(void*, bool))dlsym(RTLD_DEFAULT, "xm6_set_floppy_speed");
    static auto get_joy  = (int(*)(void*, int))dlsym(RTLD_DEFAULT, "xm6_get_joy_type");
    static auto set_joy  = (void(*)(void*, int, int))dlsym(RTLD_DEFAULT, "xm6_set_joy_type");
    static auto clr_sram = (void(*)(void*))dlsym(RTLD_DEFAULT, "xm6_clear_sram");
    static auto get_mspd = (int(*)(void*))dlsym(RTLD_DEFAULT, "xm6_get_mouse_speed");
    static auto set_mspd = (void(*)(void*, int))dlsym(RTLD_DEFAULT, "xm6_set_mouse_speed");
    static auto get_clk  = (int(*)(void*))dlsym(RTLD_DEFAULT, "xm6_get_cpu_clock");
    static auto set_clk  = (void(*)(void*, int))dlsym(RTLD_DEFAULT, "xm6_set_cpu_clock");
    static auto get_midi = (int(*)(void*))dlsym(RTLD_DEFAULT, "xm6_get_midi_mode");
    static auto set_midi = (void(*)(void*, int))dlsym(RTLD_DEFAULT, "xm6_set_midi_mode");
    static auto has_scsi = (bool(*)())dlsym(RTLD_DEFAULT, "xm6_has_scsi_rom");

    // 現在のVM設定状態を取得してメニューのチェックマーク状態に反映
    int cur_ram = get_ram ? get_ram(xh) : 1;
    int cur_clk = get_clk ? get_clk(xh) : 0;
    bool wp0 = is_wp ? is_wp(xh, 0) : false;
    bool wp1 = is_wp ? is_wp(xh, 1) : false;
    bool fast_fdd = get_spd ? get_spd(xh) : false;
    int joy0 = get_joy ? get_joy(xh, 0) : 2;
    int mspd = get_mspd ? get_mspd(xh) : 128;
    int cur_midi = get_midi ? get_midi(xh) : 0;
    bool has_scsi_rom = has_scsi ? has_scsi() : false;

#ifdef __APPLE__
    // マウスカーソル位置に macOS ネイティブ NSMenu をポップアップ表示
    int tag = show_x68k_native_menu(wp0, wp1, cur_ram, cur_clk, fast_fdd, joy0, mspd, cur_midi, has_scsi_rom);

    // 選択されたメニュータグに応じて各機能を即座に実行
    if (tag == 101 && set_wp) {
        // FD1 プロテクトノッチ切替
        set_wp(xh, 0, !wp0);
    } else if (tag == 102 && set_wp) {
        // FD2 プロテクトノッチ切替
        set_wp(xh, 1, !wp1);
    } else if (tag == 111) {
        // ブランク 2HD (.xdf) 新規作成＆FD1挿入
        create_and_insert_blank_disk(0, w);
    } else if (tag == 112) {
        // ブランク 2HD (.xdf) 新規作成＆FD2挿入
        create_and_insert_blank_disk(1, w);
    } else if (tag == 121) {
        create_and_mount_blank_hdd(false, w);
    } else if (tag == 122) {
        create_and_mount_blank_hdd(true, w);
    } else if (tag >= 200 && tag <= 211 && set_ram) {
        // RAM容量切替 (0:1MB, 1:2MB, 2:4MB, 3:6MB, 4:8MB, 5:10MB, 6:12MB) ＋コールドリセット
        set_ram(xh, tag - 200);
        emu->reset();
    } else if (tag >= 250 && tag <= 259 && set_clk) {
        // CPUクロック切替 (0:10MHz 〜 9:50MHz)
        set_clk(xh, tag - 250);
    } else if (tag >= 300 && tag <= 303 && set_joy) {
        // ジョイスティック1種別切替 (0:なし, 1:2ボタン, 2:サイバースティック, 3:6ボタン)
        set_joy(xh, 0, tag - 300);
    } else if (tag >= 350 && tag <= 353 && set_midi) {
        // MIDI音源切替 (0:なし/内蔵FM+ADPCM, 1:MT-32, 2:SC-55) ＋強制コールドリセット
        // (X68000ソフトは起動時にMIDIボード有無を判別するため、切替時は必ずリセットして再認識させる)
        set_midi(xh, tag - 350);
        emu->reset();
    } else if (tag == 401 && set_spd) {
        // FDD高速読み込みモード切替
        set_spd(xh, !fast_fdd);
    } else if (tag == 402) {
        // マウスキャプチャ開始
        set_mouse_capture(w, true);
    } else if (tag >= 411 && tag <= 414 && set_mspd) {
        const int spds[4] = { 64, 128, 205, 280 };
        set_mspd(xh, spds[tag - 411]);
    } else if (tag == 501) {
        // コールドリセット (再起動)
        emu->reset();
    } else if (tag == 502) {
        // スペシャルリセット (NMI割り込み)
#ifdef USE_SPECIAL_RESET
        emu->special_reset();
#else
        emu->reset();
#endif
    } else if (tag == 503) {
        // SRAM初期化 (現在のRAM容量設定は維持) ＋コールドリセット
        if (clr_sram) clr_sram(xh);
        emu->reset();
    }
    if (tag > 0) save_mac_ini();
#else
    (void)w;
#endif
}

int main(int argc, char* argv[]) {
    const char* home = getenv("HOME");
    if (!home) home = ".";
    snprintf(documentDir, sizeof(documentDir), "%s/Downloads", home);
    snprintf(emulatorDir, sizeof(emulatorDir), "%s/Downloads", home);
    snprintf(applicationDir, sizeof(applicationDir), "%s/Downloads", home);
    mkdir(documentDir, 0755);

    std::string help;
#ifdef USE_FLOPPY_DISK
    help += "Cmd+1:FD1 | Cmd+2:FD2 | ";
#endif
#ifdef USE_HARD_DISK
    help += "Cmd+3:HDD | ";
#endif
#ifdef USE_COMPACT_DISC
    help += "Cmd+4:CD | ";
#endif
#ifdef USE_TAPE
    help += "Cmd+5:TAPE | ";
#endif
#ifdef USE_CART
    help += "Cmd+6:CART | ";
#endif
    help += "Cmd+Opt+1..6:Eject | Cmd+Opt+R:Reset | R-Click:Menu";

    printf("=== CSCP Mac ===\n%s\n", help.c_str()); fflush(stdout);
    SDL_SetHint(SDL_HINT_MAC_BACKGROUND_APP, "0");
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_EVENTS) < 0) return 1;

    initialize_config();
    const _TCHAR* ini_path = create_local_path(_T("%s.ini"), _T(CONFIG_NAME));
    printf("[Config] INI path: %s\n", ini_path);
    load_config(ini_path);
    config.romaji_to_kana = false;
    emu = new EMU(nullptr);
#ifdef USE_FLOPPY_DISK
    if (argc >= 2) {
        emu->open_floppy_disk(0, argv[1], 0);
        g_fd_fullpath[0] = argv[1]; fd_name[0] = base_name(argv[1]);
    }
    if (argc >= 3) {
        emu->open_floppy_disk(1, argv[2], 0);
        g_fd_fullpath[1] = argv[2]; fd_name[1] = base_name(argv[2]);
    }
#endif
    restore_x68k_from_ini(argc >= 2, argc >= 3);
    restore_common_from_ini(argc >= 2, argc >= 3);
    // 【仕様・修正理由】起動時の .ini 自動復元でROM未搭載のHDDがスキップされた場合はサイレントに無視し、
    // 立ち上げ直後に警告ダイアログがポップアップするのを防止する(手動D&D/選択時のみ警告を表示)。
    if (emu) emu->message_count = 0;
    save_mac_ini();

    std::string title = "CSCP Mac [" + help + "]";
    SDL_Window* window = SDL_CreateWindow(title.c_str(), SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
        768, 512, SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_INPUT_FOCUS);
    // =========================================================================
    // macOS SDL2 レンダラの垂直同期(V-Sync)有効化
    // 【修正理由・全機種共通】
    // SDL_RENDERER_PRESENTVSYNC を有効化することで、SDL_RenderPresent による画面転送が
    // ディスプレイの垂直帰線期間(V-Blank)に同期し、全画面フェードイン・点滅時に画面が
    // 水平分割されて見えるティアリング(横縞状の段差)を防止する。
    // =========================================================================
    SDL_Renderer* renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    SDL_RaiseWindow(window);
    SDL_StopTextInput();

    int tex_w = 0, tex_h = 0;
    SDL_Texture* texture = NULL;
    std::vector<uint32_t> argb_buf;
    bool running = true;
    // エミュレータ本体の一時停止フラグ (PageDown一発またはCmd+Pでトグル)
    bool emu_paused = false;

    while (running) {
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_QUIT) running = false;
            else if (ev.type == SDL_WINDOWEVENT) {
                if (ev.window.event == SDL_WINDOWEVENT_FOCUS_LOST) {
                    set_mouse_capture(window, false);
                    if (emu->get_osd()) emu->get_osd()->key_lost_focus();
                } else if (ev.window.event == SDL_WINDOWEVENT_FOCUS_GAINED) {
                    SDL_StopTextInput();
                }
            } else if (ev.type == SDL_MOUSEMOTION) {
                if (g_mouse_captured) {
                    Uint32 ms = SDL_GetMouseState(NULL, NULL);
                    bool eff_l = g_mouse_btn_l || ((ms & SDL_BUTTON_LMASK) != 0) || (g_mouse_hold_l > 0);
                    bool eff_r = g_mouse_btn_r || ((ms & SDL_BUTTON_RMASK) != 0) || (g_mouse_hold_r > 0);
                    send_x68k_mouse(ev.motion.xrel, ev.motion.yrel, eff_l, eff_r);
                }
            } else if (ev.type == SDL_MOUSEBUTTONDOWN) {
                SDL_RaiseWindow(window); SDL_StopTextInput();
                if (g_mouse_captured) {
                    if (ev.button.button == SDL_BUTTON_LEFT) {
                        g_mouse_btn_l = true;
                        g_mouse_hold_l = 3;
                    } else if (ev.button.button == SDL_BUTTON_RIGHT) {
                        g_mouse_btn_r = true;
                        g_mouse_hold_r = 3;
                    }
                    bool eff_l = g_mouse_btn_l || (g_mouse_hold_l > 0);
                    bool eff_r = g_mouse_btn_r || (g_mouse_hold_r > 0);
                    printf("[MOUSE_BTN] DOWN btn=%d -> L=%d R=%d\n", ev.button.button, eff_l ? 1 : 0, eff_r ? 1 : 0);
                    fflush(stdout);
                    send_x68k_mouse(0, 0, eff_l, eff_r);
                } else {
                    if (ev.button.button == SDL_BUTTON_RIGHT) open_context_menu(window);
#ifdef USE_MOUSE
                    else if (ev.button.button == SDL_BUTTON_LEFT) {
                        set_mouse_capture(window, true);
                    }
#else
                    else if (ev.button.button == SDL_BUTTON_LEFT && strcmp(CONFIG_NAME, "x68000") == 0) {
                        set_mouse_capture(window, true);
                    }
#endif
                }
            } else if (ev.type == SDL_MOUSEBUTTONUP) {
                if (g_mouse_captured) {
                    if (ev.button.button == SDL_BUTTON_LEFT) g_mouse_btn_l = false;
                    else if (ev.button.button == SDL_BUTTON_RIGHT) g_mouse_btn_r = false;
                    bool eff_l = g_mouse_btn_l || (g_mouse_hold_l > 0);
                    bool eff_r = g_mouse_btn_r || (g_mouse_hold_r > 0);
                    send_x68k_mouse(0, 0, eff_l, eff_r);
                }
            } else if (ev.type == SDL_KEYDOWN) {
                SDL_Scancode sc = ev.key.keysym.scancode;
                SDL_Keycode sym = ev.key.keysym.sym;
                const Uint8* ks = SDL_GetKeyboardState(NULL);
                bool is_cmd = ks[SDL_SCANCODE_LGUI] || ks[SDL_SCANCODE_RGUI] || ((ev.key.keysym.mod & KMOD_GUI) != 0);
                bool is_shift = ks[SDL_SCANCODE_LSHIFT] || ks[SDL_SCANCODE_RSHIFT] || ((ev.key.keysym.mod & KMOD_SHIFT) != 0);

                if (sc == SDL_SCANCODE_LGUI || sc == SDL_SCANCODE_RGUI) continue;

                bool is_opt = ks[SDL_SCANCODE_LALT] || ks[SDL_SCANCODE_RALT] || ((ev.key.keysym.mod & KMOD_ALT) != 0);
                bool is_ctrl = ks[SDL_SCANCODE_LCTRL] || ks[SDL_SCANCODE_RCTRL] || ((ev.key.keysym.mod & KMOD_CTRL) != 0);
                // マウスキャプチャ切替/解除 (Cmdを使わないためmacOSのウィンドウ最小化と競合しない)
                // ・Option + M または F12: キャプチャ ON/OFF トグル
                // ・Ctrl + Option 同時押し: キャプチャ即座に解除
                if (ev.key.repeat == 0) {
                    if ((is_opt && !is_cmd && !is_ctrl && sc == SDL_SCANCODE_M) ||
                        (!is_cmd && (sc == SDL_SCANCODE_F12 || sym == SDLK_F12))) {
                        set_mouse_capture(window, !g_mouse_captured);
                        continue;
                    }
                    if (g_mouse_captured && is_ctrl && is_opt && !is_cmd) {
                        set_mouse_capture(window, false);
                        continue;
                    }
                }
                // PageDown一発でエミュレータ本体を一時停止/再開 (Cmd+Pも対応)
                if (((sc == SDL_SCANCODE_PAGEDOWN && !is_cmd && !is_ctrl && !is_opt && !is_shift) ||
                     (is_cmd && !is_ctrl && !is_opt && !is_shift && sc == SDL_SCANCODE_P)) && ev.key.repeat == 0) {
                    emu_paused = !emu_paused;
                    if (!emu_paused) {
                        // ポーズ解除時はデバッグでOFFにしていたレイヤ表示をすべて初期状態(全ON)に戻す
                        typedef void (*ResetDbgFn)();
                        static ResetDbgFn reset_dbg = (ResetDbgFn)dlsym(RTLD_DEFAULT, "x68k_reset_dbg_layer");
                        if (reset_dbg) reset_dbg();
                    }
                    if (emu_paused) {
                        typedef void (*PipeFn)();
                        static PipeFn pipe_fn = (PipeFn)dlsym(RTLD_DEFAULT, "x68k_trigger_pipe_chk");
                        if (pipe_fn) pipe_fn();
                    }
                    printf("[PAUSE] %s\n", emu_paused ? "PAUSED" : "RESUMED (All Layers ON)");
                    fflush(stdout);
                    continue;
                }
                // Apple JIS(MB110J/A) 6キーブロック対応デバッグレイヤ切替 (ポーズ中のみ有効・誤操作防止)
                // Delete(⌦): BG/SP ON/OFF, Home: Graphic ON/OFF, End: BG0 ON/OFF, PageUp: Text ON/OFF
                if (emu_paused && !is_cmd && !is_ctrl && !is_opt) {
                    int dbg_mode = -1;
                    if (sc == SDL_SCANCODE_DELETE || sym == SDLK_DELETE) dbg_mode = 0;
                    else if (sc == SDL_SCANCODE_HOME || sym == SDLK_HOME) dbg_mode = 1;
                    else if (sc == SDL_SCANCODE_END || sym == SDLK_END) dbg_mode = 2;
                    else if (sc == SDL_SCANCODE_PAGEUP || sym == SDLK_PAGEUP) dbg_mode = 3;
                    if (dbg_mode >= 0) {
                        if (ev.key.repeat == 0) {
                            typedef bool (*Fn)(int);
                            static Fn fn = (Fn)dlsym(RTLD_DEFAULT, "x68k_toggle_dbg_layer");
                            if (fn) {
                                bool is_on = fn(dbg_mode);
                                const char* names[4] = { "BG/SP (Delete)", "Graphic (Home)", "BG0 (End)", "Text (PageUp)" };
                                printf("[DBG] Toggle %s -> %s\n", names[dbg_mode], is_on ? "ON" : "OFF");
                                fflush(stdout);
                            }
                        }
                        continue;
                    }
                    // テンキー 0〜3 で Graphic Page 0〜3 をダイレクト切替 (同番号再押下で通常表示へ復帰)
                    int dbg_page = -1;
                    if (sc == SDL_SCANCODE_KP_0 || sym == SDLK_KP_0) dbg_page = 0;
                    else if (sc == SDL_SCANCODE_KP_1 || sym == SDLK_KP_1) dbg_page = 1;
                    else if (sc == SDL_SCANCODE_KP_2 || sym == SDLK_KP_2) dbg_page = 2;
                    else if (sc == SDL_SCANCODE_KP_3 || sym == SDLK_KP_3) dbg_page = 3;
                    if (dbg_page >= 0) {
                        if (ev.key.repeat == 0) {
                            typedef int (*PageFn)(int);
                            static PageFn pfn = (PageFn)dlsym(RTLD_DEFAULT, "x68k_toggle_dbg_grp_page");
                            if (pfn) {
                                int active_pg = pfn(dbg_page);
                                if (active_pg >= 0) {
                                    printf("[DBG] Graphic Page -> Page %d (Tenkey %d)\n", active_pg, dbg_page);
                                } else {
                                    printf("[DBG] Graphic Page -> Normal (Auto)\n");
                                }
                                fflush(stdout);
                            }
                        }
                        continue;
                    }
                }
                if (is_cmd && !is_ctrl) {
                    if (is_opt && sc == SDL_SCANCODE_R) {
#ifdef USE_SPECIAL_RESET
                        // 【修正意図】Cmd+Option+Shift+R はスペシャルリセット(NMI)、Cmd+Option+R はコールドリセット(リセットのみ)を実行する
                        // (以前は reset() 直後に special_reset() まで呼んでいたため、起動直後にNMI割り込みが発生していた)
                        if (is_shift) { printf("[CMD] Special Reset\n"); emu->special_reset(); }
                        else { printf("[CMD] Cold Reset\n"); emu->reset(); }
#else
                        printf("[CMD] Reset\n"); emu->reset();
#endif

                    } else if (is_opt && is_shift && sc == SDL_SCANCODE_M) {
#ifdef USE_MONITOR_TYPE
                        config.monitor_type = (config.monitor_type + 1) % USE_MONITOR_TYPE; emu->update_config();
#endif
#ifdef USE_SPECIAL_RESET
                        emu->special_reset();
#else
                        emu->reset();
#endif
                    } else if (sc >= SDL_SCANCODE_1 && sc <= SDL_SCANCODE_7) {
                        int s = sc - SDL_SCANCODE_1;
#ifdef USE_FLOPPY_DISK
                        if (is_opt && is_shift && (s == 0 || (s == 1 && USE_FLOPPY_DISK >= 2))) create_and_insert_blank_disk(s, window);
                        else if (s == 0 || (s == 1 && USE_FLOPPY_DISK >= 2)) {
                            if (is_opt) { emu->close_floppy_disk(s); g_fd_fullpath[s].clear(); fd_name[s].clear(); save_mac_ini(); }
                            else if (!is_shift) {
                                std::string def_d = !g_last_fd_dir.empty() ? g_last_fd_dir : get_media_fixed_dir("DISK");
                                std::string p = open_mac_file_dialog(s==0?"FD1":"FD2", def_d.c_str()); focus_sdl_window(window);
                                if (!p.empty()) { emu->open_floppy_disk(s, p.c_str(), 0); g_fd_fullpath[s] = p; fd_name[s] = base_name(p); std::string pd = get_parent_dir(p); if (!pd.empty()) g_last_fd_dir = pd; save_mac_ini(); }
                            }
                        }
#endif
#ifdef USE_HARD_DISK
                        if (s == 2) {
                            int hd = (is_shift && USE_HARD_DISK >= 2) ? 1 : 0;
                            if (is_opt) { emu->close_hard_disk(hd); g_hdd_fullpath[hd].clear(); hdd_name[hd].clear(); save_mac_ini(); }
                            else {
                                std::string p = open_mac_file_dialog(hd==0?"HD1":"HD2", get_media_fixed_dir("HDD").c_str()); focus_sdl_window(window);
                                if (!p.empty()) { emu->open_hard_disk(hd, p.c_str()); g_hdd_fullpath[hd] = p; hdd_name[hd] = base_name(p); save_mac_ini(); }
                            }
                        }
#endif
#ifdef USE_COMPACT_DISC
                        if (s == 3) {
                            if (is_opt) { emu->close_compact_disc(0); g_cd_fullpath.clear(); cd_name.clear(); }
                            else if (!is_shift) { std::string p = open_mac_file_dialog("CD", get_media_fixed_dir("CD").c_str()); focus_sdl_window(window); if (!p.empty()) { emu->open_compact_disc(0, p.c_str()); g_cd_fullpath = p; cd_name = base_name(p); } }
                        }
#endif
#ifdef USE_TAPE
                        if (s == 4) {
                            if (is_opt) { emu->close_tape(0); g_tape_fullpath.clear(); tape_name.clear(); }
                            else if (!is_shift) {
                                std::string def_d = !g_last_tape_dir.empty() ? g_last_tape_dir : get_media_fixed_dir("TAPE");
                                std::string p = open_mac_file_dialog("TAPE", def_d.c_str()); focus_sdl_window(window);
                                if (!p.empty()) { emu->play_tape(0, p.c_str()); g_tape_fullpath = p; tape_name = base_name(p); std::string pd = get_parent_dir(p); if (!pd.empty()) g_last_tape_dir = pd; save_mac_ini(); }
                            }
                        }
#endif
#ifdef USE_CART
                        if (s == 5) {
                            int cd = (is_shift && USE_CART >= 2) ? 1 : 0;
                            if (is_opt) { emu->close_cart(cd); g_cart_fullpath[cd].clear(); cart_name[cd].clear(); }
                            else { std::string p = open_mac_file_dialog(USE_CART>=2?(cd==0?"CART1":"CART2"):"CART", get_media_fixed_dir("CART").c_str()); focus_sdl_window(window); if (!p.empty()) { emu->open_cart(cd, p.c_str()); g_cart_fullpath[cd] = p; cart_name[cd] = base_name(p); } }
                        }
#endif
#ifdef USE_QUICK_DISK
                        if (s == 6) {
                            if (is_opt) { emu->close_quick_disk(0); g_qd_fullpath.clear(); qd_name.clear(); }
                            else if (!is_shift) { std::string p = open_mac_file_dialog("QD", get_media_fixed_dir("DISK").c_str()); focus_sdl_window(window); if (!p.empty()) { emu->open_quick_disk(0, p.c_str()); g_qd_fullpath = p; qd_name = base_name(p); save_mac_ini(); } }
                        }
#endif
                    }
                    continue;
                }
                bool ext = false, rep = (ev.key.repeat != 0);
                int vk = (sc == SDL_SCANCODE_LANG1) ? 0x15 : sdl_to_vk(sym, sc, &ext);
                if (is_ctrl && !is_cmd && sc >= SDL_SCANCODE_1 && sc <= SDL_SCANCODE_0) {
                    emu->key_up(VK_CONTROL, false);
                    emu->key_up(VK_MENU, false);
                    vk = VK_F1 + (sc - SDL_SCANCODE_1);
                } else if (is_opt && !is_cmd && !is_ctrl) {
                    if (sc >= SDL_SCANCODE_1 && sc <= SDL_SCANCODE_5) vk = 0x80 + (sc - SDL_SCANCODE_1);
                    else if (sc == SDL_SCANCODE_ESCAPE) vk = VK_PAUSE;
                    else if (sc == SDL_SCANCODE_C) vk = VK_SNAPSHOT;
                    else if (sc == SDL_SCANCODE_H) vk = VK_F12;
                    else if (sc == SDL_SCANCODE_SPACE) vk = 0x19;
                    else if (sc == SDL_SCANCODE_S) vk = 0x7C;
                    else if (sc == SDL_SCANCODE_T) vk = 0x7D;
                    else if (sc == SDL_SCANCODE_L) vk = 0x86;
                    else if (sc == SDL_SCANCODE_D) vk = 0x87;
                    else if (sc == SDL_SCANCODE_J) vk = 0x85;
                    else if (sc == SDL_SCANCODE_I) { vk = VK_INSERT; ext = true; }
                    else if (sc == SDL_SCANCODE_BACKSPACE || sc == SDL_SCANCODE_DELETE) vk = 0x14;
                    else if (sc == SDL_SCANCODE_DOWN) { vk = VK_NEXT; ext = true; }
                }
                if (vk != 0) {
                    
                    if (vk == 0x15) {
                        if (rep) continue;
                        if (is_shift) {
                            set_mac_romaji_mode(emu, !g_romaji_mode);
                            printf("[ROMAJI-KANA] %s\n", g_romaji_mode ? "ON (Shift+Kana)" : "OFF");
                        } else {
                            if (g_romaji_mode) set_mac_romaji_mode(emu, false);
                            g_kana_locked = !g_kana_locked;
                            printf("[KANA] %s (0x15)\n", g_kana_locked ? "ON" : "OFF");
                            g_key_queue.push_back({0x15, false, 2});
                        }
                        continue;
                    }
                    if (g_romaji_mode && !is_cmd) {
                        if (!rep && process_romaji_key(emu, vk)) continue;
                    } else if (g_kana_locked && !is_cmd) {
                        KanaStroke ks_out;
                        if (translate_jis_kana_to_vm(vk, is_shift, ks_out)) {
                            if (!rep) send_vk_tap(emu, ks_out.vk, ks_out.shift);
                            continue;
                        }
                    }
                    printf("[KEY_DOWN] sc=%d sym=%d vk=0x%02X\n", sc, sym, vk);
                    emu->key_down(vk, ext, rep);
                }
            }
            if (ev.type == SDL_KEYUP) {
                if (g_romaji_mode) {
                    SDL_Keycode usym = ev.key.keysym.sym;
                    if ((usym >= 'a' && usym <= 'z') || usym == SDLK_MINUS) continue;
                } else if (g_kana_locked) {
                    bool dummy_ext = false;
                    int uvk = sdl_to_vk(ev.key.keysym.sym, ev.key.keysym.scancode, &dummy_ext);
                    KanaStroke dummy_ks;
                    if (uvk && (translate_jis_kana_to_vm(uvk, false, dummy_ks) || translate_jis_kana_to_vm(uvk, true, dummy_ks))) continue;
                }
                if (ev.key.keysym.scancode == SDL_SCANCODE_LANG1) continue;
                bool ext = false;
                SDL_Scancode usc = ev.key.keysym.scancode;
                int vk = sdl_to_vk(ev.key.keysym.sym, usc, &ext);
                const Uint8* uks = SDL_GetKeyboardState(NULL);
                if ((uks[SDL_SCANCODE_LCTRL] || uks[SDL_SCANCODE_RCTRL]) && usc >= SDL_SCANCODE_1 && usc <= SDL_SCANCODE_0) {
                    vk = VK_F1 + (usc - SDL_SCANCODE_1);
                }
                if ((uks[SDL_SCANCODE_LALT] || uks[SDL_SCANCODE_RALT])) {
                    if (usc >= SDL_SCANCODE_1 && usc <= SDL_SCANCODE_5) vk = 0x80 + (usc - SDL_SCANCODE_1);
                    else if (usc == SDL_SCANCODE_ESCAPE) vk = VK_PAUSE;
                    else if (usc == SDL_SCANCODE_C) vk = VK_SNAPSHOT;
                    else if (usc == SDL_SCANCODE_H) vk = VK_F12;
                    else if (usc == SDL_SCANCODE_SPACE) vk = 0x19;
                    else if (usc == SDL_SCANCODE_S) vk = 0x7C;
                    else if (usc == SDL_SCANCODE_T) vk = 0x7D;
                    else if (usc == SDL_SCANCODE_L) vk = 0x86;
                    else if (usc == SDL_SCANCODE_D) vk = 0x87;
                    else if (usc == SDL_SCANCODE_J) vk = 0x85;
                    else if (usc == SDL_SCANCODE_I) { vk = VK_INSERT; ext = true; }
                    else if (usc == SDL_SCANCODE_BACKSPACE || usc == SDL_SCANCODE_DELETE) vk = 0x14;
                    else if (usc == SDL_SCANCODE_DOWN) { vk = VK_NEXT; ext = true; }
                }
                if (vk) {
                    emu->key_up(vk, ext);
                }
            } else if (ev.type == SDL_DROPFILE) {
                // =========================================================================
                // 全機種共通ドラッグ＆ドロップ（D&D）メディア振り分け処理
                // 【仕様・修正理由】
                // ・get_ext_lower() により拡張子を小文字正規化（.gz 二重拡張子も展開後拡張子で判定）し、
                //   大文字（.XDF / .D88 / .HDF / .ROM / .TAP 等）・小文字・混在のいずれでも
                //   全機種の対応ドライブへ確実に挿入する。
                // ・FD専用拡張子を判定することで、FDとカートリッジの両方を備える機種（MSX/PC-88/FM-7等）でも
                //   FDイメージがカートリッジに誤認識されたり、逆に未知の拡張子がFDに誤挿入されるのを防ぐ。
                // =========================================================================
                char* d = ev.drop.file; std::string ext = get_ext_lower(d);
                const Uint8* dks = SDL_GetKeyboardState(NULL);
                bool cg_shift = false;
                {
                    typedef uint64_t (*CGFlagsFn)(int32_t);
                    static CGFlagsFn fn = (CGFlagsFn)dlsym(RTLD_DEFAULT, "CGEventSourceFlagsState");
                    if (fn) cg_shift = (fn(1) & 0x00020000ULL) != 0;
                }
                bool sft = (cg_shift || dks[SDL_SCANCODE_LSHIFT] || dks[SDL_SCANCODE_RSHIFT] || ((SDL_GetModState() & KMOD_SHIFT) != 0)); bool ok = false;
                // FD専用拡張子判定（disk.cpp / emu.cpp 対応全形式・大文字小文字共通）
                bool is_fd_ext = (ext==".d88"||ext==".d8e"||ext==".d77"||ext==".1dd"||ext==".td0"||ext==".imd"||
                                  ext==".dsk"||ext==".nfd"||ext==".fdi"||ext==".hdm"||ext==".hd5"||ext==".hd4"||
                                  ext==".hdb"||ext==".dd9"||ext==".dd6"||ext==".xdf"||ext==".dim"||ext==".2d"||
                                  ext==".sf7"||ext==".dup"||ext==".2hd"||ext==".tfd"||ext==".vfd");
#ifdef USE_HARD_DISK
                if (!ok && (ext==".hdf"||ext==".hds"||ext==".nhd"||ext==".vhd"||ext==".hdd"||ext==".hdi")) {
                    int hd = (sft && USE_HARD_DISK >= 2) ? 1 : 0;
                    emu->open_hard_disk(hd, d); g_hdd_fullpath[hd] = d; hdd_name[hd] = base_name(d); save_mac_ini(); ok = true;
                }
#endif
#ifdef USE_COMPACT_DISC
                // CD-ROMイメージ判定（.img はFD非搭載機種またはFD専用拡張子でない場合CDとして扱う）
                if (!ok && (ext==".iso"||ext==".cue"||ext==".ccd"||ext==".mds"||ext==".sub"||ext==".cdm"||
                            (!is_fd_ext && ext==".img"))) {
                    emu->open_compact_disc(0, d); g_cd_fullpath = d; cd_name = base_name(d); save_mac_ini(); ok = true;
                }
#endif
#ifdef USE_QUICK_DISK
                if (!ok && (ext==".qdf"||ext==".q20")) {
                    emu->open_quick_disk(0, d); g_qd_fullpath = d; qd_name = base_name(d);
                    std::string pd = get_parent_dir(d); if (!pd.empty()) { g_last_fd_dir = pd; g_last_media_dir = pd; }
                    save_mac_ini(); ok = true;
                }
#endif
#ifdef USE_TAPE
                // カセットテープイメージ判定（datarec.cpp / 各機種CMT対応全形式）
                if (!ok && (ext==".tap"||ext==".t88"||ext==".t77"||ext==".p6"||ext==".p6t"||ext==".mzt"||ext==".mzf"||
                            ext==".m12"||ext==".mtw"||ext==".mti"||ext==".cmt"||ext==".wav"||ext==".cas"||ext==".tzx")) {
                    emu->play_tape(0, d); g_tape_fullpath = d; tape_name = base_name(d);
                    std::string pd = get_parent_dir(d); if (!pd.empty()) { g_last_tape_dir = pd; g_last_media_dir = pd; }
                    save_mac_ini(); ok = true;
                }
#endif
#ifdef USE_CART
                // カートリッジ / ROM / メモリイメージ判定（全機種対応拡張子）
                if (!ok && (ext==".rom"||ext==".bin"||ext==".hex"||ext==".col"||ext==".sg"||ext==".sc"||
                            ext==".sms"||ext==".gg"||ext==".mx1"||ext==".mx2"||ext==".n80"||ext==".nes"||
                            ext==".sfc"||ext==".smc"||ext==".gb"||ext==".gbc"||ext==".pce"||ext==".md"||
                            ext==".gen"||ext==".32x"||ext==".ngp"||ext==".ws"||ext==".wsc"||ext==".lnx"||
                            ext==".vec"||ext==".a26"||ext==".int"||ext==".o2"||ext==".crt"||ext==".ic1"||ext==".ic2")) {
                    int cd = (sft && USE_CART >= 2) ? 1 : 0;
                    emu->open_cart(cd, d); g_cart_fullpath[cd] = d; cart_name[cd] = base_name(d); save_mac_ini(); ok = true;
                }
#endif
#ifdef USE_FLOPPY_DISK
                // フロッピーディスクイメージ判定（明示的FD拡張子、または .img 等の汎用ディスクイメージ）
                if (!ok && (is_fd_ext || ext==".img" || ext==".dat")) {
                    int fd = (sft && USE_FLOPPY_DISK >= 2) ? 1 : 0;
                    emu->open_floppy_disk(fd, d, 0); g_fd_fullpath[fd] = d; fd_name[fd] = base_name(d);
                    std::string pd = get_parent_dir(d); if (!pd.empty()) { g_last_fd_dir = pd; g_last_media_dir = pd; }
                    save_mac_ini(); ok = true;
                }
#endif
                SDL_free(d);
            }
        }
        static int title_tick = 0;
        if (++title_tick >= 6) {
            title_tick = 0;
            std::string st = "CSCP Mac";
#ifdef USE_FLOPPY_DISK
            {
                uint32_t acc = emu->is_floppy_disk_accessed(); int cnt = (USE_FLOPPY_DISK >= 2) ? 2 : 1;
                for (int i = 0; i < cnt; i++) {
                    bool ins = emu->is_floppy_disk_inserted(i);
                    if (!ins) {
                        if (!fd_name[i].empty()) fd_name[i].clear();
                    } else {
                        // 【修正理由】ディスク入れ替え遅延挿入完了時や自動マウント時でもタイトルバーに"Disk"ではなく実ファイル名を表示するため、
                        // EMU側の実マウントパス(get_floppy_disk_path)からファイル名を同期補完する(全機種共通)
                        const _TCHAR* ep = emu->get_floppy_disk_path(i);
                        if (ep && ep[0] != '\0' && g_fd_fullpath[i] != ep) {
                            g_fd_fullpath[i] = ep;
                            fd_name[i] = base_name(ep);
                        } else if (fd_name[i].empty() && ep && ep[0] != '\0') {
                            fd_name[i] = base_name(ep);
                        }
                    }
                    const char* led = ((acc & (1 << i)) != 0) ? "🔴" : (ins ? "🟢" : "⚪");
                    bool wp = !ins; void* xh = get_x68k_handle();
                    if (xh) { static auto is_wp = (bool(*)(void*,int))dlsym(RTLD_DEFAULT, "xm6_is_fdd_protect"); if (is_wp) wp = is_wp(xh, i); }
                    else if (ins) wp = emu->is_floppy_disk_protected(i);
                    char buf[128]; snprintf(buf, sizeof(buf), " | FD%d(%d):[%s%s]%s", i+1, i+1, led, wp?"🔒":"", ins?(fd_name[i].empty()?"Disk":fd_name[i].c_str()):"---"); st += buf;
                }
            }
#endif
#ifdef USE_HARD_DISK
            {
                uint32_t hacc = emu->is_hard_disk_accessed(); int cnt = (USE_HARD_DISK >= 2) ? 2 : 1;
                const char* hb = "HD";
                void* xh = get_x68k_handle();
                if (xh) { static auto gt = (int(*)(void*))dlsym(RTLD_DEFAULT, "xm6_get_hdd_type"); if (gt) hb = (gt(xh)==1)?"SCSI":"SASI"; }
                for (int i = 0; i < cnt; i++) {
                    // 【仕様・修正理由】SASI.ROM/SCSI.ROM/IDE.ROM が全て未搭載の環境では
                    // タイトルバーから HD1/HD2 表示を除外し、HDD利用可能と誤認させないようにする。
                    if (!emu->is_hard_disk_connected(i)) continue;
                    bool ins = emu->is_hard_disk_inserted(i);
                    if (!ins) {
                        if (!hdd_name[i].empty()) hdd_name[i].clear();
                    } else if (hdd_name[i].empty()) {
                        // 【仕様・修正理由】自動マウント時や遅延マウント完了時でもタイトルバーに実HDDファイル名を表示する
                        if (!g_hdd_fullpath[i].empty()) hdd_name[i] = base_name(g_hdd_fullpath[i]);
                        else if (config.last_hard_disk_path[i][0] != '\0') { g_hdd_fullpath[i] = config.last_hard_disk_path[i]; hdd_name[i] = base_name(config.last_hard_disk_path[i]); }
                    }
                    const char* led = (ins && ((hacc & (1 << i)) != 0)) ? "🔴" : (ins ? "🟢" : "⚪");
                    char buf[128]; snprintf(buf, sizeof(buf), i==0 ? " | %s%d(3):[%s]%s" : " | %s%d(S+3):[%s]%s", hb, i+1, led, ins?(hdd_name[i].empty()?"HDD":hdd_name[i].c_str()):"---"); st += buf;
                }
            }
#endif
#ifdef USE_COMPACT_DISC
            {
                bool ins = emu->is_compact_disc_inserted(0); if (!ins && !cd_name.empty()) { g_cd_fullpath.clear(); cd_name.clear(); }
                st += std::string(" | CD(4):[") + ((ins && emu->is_compact_disc_accessed()) ? "🔴" : (ins ? "🟢" : "⚪")) + "🔒]" + (ins ? cd_name : "---");
            }
#endif
#ifdef USE_TAPE
            {
                bool ins = emu->is_tape_inserted(0); if (!ins && !tape_name.empty()) { tape_name.clear(); g_tape_fullpath.clear(); }
                const char* led = ins ? (emu->is_tape_playing(0) ? "🔴▶" : "🟢■") : "⚪";
                bool wp = (!ins || g_tape_fullpath.empty() || !cscp_is_disk_writable_allowed(g_tape_fullpath.c_str()));
                st += std::string(" | TAPE(5):[") + led + (wp?"🔒":"") + "]" + (ins ? tape_name : "---");
            }
#endif
#ifdef USE_CART
            {
                int cnt = (USE_CART >= 2) ? 2 : 1;
                for (int i = 0; i < cnt; i++) {
                    bool ins = emu->is_cart_inserted(i); if (!ins && !cart_name[i].empty()) { cart_name[i].clear(); g_cart_fullpath[i].clear(); }
                    const char* led = ins ? "🟢" : "⚪";
                    bool wp = (!ins || g_cart_fullpath[i].empty() || !cscp_is_disk_writable_allowed(g_cart_fullpath[i].c_str()));
                    char buf[128];
                    if (cnt >= 2) snprintf(buf, sizeof(buf), i==0 ? " | CART%d(6):[%s%s]%s" : " | CART%d(S+6):[%s%s]%s", i+1, led, wp?"🔒":"", ins?cart_name[i].c_str():"---");
                    else snprintf(buf, sizeof(buf), " | CART(6):[%s%s]%s", led, wp?"🔒":"", ins?cart_name[0].c_str():"---");
                    st += buf;
                }
            }
#endif
#ifdef USE_QUICK_DISK
            {
                bool ins = emu->is_quick_disk_inserted(0); if (!ins && !qd_name.empty()) { qd_name.clear(); g_qd_fullpath.clear(); }
                const char* led = (ins && emu->is_quick_disk_accessed()) ? "🔴" : (ins ? "🟢" : "⚪");
                bool wp = (!ins || g_qd_fullpath.empty() || !cscp_is_disk_writable_allowed(g_qd_fullpath.c_str()));
                st += std::string(" | QD(7):[") + led + (wp?"🔒":"") + "]" + (ins ? qd_name : "---");
            }
#endif
            SDL_SetWindowTitle(window, st.c_str());
            std::string btm = " ";
            if (g_romaji_mode) btm += g_romaji_buf.empty() ? "[ローマ字カナ]" : ("[ローマ字カナ:" + g_romaji_buf + "]");
            else if (g_kana_locked) btm += "[カナ]";
            else btm += "[ABC]";
            {
                static const char* midi_tags[4] = { "MIDI:OFF", "MIDI:MT-32", "MIDI:GM", "MIDI:GS" };
                void* xh_clk = get_x68k_handle();
                if (xh_clk) {
                    static auto get_clk = (int(*)(void*))dlsym(RTLD_DEFAULT, "xm6_get_cpu_clock");
                    if (get_clk) {
                        static const char* clk_tags[10] = { "10MHz", "12MHz", "15MHz", "16MHz", "17.4MHz", "20MHz", "24MHz", "25MHz", "33MHz", "50MHz" };
                        int ci = get_clk(xh_clk); if (ci < 0) ci = 0; if (ci > 9) ci = 9;
                        btm += std::string(" | [") + clk_tags[ci] + "]";
                    }
                    static auto get_ram_tb = (int(*)(void*))dlsym(RTLD_DEFAULT, "xm6_get_ram_size");
                    if (get_ram_tb) {
                        int ri = get_ram_tb(xh_clk); if (ri < 0) ri = 0; if (ri > 11) ri = 11;
                        char rbuf[16]; snprintf(rbuf, sizeof(rbuf), "[%dMB]", ri + 1); btm += rbuf;
                    }
                    static auto get_xm6_midi = (int(*)(void*))dlsym(RTLD_DEFAULT, "xm6_get_midi_mode");
                    if (get_xm6_midi) {
                        int mi = get_xm6_midi(xh_clk); if (mi >= 0 && mi <= 3) btm += std::string(" | [") + midi_tags[mi] + "]";
                    }
                } else {
#ifdef USE_CPU_TYPE
                    // 【設計意図】下部ステータスバーにCPU種別と動作クロックをX68000と統一された独立バッジで表示する
#if defined(_PC9801RA)
                    static const char* kBtmArch[4] = { "80386", "80386", "V30", "V30" };
                    static const char* kBtmClk[4]  = { "20MHz", "16MHz", "10MHz", "8MHz" };
                    if (config.cpu_type >= 0 && config.cpu_type < 4) {
                        btm += std::string(" | [") + kBtmArch[config.cpu_type] + "][" + kBtmClk[config.cpu_type] + "]";
                    }
#elif defined(_PC9801VX)
                    static const char* kBtmArch[4] = { "80286", "80286", "V30", "V30" };
                    static const char* kBtmClk[4]  = { "10MHz", "8MHz", "10MHz", "8MHz" };
                    if (config.cpu_type >= 0 && config.cpu_type < 4) {
                        btm += std::string(" | [") + kBtmArch[config.cpu_type] + "][" + kBtmClk[config.cpu_type] + "]";
                    }
#elif defined(_PC9801RL)
                    btm += (config.cpu_type == 0) ? " | [80386][20MHz]" : " | [80386][16MHz]";
#elif defined(_PC9801VM) || defined(_PC9801DO) || defined(_PC98XL)
                    btm += (config.cpu_type == 0) ? " | [10MHz]" : " | [8MHz]";
#elif defined(_PC98DOPLUS)
                    btm += (config.cpu_type == 0) ? " | [V33A][16MHz]" : " | [V33A][8MHz]";
#elif defined(_PC9801E)
                    btm += (config.cpu_type == 0) ? " | [8MHz]" : " | [5MHz]";
#else
                    char cbuf[24]; snprintf(cbuf, sizeof(cbuf), " | [CPU:%d]", config.cpu_type); btm += cbuf;
#endif
#endif
#ifdef USE_MIDI
                    static auto get_cmidi = (int(*)())dlsym(RTLD_DEFAULT, "cscp_get_common_midi_mode");
                    if (get_cmidi) {
                        int mi = get_cmidi(); if (mi >= 0 && mi <= 3) btm += std::string(" | [") + midi_tags[mi] + "]";
                    }
#endif
                }
            }
            if (g_mouse_captured) btm += " | [MOUSE:Opt+M/F12解除]";
            if (emu_paused) btm += " | [PAUSE]";
#ifdef __APPLE__
            { int sw = 0, sh = 0; SDL_GetWindowSize(window, &sw, &sh); update_mac_bottom_status(btm.c_str(), sw); }
#endif
        }
        uint64_t frame_start = SDL_GetPerformanceCounter();
        static int active_vk = 0;
        static bool active_shift = false;
        static int active_rem = 0;
        if (active_rem > 0) {
            if (--active_rem == 0 && active_vk != 0) {
                emu->key_up(active_vk, false);
                if (active_shift) emu->key_up(0x10, false);
                active_vk = 0;
            }
        } else if (!g_key_queue.empty()) {
            QueuedKey qk = g_key_queue.front();
            g_key_queue.pop_front();
            active_vk = qk.vk;
            active_shift = qk.shift;
            active_rem = qk.hold_frames;
            if (active_shift) emu->key_down(0x10, false, false);
            emu->key_down(active_vk, false, false);
        }
        if (emu && emu->get_osd()) {
            uint32_t* jb = emu->get_osd()->get_joy_buffer();
            if (jb) {
                const Uint8* ks = SDL_GetKeyboardState(NULL);
                bool mod_on = ks[SDL_SCANCODE_LGUI] || ks[SDL_SCANCODE_RGUI] || ks[SDL_SCANCODE_LALT] || ks[SDL_SCANCODE_RALT] || ks[SDL_SCANCODE_LCTRL] || ks[SDL_SCANCODE_RCTRL];
                uint32_t j0 = 0;
                if (!mod_on) {
                    if (ks[SDL_SCANCODE_UP] || ks[SDL_SCANCODE_KP_8] || ks[SDL_SCANCODE_KP_7] || ks[SDL_SCANCODE_KP_9])    j0 |= 0x01;
                    if (ks[SDL_SCANCODE_DOWN] || ks[SDL_SCANCODE_KP_2] || ks[SDL_SCANCODE_KP_1] || ks[SDL_SCANCODE_KP_3])  j0 |= 0x02;
                    if (ks[SDL_SCANCODE_LEFT] || ks[SDL_SCANCODE_KP_4] || ks[SDL_SCANCODE_KP_7] || ks[SDL_SCANCODE_KP_1])  j0 |= 0x04;
                    if (ks[SDL_SCANCODE_RIGHT] || ks[SDL_SCANCODE_KP_6] || ks[SDL_SCANCODE_KP_9] || ks[SDL_SCANCODE_KP_3]) j0 |= 0x08;
                    if (ks[SDL_SCANCODE_Z] || ks[SDL_SCANCODE_SPACE]) j0 |= 0x10;
                    if (ks[SDL_SCANCODE_X])     j0 |= 0x20;
                }
                // マウスキャプチャ中は左/右クリックをジョイスティック1のトリガA/Bにも連動させる
                // (X68000用マウス対応ゲームの多くがクリック判定にPPIジョイスティックポート1を参照するため)
                if (g_mouse_captured && strcmp(CONFIG_NAME, "x68000") == 0) {
                    Uint32 ms = SDL_GetMouseState(NULL, NULL);
                    if (g_mouse_btn_l || ((ms & SDL_BUTTON_LMASK) != 0) || (g_mouse_hold_l > 0)) j0 |= 0x10;
                    if (g_mouse_btn_r || ((ms & SDL_BUTTON_RMASK) != 0) || (g_mouse_hold_r > 0)) j0 |= 0x20;
                    if (ks[SDL_SCANCODE_C])     j0 |= 0x40;
                    if (ks[SDL_SCANCODE_V])     j0 |= 0x80;
                }
                jb[0] = j0;
            }
        }
        // キャプチャ中は毎フレーム物理マウスボタン状態も同期する
        if (g_mouse_captured) {
            if (g_mouse_hold_l > 0) g_mouse_hold_l--;
            if (g_mouse_hold_r > 0) g_mouse_hold_r--;
            Uint32 ms = SDL_GetMouseState(NULL, NULL);
            bool eff_l = g_mouse_btn_l || ((ms & SDL_BUTTON_LMASK) != 0) || (g_mouse_hold_l > 0);
            bool eff_r = g_mouse_btn_r || ((ms & SDL_BUTTON_RMASK) != 0) || (g_mouse_hold_r > 0);
            send_x68k_mouse(0, 0, eff_l, eff_r);
        }
        // 【仕様・修正理由】SASI専用環境にSCSIイメージをセットした場合など、対応する拡張ROM不足で
        // マウントが拒否された際は macOS ネイティブ警告ダイアログを1回表示してユーザーへ明示する。
        if (emu && emu->message_count > 0 && strstr(emu->message, "ROM が無いため") != NULL) {
            emu->message_count = 0;
            char dlg_cmd[1024];
            snprintf(dlg_cmd, sizeof(dlg_cmd),
                "osascript -e 'tell application \"System Events\" to activate' "
                "-e 'display dialog \"%s\" buttons {\"OK\"} default button \"OK\" with title \"CSCP Mac\" with icon caution' >/dev/null 2>&1",
                emu->message);
            system(dlg_cmd);
            focus_sdl_window(window);
        }
        if (emu && emu->message_count > 0 && strstr(emu->message, "ROM が無いため") != NULL) {
            emu->message_count = 0;
            for (int hd = 0; hd < 2; hd++) {
                if (!emu->is_hard_disk_inserted(hd)) { g_hdd_fullpath[hd].clear(); hdd_name[hd].clear(); }
            }
            char dlg_cmd[1024];
            snprintf(dlg_cmd, sizeof(dlg_cmd),
                "osascript -e 'tell application \"System Events\" to activate' "
                "-e 'display dialog \"%s\" buttons {\"OK\"} default button \"OK\" with title \"CSCP Mac\" with icon caution' >/dev/null 2>&1",
                emu->message);
            system(dlg_cmd);
            focus_sdl_window(window);
        }
        // 一時停止中はVM進行を止め画面再合成のみ行う
        int run_frames = 1;
        if (!emu_paused) { run_frames = emu->run(); if (run_frames <= 0) run_frames = 1; }
        emu->draw_screen();
        OSD* osd = emu->get_osd();
        bitmap_t* bmp = osd ? osd->get_mac_screen_buffer() : NULL;
        if (bmp && bmp->initialized() && bmp->width > 0 && bmp->height > 0) {
            int draw_w = osd->get_vm_window_width(), draw_h = osd->get_vm_window_height();
            if (draw_w <= 0 || draw_w > bmp->width) draw_w = bmp->width;
            if (draw_h <= 0 || draw_h > bmp->height) draw_h = bmp->height;
            if (draw_w != tex_w || draw_h != tex_h) {
                if (texture) SDL_DestroyTexture(texture);
                tex_w = draw_w; tex_h = draw_h;
                // テクスチャ拡大縮小時に線形補間(Linear)を有効化し、X68000の768ドット1ドット縦縞カーソル(3太くん等)で
                // 最近傍サンプリングによる非整数倍ビート干渉縞(白いメッシュ塊)が発生するのを防ぐ
                SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "1");
                texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, tex_w, tex_h);
                argb_buf.resize(tex_w * tex_h);

                static bool s_win_initialized = false;
                static float g_window_scale = 2.0f;
                if (!s_win_initialized) {
                    s_win_initialized = true;
                    int base_w = osd->get_vm_window_width_aspect();
                    int base_h = osd->get_vm_window_height_aspect();
                    if (base_w <= 0) base_w = tex_w;
                    if (base_h <= 0) base_h = tex_h;
                    int target_w = (int)(base_w * g_window_scale);
                    int target_h = (int)(base_h * g_window_scale);
                    SDL_Rect usable;
                    if (SDL_GetDisplayUsableBounds(0, &usable) == 0) {
                        int max_w = usable.w - 40;
                        int max_h = usable.h - 60;
                        if (target_w > max_w || target_h > max_h) {
                            float rw = (float)max_w / (float)base_w;
                            float rh = (float)max_h / (float)base_h;
                            float fit = (rw < rh) ? rw : rh;
                            if (fit < 1.0f) fit = 1.0f;
                            target_w = (int)(base_w * fit);
                            target_h = (int)(base_h * fit);
                        }
                    }
                    SDL_SetWindowSize(window, target_w, target_h);
                    SDL_SetWindowPosition(window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
                }
            }
            for (int y = 0; y < tex_h; y++) {
                scrntype_t* src = bmp->get_buffer(y); uint32_t* dst = &argb_buf[y * tex_w];
                if (sizeof(scrntype_t) == 4) { for (int x = 0; x < tex_w; x++) dst[x] = 0xFF000000u | (uint32_t)src[x]; }
                else {
                    for (int x = 0; x < tex_w; x++) {
                        uint16_t c = (uint16_t)src[x];
                        dst[x] = 0xFF000000u | ((((c>>11)&0x1F)*255/31)<<16) | ((((c>>5)&0x3F)*255/63)<<8) | ((c&0x1F)*255/31);
                    }
                }
            }
            SDL_UpdateTexture(texture, NULL, argb_buf.data(), tex_w * sizeof(uint32_t));
            SDL_RenderClear(renderer); {
                int rw = 0, rh = 0;
                SDL_GetRendererOutputSize(renderer, &rw, &rh);
                int pad_x = (int)(rw * 0.04f);
                int pad_y = (int)(rh * 0.03f);
                int avail_h = (rh > 86) ? (rh - 22) : rh;
                SDL_Rect dst_rect = { pad_x, pad_y, rw - pad_x * 2, avail_h - pad_y * 2 };
                SDL_RenderCopy(renderer, texture, NULL, &dst_rect);
            } SDL_RenderPresent(renderer);
        }
        double fps = emu->get_frame_rate(); if (fps <= 10.0 || fps > 120.0) fps = 59.94;
        const double target_ms = (1000.0 / fps) * run_frames;
        while (true) {
            double elapsed_ms = (double)(SDL_GetPerformanceCounter() - frame_start) * 1000.0 / (double)SDL_GetPerformanceFrequency();
            if (elapsed_ms >= target_ms) break;
            if (target_ms - elapsed_ms > 2.0) SDL_Delay(1);
        }
    }
    save_mac_ini();
    delete emu; if (texture) SDL_DestroyTexture(texture);
    SDL_DestroyRenderer(renderer); SDL_DestroyWindow(window); SDL_Quit();
    return 0;
}
