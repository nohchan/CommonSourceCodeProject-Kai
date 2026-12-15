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
static std::string fd_name[4], hdd_name, cd_name, tape_name, cart_name;
static std::string base_name(const std::string& p) {
    size_t pos = p.find_last_of("/\\");
    return (pos == std::string::npos) ? p : p.substr(pos + 1);
}


static std::string get_ext_lower(const char* p) {
    const char* d = p ? strrchr(p, '.') : nullptr;
    if (!d) return "";
    std::string e = d;
    std::transform(e.begin(), e.end(), e.begin(), ::tolower);
    return e;
}

static std::string g_last_media_dir;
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

static const std::map<std::string, std::vector<KanaStroke>>& get_romaji_table() {
    if (strcmp(CONFIG_NAME, "x68000") == 0) return get_romaji_table_jis();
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
    if (strcmp(CONFIG_NAME, "x68000") == 0) { out = {vk, is_shift}; return true; }
    return translate_jis_kana_to_x1b(vk, is_shift, out);
}

static bool process_romaji_key(EMU* emu, int vk) {
    if (vk == 0xBD) { // '-' 長音
        g_romaji_buf.clear();
        send_vk_tap(emu, strcmp(CONFIG_NAME, "x68000") == 0 ? 0xDC : 0xBA, strcmp(CONFIG_NAME, "x68000") != 0);
        return true;
    }
    if (vk < 'A' || vk > 'Z') {
        if (vk == 0x08 && !g_romaji_buf.empty()) { g_romaji_buf.pop_back(); return true; }
        g_romaji_buf.clear();
        return false;
    }
    char ch = (char)vk;
    const auto& tbl = get_romaji_table();
    // 子音重ね (例: KK -> ッ + K)
    if (g_romaji_buf.size() == 1 && g_romaji_buf[0] == ch && ch != 'N' && ch != 'A' && ch != 'I' && ch != 'U' && ch != 'E' && ch != 'O') {
        send_vk_tap(emu, strcmp(CONFIG_NAME, "x68000") == 0 ? 0x5A : 0x43, true); // ッ
        return true;
    }
    // 撥音 N + 子音 (例: NK -> ン + K)
    if (g_romaji_buf == "N" && ch != 'A' && ch != 'I' && ch != 'U' && ch != 'E' && ch != 'O' && ch != 'Y' && ch != 'N') {
        send_vk_tap(emu, strcmp(CONFIG_NAME, "x68000") == 0 ? 0x59 : 0xE2, false); // ン
        g_romaji_buf.clear();
    }
    g_romaji_buf.push_back(ch);
    auto it = tbl.find(g_romaji_buf);
    if (it != tbl.end()) {
        for (const auto& st : it->second) send_vk_tap(emu, st.vk, st.shift);
        g_romaji_buf.clear();
        return true;
    }
    // 前方一致がなければバッファリセットして単体再評価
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

static std::string save_mac_file_dialog(const char* title, const char* def_name) {
    std::string dir = !g_last_media_dir.empty() ? g_last_media_dir : get_application_path();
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
    std::string p = save_mac_file_dialog(s == 0 ? "Create Blank 2HD for FD1" : "Create Blank 2HD for FD2", def_name);
    focus_sdl_window(w);
    if (p.empty()) return;
    if (get_ext_lower(p.c_str()) != ".xdf") p += ".xdf";
    if (create_fn(p.c_str())) {
        emu->open_floppy_disk(s, p.c_str(), 0);
        fd_name[s] = base_name(p);
        printf("[BLANK] Created & inserted FD%d: %s\n", s + 1, p.c_str());
    }
    fflush(stdout);
}

// macOS ネイティブ階層コンテキストメニュー (NSMenu) ヘルパーを読み込み
#include "mac_nsmenu.inc"

// 右クリック設定メニュー表示＆選択結果の反映処理
// 【意図】他機種(PC-88/X1/FM-7等)ビルドのリンク互換性を保つため、
// X68000専用ブリッジAPIは dlsym(RTLD_DEFAULT, ...) 経由で動的解決して呼び出す。
static void open_context_menu(SDL_Window* w) {
    void* xh = get_x68k_handle();
    if (!xh) return;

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

    // 現在のVM設定状態を取得してメニューのチェックマーク状態に反映
    int cur_ram = get_ram ? get_ram(xh) : 1;
    bool wp0 = is_wp ? is_wp(xh, 0) : false;
    bool wp1 = is_wp ? is_wp(xh, 1) : false;
    bool fast_fdd = get_spd ? get_spd(xh) : false;
    int joy0 = get_joy ? get_joy(xh, 0) : 2;

#ifdef __APPLE__
    // マウスカーソル位置に macOS ネイティブ NSMenu をポップアップ表示
    int tag = show_x68k_native_menu(wp0, wp1, cur_ram, fast_fdd, joy0);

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
    } else if (tag >= 200 && tag <= 206 && set_ram) {
        // RAM容量切替 (0:1MB, 1:2MB, 2:4MB, 3:6MB, 4:8MB, 5:10MB, 6:12MB) ＋コールドリセット
        set_ram(xh, tag - 200);
        emu->reset();
    } else if (tag >= 300 && tag <= 303 && set_joy) {
        // ジョイスティック1種別切替 (0:なし, 1:2ボタン, 2:サイバースティック, 3:6ボタン)
        set_joy(xh, 0, tag - 300);
    } else if (tag == 401 && set_spd) {
        // FDD高速読み込みモード切替
        set_spd(xh, !fast_fdd);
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
    save_config(ini_path);
    config.romaji_to_kana = false;
    emu = new EMU(nullptr);
#ifdef USE_FLOPPY_DISK
    if (argc >= 2) { emu->open_floppy_disk(0, argv[1], 0); fd_name[0] = base_name(argv[1]); }
    if (argc >= 3) { emu->open_floppy_disk(1, argv[2], 0); fd_name[1] = base_name(argv[2]); }
#endif

    std::string title = "CSCP Mac [" + help + "]";
    SDL_Window* window = SDL_CreateWindow(title.c_str(), SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
        768, 512, SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_INPUT_FOCUS);
    SDL_Renderer* renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_ACCELERATED);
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
                if (ev.window.event == SDL_WINDOWEVENT_FOCUS_LOST && emu->get_osd()) emu->get_osd()->key_lost_focus();
                else if (ev.window.event == SDL_WINDOWEVENT_FOCUS_GAINED) SDL_StopTextInput();
            } else if (ev.type == SDL_MOUSEBUTTONDOWN) {
                SDL_RaiseWindow(window); SDL_StopTextInput();
                if (ev.button.button == SDL_BUTTON_RIGHT) open_context_menu(window);
            } else if (ev.type == SDL_KEYDOWN) {
                SDL_Scancode sc = ev.key.keysym.scancode;
                SDL_Keycode sym = ev.key.keysym.sym;
                const Uint8* ks = SDL_GetKeyboardState(NULL);
                bool is_cmd = ks[SDL_SCANCODE_LGUI] || ks[SDL_SCANCODE_RGUI] || ((ev.key.keysym.mod & KMOD_GUI) != 0);
                bool is_shift = ks[SDL_SCANCODE_LSHIFT] || ks[SDL_SCANCODE_RSHIFT] || ((ev.key.keysym.mod & KMOD_SHIFT) != 0);

                if (sc == SDL_SCANCODE_LGUI || sc == SDL_SCANCODE_RGUI) continue;

                bool is_opt = ks[SDL_SCANCODE_LALT] || ks[SDL_SCANCODE_RALT] || ((ev.key.keysym.mod & KMOD_ALT) != 0);
                bool is_ctrl = ks[SDL_SCANCODE_LCTRL] || ks[SDL_SCANCODE_RCTRL] || ((ev.key.keysym.mod & KMOD_CTRL) != 0);
                // PageDown一発でエミュレータ本体を一時停止/再開 (Cmd+Pも対応)
                if (((sc == SDL_SCANCODE_PAGEDOWN && !is_cmd && !is_ctrl && !is_opt && !is_shift) ||
                     (is_cmd && !is_ctrl && !is_opt && !is_shift && sc == SDL_SCANCODE_P)) && ev.key.repeat == 0) {
                    emu_paused = !emu_paused;
                    printf("[PAUSE] %s\n", emu_paused ? "PAUSED" : "RESUMED");
                    fflush(stdout);
                    continue;
                }
                // Apple JIS(MB110J/A) 6キーブロック対応デバッグレイヤ切替 (ポーズ中でも即座に画面反映)
                // Delete(⌦): BG/SP ON/OFF, Home: Graphic ON/OFF, End: BG0 ON/OFF, PageUp: Text ON/OFF
                if (!is_cmd && !is_ctrl && !is_opt) {
                    int dbg_mode = -1;
                    if (sc == SDL_SCANCODE_DELETE || sym == SDLK_DELETE) dbg_mode = 0;
                    else if (sc == SDL_SCANCODE_HOME || sym == SDLK_HOME) dbg_mode = 1;
                    else if (sc == SDL_SCANCODE_END || sym == SDLK_END) dbg_mode = 2;
                    else if (sc == SDL_SCANCODE_PAGEUP || sym == SDLK_PAGEUP) dbg_mode = 3;
                    if (dbg_mode >= 0) {
                        if (ev.key.repeat == 0) {
                            typedef void (*Fn)(int);
                            static Fn fn = (Fn)dlsym(RTLD_DEFAULT, "x68k_toggle_dbg_layer");
                            if (fn) {
                                fn(dbg_mode);
                                const char* names[4] = { "BG/SP (Delete)", "Graphic (Home)", "BG0 (End)", "Text (PageUp)" };
                                printf("[DBG] Toggle %s\n", names[dbg_mode]);
                                fflush(stdout);
                            }
                        }
                        continue;
                    }
                }
                if (is_cmd && !is_ctrl) {
                    if (is_opt && sc == SDL_SCANCODE_R) {
#ifdef USE_SPECIAL_RESET
                        if (is_shift) { printf("[CMD] Special Reset\n"); emu->special_reset(); }
                        else { printf("[CMD] Cold Reset\n"); emu->reset(); emu->special_reset(); }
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
                    } else if (sc >= SDL_SCANCODE_1 && sc <= SDL_SCANCODE_6) {
                        int s = sc - SDL_SCANCODE_1;
                        if (is_opt && is_shift) create_and_insert_blank_disk(s, window);
#ifdef USE_FLOPPY_DISK
                        else if (s == 0 || s == 1) {
                            if (is_opt) { emu->close_floppy_disk(s); fd_name[s].clear(); printf("[CMD] FD%d Ejected\n", s+1); }
                            else if (!is_shift) { std::string p = open_mac_file_dialog(s==0?"FD1":"FD2"); focus_sdl_window(window); if (!p.empty()) { emu->open_floppy_disk(s, p.c_str(), 0); fd_name[s] = base_name(p); } }
                        }
#endif
#ifdef USE_HARD_DISK
                        else if (s == 2) {
                            if (is_opt) { emu->close_hard_disk(0); hdd_name.clear(); printf("[CMD] HDD Ejected\n"); }
                            else if (!is_shift) { std::string p = open_mac_file_dialog("HDD"); focus_sdl_window(window); if (!p.empty()) { emu->open_hard_disk(0, p.c_str()); hdd_name = base_name(p); } }
                        }
#endif
#ifdef USE_COMPACT_DISC
                        else if (s == 3) {
                            if (is_opt) { emu->close_compact_disc(0); cd_name.clear(); printf("[CMD] CD Ejected\n"); }
                            else if (!is_shift) { std::string p = open_mac_file_dialog("CD"); focus_sdl_window(window); if (!p.empty()) { emu->open_compact_disc(0, p.c_str()); cd_name = base_name(p); } }
                        }
#endif
#ifdef USE_TAPE
                        else if (s == 4) {
                            if (is_opt) { emu->close_tape(0); tape_name.clear(); printf("[CMD] TAPE Ejected\n"); }
                            else if (!is_shift) { std::string p = open_mac_file_dialog("TAPE"); focus_sdl_window(window); if (!p.empty()) { emu->play_tape(0, p.c_str()); tape_name = base_name(p); } }
                        }
#endif
#ifdef USE_CART
                        else if (s == 5) {
                            if (is_opt) { emu->close_cart(0); cart_name.clear(); printf("[CMD] CART Ejected\n"); }
                            else if (!is_shift) { std::string p = open_mac_file_dialog("CART"); focus_sdl_window(window); if (!p.empty()) { emu->open_cart(0, p.c_str()); cart_name = base_name(p); } }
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
                }
                if (vk != 0) {
                    
                    if (vk == 0x15) {
                        if (rep) continue;
                        if (is_shift) {
                            g_romaji_mode = !g_romaji_mode;
                            g_romaji_buf.clear();
                            if (g_romaji_mode && !g_kana_locked) {
                                g_kana_locked = true;
                                g_key_queue.push_back({0x15, false, 2});
                            }
                            printf("[ROMAJI-KANA] %s\n", g_romaji_mode ? "ON (Shift+Kana)" : "OFF");
                        } else {
                            g_kana_locked = !g_kana_locked;
                            if (!g_kana_locked) { g_romaji_mode = false; g_romaji_buf.clear(); }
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
                }
                if (vk) {
                    emu->key_up(vk, ext);
                }
            } else if (ev.type == SDL_DROPFILE) {
                char* d = ev.drop.file; std::string ext = get_ext_lower(d);
                const Uint8* dks = SDL_GetKeyboardState(NULL);
                bool cg_shift = false;
                {
                    typedef uint64_t (*CGFlagsFn)(int32_t);
                    static CGFlagsFn fn = (CGFlagsFn)dlsym(RTLD_DEFAULT, "CGEventSourceFlagsState");
                    if (fn) cg_shift = (fn(1) & 0x00020000ULL) != 0;
                }
                int drv = (cg_shift || dks[SDL_SCANCODE_LSHIFT] || dks[SDL_SCANCODE_RSHIFT] || ((SDL_GetModState() & KMOD_SHIFT) != 0)) ? 1 : 0; bool ok = false;
#ifdef USE_HARD_DISK
                if (!ok && (ext==".hdf"||ext==".hds"||ext==".nhd"||ext==".vhd"||ext==".hdd")) { emu->open_hard_disk(0, d); hdd_name = base_name(d); ok = true; }
#endif
#ifdef USE_COMPACT_DISC
                if (!ok && (ext==".iso"||ext==".cue"||ext==".ccd"||ext==".mds")) { emu->open_compact_disc(0, d); cd_name = base_name(d); ok = true; }
#endif
#ifdef USE_TAPE
                if (!ok && (ext==".tap"||ext==".t88"||ext==".p6"||ext==".mzt"||ext==".cmt"||ext==".wav"||ext==".cas")) { emu->play_tape(0, d); tape_name = base_name(d); ok = true; }
#endif
#ifdef USE_CART
                if (!ok && (ext==".rom"||ext==".bin"||ext==".col"||ext==".sg"||ext==".sms")) { emu->open_cart(0, d); cart_name = base_name(d); ok = true; }
#endif
#ifdef USE_FLOPPY_DISK
                if (!ok) { emu->open_floppy_disk(drv, d, 0); fd_name[drv] = base_name(d); ok = true; }
#endif
                SDL_free(d);
            }
        }
        static int title_tick = 0;
        if (++title_tick >= 6) {
            title_tick = 0;
            std::string st = "CSCP Mac";
#ifdef USE_FLOPPY_DISK
            uint32_t acc = emu->is_floppy_disk_accessed();
            for (int i = 0; i < 2; i++) {
                bool ins = emu->is_floppy_disk_inserted(i);
                if (!ins && !fd_name[i].empty()) fd_name[i].clear();
                bool busy = (acc & (1 << i)) != 0;
                const char* led = busy ? "🔴" : (ins ? "🟢" : "⚪");
                std::string nm = ins ? (fd_name[i].empty() ? "Disk" : fd_name[i]) : "---";
                bool wp = false;
                void* xh = get_x68k_handle();
                if (xh) {
                    typedef bool (*IsWpFn)(void*, int);
                    static auto is_wp = (IsWpFn)dlsym(RTLD_DEFAULT, "xm6_is_fdd_protect");
                    if (is_wp) wp = is_wp(xh, i);
                }
                char buf[128];
                snprintf(buf, sizeof(buf), " | FD%d:[%s%s]%s", i + 1, led, wp ? "🔒" : "", nm.c_str());
                st += buf;
            }
#endif
#ifdef USE_HARD_DISK
            {
                bool ins = emu->is_hard_disk_inserted(0);
                const char* led = ins ? "🟢" : "⚪";
                st += std::string(" | HDD:[") + led + "]" + (ins ? hdd_name : "---");
            }
#endif
#ifdef USE_TAPE
            {
                bool ins = emu->is_tape_inserted(0);
                const char* led = ins ? (emu->is_tape_playing(0) ? "🔴▶" : "🟢■") : "⚪";
                st += std::string(" | TAPE:[") + led + "]" + (ins ? tape_name : "---");
            }
#endif
            if (g_romaji_mode) {
                st += g_romaji_buf.empty() ? " | [ローマ字カナ]" : (" | [ローマ字カナ:" + g_romaji_buf + "]");
            } else if (g_kana_locked) {
                st += " | [カナ]";
            } else {
                st += " | [ABC]";
            }
            // st += " | " + help;
            if (emu_paused) st += " | [PAUSE]";
            SDL_SetWindowTitle(window, st.c_str());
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
                    if (ks[SDL_SCANCODE_C])     j0 |= 0x40;
                    if (ks[SDL_SCANCODE_V])     j0 |= 0x80;
                }
                jb[0] = j0;
            }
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
                int pad_y = (int)(rh * 0.04f);
                SDL_Rect dst_rect = { pad_x, pad_y, rw - pad_x * 2, rh - pad_y * 2 };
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
    save_config(create_local_path(_T("%s.ini"), _T(CONFIG_NAME)));
    delete emu; if (texture) SDL_DestroyTexture(texture);
    SDL_DestroyRenderer(renderer); SDL_DestroyWindow(window); SDL_Quit();
    return 0;
}
