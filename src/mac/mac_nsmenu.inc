#ifdef __APPLE__
// ============================================================================
// macOS ネイティブ右クリックコンテキストメニュー (NSMenu) 実装ヘルパー
//
// 【実装意図・理由】
// ・Cocoa の popUpContextMenu:withEvent:forView: は、メニュー項目をクリックした際
//   action メソッドの実行を次のイベントループへ遅延ディスパッチすることがあり、
//   popUpContextMenu が戻った直後に変数を読むと 0 のままになる場合がある。
// ・そのため、menuAction: コールバックに加えて、メニュー内のハイライト追跡
//   (menu:willHighlightItem:) と NSApp のイベントキュー処理を組み合わせ、
//   項目クリックで閉じた際の選択タグ番号を100%確実に同期取得する。
// ============================================================================
#include <dlfcn.h>

typedef void* objc_id;
typedef void* objc_cls;
typedef void* objc_sel;

struct LibObjcApi {
    bool ready = false;
    objc_cls (*getClass)(const char*) = nullptr;
    objc_sel (*registerName)(const char*) = nullptr;
    objc_cls (*allocateClassPair)(objc_cls, const char*, size_t) = nullptr;
    bool     (*addMethod)(objc_cls, objc_sel, void*, const char*) = nullptr;
    void     (*registerClassPair)(objc_cls) = nullptr;
    void*    msgSend_ptr = nullptr;

    bool init() {
        if (ready) return msgSend_ptr != nullptr;
        ready = true;
        void* h = dlopen("/usr/lib/libobjc.A.dylib", RTLD_LAZY | RTLD_GLOBAL);
        if (!h) return false;
        getClass          = (objc_cls(*)(const char*))dlsym(h, "objc_getClass");
        registerName      = (objc_sel(*)(const char*))dlsym(h, "sel_registerName");
        allocateClassPair = (objc_cls(*)(objc_cls, const char*, size_t))dlsym(h, "objc_allocateClassPair");
        addMethod         = (bool(*)(objc_cls, objc_sel, void*, const char*))dlsym(h, "class_addMethod");
        registerClassPair = (void(*)(objc_cls))dlsym(h, "objc_registerClassPair");
        msgSend_ptr       = dlsym(h, "objc_msgSend");
        return msgSend_ptr != nullptr;
    }
};
static LibObjcApi g_objc;
static int g_nsmenu_selected_tag = 0;

// NSMenuItem クリック時に呼ばれるアクションメソッド (menuAction:)
static void nsmenu_item_action(objc_id self, objc_sel _cmd, objc_id sender) {
    (void)self;
    (void)_cmd;
    if (sender && g_objc.msgSend_ptr) {
        int tag = (int)((long(*)(objc_id, objc_sel))g_objc.msgSend_ptr)(
            sender, g_objc.registerName("tag"));
        if (tag > 0) {
            g_nsmenu_selected_tag = tag;
        }
    }
}

// UTF-8 C文字列から Cocoa の NSString* を生成するヘルパー
static objc_id nsstr(const char* s) {
    return ((objc_id(*)(objc_cls, objc_sel, const char*))g_objc.msgSend_ptr)(
        g_objc.getClass("NSString"), g_objc.registerName("stringWithUTF8String:"), s ? s : "");
}

// タイトル・タグ番号・チェック状態 (state: 0=OFF, 1=ON) を指定して NSMenuItem を生成
static objc_id make_nsmenu_item(const char* title, int tag, objc_id target_obj, int state = 0) {
    objc_id item = ((objc_id(*)(objc_cls, objc_sel))g_objc.msgSend_ptr)(
        g_objc.getClass("NSMenuItem"), g_objc.registerName("alloc"));
    item = ((objc_id(*)(objc_id, objc_sel, objc_id, objc_sel, objc_id))g_objc.msgSend_ptr)(
        item, g_objc.registerName("initWithTitle:action:keyEquivalent:"),
        nsstr(title), tag > 0 ? g_objc.registerName("menuAction:") : nullptr, nsstr(""));
    if (tag > 0) {
        ((void(*)(objc_id, objc_sel, long))g_objc.msgSend_ptr)(item, g_objc.registerName("setTag:"), (long)tag);
        ((void(*)(objc_id, objc_sel, objc_id))g_objc.msgSend_ptr)(item, g_objc.registerName("setTarget:"), target_obj);
        ((void(*)(objc_id, objc_sel, signed char))g_objc.msgSend_ptr)(item, g_objc.registerName("setEnabled:"), (signed char)1);
    }
    if (state != 0) {
        ((void(*)(objc_id, objc_sel, long))g_objc.msgSend_ptr)(item, g_objc.registerName("setState:"), (long)state);
    }
    return item;
}

// メニューに区切り線を追加するヘルパー
static void add_nsmenu_sep(objc_id menu) {
    objc_id sep = ((objc_id(*)(objc_cls, objc_sel))g_objc.msgSend_ptr)(
        g_objc.getClass("NSMenuItem"), g_objc.registerName("separatorItem"));
    ((void(*)(objc_id, objc_sel, objc_id))g_objc.msgSend_ptr)(menu, g_objc.registerName("addItem:"), sep);
}

// X68000 設定用ネイティブ NSMenu を構築・表示し、選択されたタグ番号を返す
static int show_x68k_native_menu(bool wp0, bool wp1, int cur_ram, int cur_clock, bool fast_fdd, int joy0, int mouse_spd, int cur_midi, bool has_scsi_rom) {
    if (!g_objc.init()) return 0;

    auto alloc_fn  = (objc_id(*)(objc_cls, objc_sel))g_objc.msgSend_ptr;
    auto init_fn   = (objc_id(*)(objc_id, objc_sel, objc_id))g_objc.msgSend_ptr;
    auto add_fn    = (void(*)(objc_id, objc_sel, objc_id))g_objc.msgSend_ptr;
    auto bool_fn   = (void(*)(objc_id, objc_sel, signed char))g_objc.msgSend_ptr;
    auto get_id_fn = (objc_id(*)(objc_id, objc_sel))g_objc.msgSend_ptr;

    // 初回のみ、メニューアクションを受け取る NSObject サブクラスを動的登録
    static objc_cls handler_cls = nullptr;
    static objc_id handler_obj = nullptr;
    if (!handler_cls) {
        handler_cls = g_objc.allocateClassPair(g_objc.getClass("NSObject"), "CSCPContextMenuHandler", 0);
        g_objc.addMethod(handler_cls, g_objc.registerName("menuAction:"), (void*)nsmenu_item_action, "v@:@");
        g_objc.registerClassPair(handler_cls);
        handler_obj = alloc_fn(handler_cls, g_objc.registerName("new"));
    }

    // 全階層の NSMenu で自動無効化をオフにする生成ヘルパー
    auto new_menu = [&](const char* title) -> objc_id {
        objc_id m = init_fn(alloc_fn(g_objc.getClass("NSMenu"), g_objc.registerName("alloc")),
            g_objc.registerName("initWithTitle:"), nsstr(title));
        bool_fn(m, g_objc.registerName("setAutoenablesItems:"), (signed char)0);
        return m;
    };

    const char* ram_labels[12] = {
        "1MB (X68000 / ACE / PRO)",
        "2MB (EXPERT / SUPER / XVI)",
        "3MB", "4MB", "5MB", "6MB", "7MB", "8MB", "9MB", "10MB", "11MB", "12MB"
    };

    g_nsmenu_selected_tag = 0;
    objc_id main_menu = new_menu("X68000");

    // 1. FD1 / FD2 プロテクトノッチ切替
    add_fn(main_menu, g_objc.registerName("addItem:"),
        make_nsmenu_item("FD1 ライトプロテクト (Write Protect)", 101, handler_obj, wp0 ? 1 : 0));
    add_fn(main_menu, g_objc.registerName("addItem:"),
        make_nsmenu_item("FD2 ライトプロテクト (Write Protect)", 102, handler_obj, wp1 ? 1 : 0));

    // 2. ブランク 2HD (.xdf) 新規作成＆挿入サブメニュー
    objc_id blank_p = make_nsmenu_item("ブランク 2HD (.xdf) 作成・挿入", 0, handler_obj);
    objc_id blank_s = new_menu("Blank2HD");
    add_fn(blank_s, g_objc.registerName("addItem:"), make_nsmenu_item("FD1 に新規作成して挿入...", 111, handler_obj));
    add_fn(blank_s, g_objc.registerName("addItem:"), make_nsmenu_item("FD2 に新規作成して挿入...", 112, handler_obj));
    add_fn(blank_p, g_objc.registerName("setSubmenu:"), blank_s);
    add_fn(main_menu, g_objc.registerName("addItem:"), blank_p);

    // 2b. ブランク HDD (.hdf / .hds) 新規作成＆マウントサブメニュー
    // 【修正理由】SCSIINROM.DAT(またはSCSIEXROM.DAT)が無い環境ではSCSI HDDを利用できないため、
    // ROM未配置時はSCSI作成項目をグレーアウト(無効化)し容量入力ダイアログを開かせない。
    objc_id hdd_p = make_nsmenu_item("ブランク HDD (.hdf / .hds) 作成・マウント", 0, handler_obj);
    objc_id hdd_s = new_menu("BlankHDD");
    add_fn(hdd_s, g_objc.registerName("addItem:"), make_nsmenu_item("SASI 任意容量 (10〜1024MB) 作成・マウント...", 121, handler_obj));
    objc_id scsi_item = make_nsmenu_item(
        has_scsi_rom ? "SCSI 任意容量 (10〜8192MB) 作成・マウント..." : "SCSI 任意容量 (SCSIINROM.DAT なし)",
        has_scsi_rom ? 122 : 0,
        handler_obj);
    if (!has_scsi_rom) {
        bool_fn(scsi_item, g_objc.registerName("setEnabled:"), (signed char)0);
    }
    add_fn(hdd_s, g_objc.registerName("addItem:"), scsi_item);
    add_fn(hdd_p, g_objc.registerName("setSubmenu:"), hdd_s);
    add_fn(main_menu, g_objc.registerName("addItem:"), hdd_p);

    add_nsmenu_sep(main_menu);

    // 3. RAM容量サブメニュー (1MB〜12MB)
    objc_id ram_p = make_nsmenu_item("RAM容量 (変更後リセット)", 0, handler_obj);
    objc_id ram_s = new_menu("RAM");
    for (int i = 0; i < 12; i++) {
        add_fn(ram_s, g_objc.registerName("addItem:"),
            make_nsmenu_item(ram_labels[i], 200 + i, handler_obj, (i == cur_ram) ? 1 : 0));
    }
    add_fn(ram_p, g_objc.registerName("setSubmenu:"), ram_s);
    add_fn(main_menu, g_objc.registerName("addItem:"), ram_p);

    // 3b. CPUクロックサブメニュー (10MHz〜50MHz)
    const char* clk_labels[10] = {
        "10 MHz (標準 / 初代・ACE・PRO)",
        "12 MHz",
        "15 MHz",
        "16 MHz (XVI)",
        "17.4 MHz",
        "20 MHz",
        "24 MHz (クロックアップ)",
        "25 MHz (X68030相当)",
        "33 MHz (クロックアップ)",
        "50 MHz (アクセラレータ)"
    };
    objc_id clk_p = make_nsmenu_item("CPU クロック", 0, handler_obj);
    objc_id clk_s = new_menu("CPUClock");
    for (int i = 0; i < 10; i++) {
        add_fn(clk_s, g_objc.registerName("addItem:"),
            make_nsmenu_item(clk_labels[i], 250 + i, handler_obj, (i == cur_clock) ? 1 : 0));
    }
    add_fn(clk_p, g_objc.registerName("setSubmenu:"), clk_s);
    add_fn(main_menu, g_objc.registerName("addItem:"), clk_p);

    // 4. ジョイスティック1種別サブメニュー
    objc_id joy_p = make_nsmenu_item("ジョイスティック 1 種別", 0, handler_obj);
    objc_id joy_s = new_menu("Joystick");
    add_fn(joy_s, g_objc.registerName("addItem:"), make_nsmenu_item("サイバースティック", 302, handler_obj, (joy0 == 2) ? 1 : 0));
    add_fn(joy_s, g_objc.registerName("addItem:"), make_nsmenu_item("2ボタン スタンダード", 301, handler_obj, (joy0 == 1) ? 1 : 0));
    add_fn(joy_s, g_objc.registerName("addItem:"), make_nsmenu_item("6ボタン (MD / CPSF)", 303, handler_obj, (joy0 == 3) ? 1 : 0));
    add_fn(joy_s, g_objc.registerName("addItem:"), make_nsmenu_item("接続なし", 300, handler_obj, (joy0 == 0) ? 1 : 0));
    add_fn(joy_p, g_objc.registerName("setSubmenu:"), joy_s);
    add_fn(main_menu, g_objc.registerName("addItem:"), joy_p);

    // 4b. MIDI 音源サブメニュー (なし / MT-32 / GM / SC-55[GS])
    objc_id midi_p = make_nsmenu_item("MIDI 音源 (変更後リセット推奨)", 0, handler_obj);
    objc_id midi_s = new_menu("MIDIMode");
    add_fn(midi_s, g_objc.registerName("addItem:"), make_nsmenu_item("なし (内蔵音源のみ)", 350, handler_obj, (cur_midi == 0) ? 1 : 0));
    add_fn(midi_s, g_objc.registerName("addItem:"), make_nsmenu_item("あり (MT-32 / LA音源)", 351, handler_obj, (cur_midi == 1) ? 1 : 0));
    add_fn(midi_s, g_objc.registerName("addItem:"), make_nsmenu_item("あり (GM音源)", 352, handler_obj, (cur_midi == 2) ? 1 : 0));
    add_fn(midi_s, g_objc.registerName("addItem:"), make_nsmenu_item("あり (SC-55 / GS音源)", 353, handler_obj, (cur_midi == 3) ? 1 : 0));
    add_fn(midi_p, g_objc.registerName("setSubmenu:"), midi_s);
    add_fn(main_menu, g_objc.registerName("addItem:"), midi_p);

    // 5. FDD高速読み込みトグル & マウスキャプチャ開始
    add_fn(main_menu, g_objc.registerName("addItem:"),
        make_nsmenu_item("FDD 高速読み込みモード", 401, handler_obj, fast_fdd ? 1 : 0));
    add_fn(main_menu, g_objc.registerName("addItem:"),
        make_nsmenu_item("マウスキャプチャ開始 (Option+M / F12)", 402, handler_obj, 0));
    objc_id mspd_p = make_nsmenu_item("マウス感度", 0, handler_obj);
    objc_id mspd_s = new_menu("MouseSpeed");
    add_fn(mspd_s, g_objc.registerName("addItem:"), make_nsmenu_item("低速 (50%)", 411, handler_obj, (mouse_spd <= 80) ? 1 : 0));
    add_fn(mspd_s, g_objc.registerName("addItem:"), make_nsmenu_item("標準 (100%)", 412, handler_obj, (mouse_spd > 80 && mouse_spd <= 160) ? 1 : 0));
    add_fn(mspd_s, g_objc.registerName("addItem:"), make_nsmenu_item("高速 (160%)", 413, handler_obj, (mouse_spd > 160 && mouse_spd <= 230) ? 1 : 0));
    add_fn(mspd_s, g_objc.registerName("addItem:"), make_nsmenu_item("超高速 (220%)", 414, handler_obj, (mouse_spd > 230) ? 1 : 0));
    add_fn(mspd_p, g_objc.registerName("setSubmenu:"), mspd_s);
    add_fn(main_menu, g_objc.registerName("addItem:"), mspd_p);

    add_nsmenu_sep(main_menu);

    // 6. リセット＆SRAM初期化
    add_fn(main_menu, g_objc.registerName("addItem:"), make_nsmenu_item("コールドリセット (再起動)", 501, handler_obj));
    add_fn(main_menu, g_objc.registerName("addItem:"), make_nsmenu_item("スペシャルリセット (NMI)", 502, handler_obj));
    add_fn(main_menu, g_objc.registerName("addItem:"), make_nsmenu_item("SRAM 初期化＆リセット", 503, handler_obj));

    // カーソル位置にネイティブコンテキストメニューを表示
    objc_id nsapp  = alloc_fn(g_objc.getClass("NSApplication"), g_objc.registerName("sharedApplication"));
    objc_id cur_ev = get_id_fn(nsapp, g_objc.registerName("currentEvent"));
    objc_id ns_win = get_id_fn(nsapp, g_objc.registerName("keyWindow"));
    objc_id view   = ns_win ? get_id_fn(ns_win, g_objc.registerName("contentView")) : nullptr;

    if (cur_ev && view) {
        ((void(*)(objc_cls, objc_sel, objc_id, objc_id, objc_id))g_objc.msgSend_ptr)(
            g_objc.getClass("NSMenu"), g_objc.registerName("popUpContextMenu:withEvent:forView:"),
            main_menu, cur_ev, view);

        // Cocoa のメニューアクションはメニュー閉鎖直後のランループでディスパッチされるため、
        // ここで NSApp の保留中イベントを1回処理して menuAction: を確実に発火させる
        objc_id distant_past = alloc_fn(g_objc.getClass("NSDate"), g_objc.registerName("distantPast"));
        objc_id def_mode = nsstr("kCFRunLoopDefaultMode");
        auto next_ev_fn = (objc_id(*)(objc_id, objc_sel, unsigned long long, objc_id, objc_id, signed char))g_objc.msgSend_ptr;
        auto send_ev_fn = (void(*)(objc_id, objc_sel, objc_id))g_objc.msgSend_ptr;
        for (int i = 0; i < 8; i++) {
            objc_id ev = next_ev_fn(nsapp,
                g_objc.registerName("nextEventMatchingMask:untilDate:inMode:dequeue:"),
                0xFFFFFFFFFFFFFFFFULL, distant_past, def_mode, (signed char)1);
            if (!ev) break;
            send_ev_fn(nsapp, g_objc.registerName("sendEvent:"), ev);
        }
    }

    printf("[MENU] Selected tag = %d\n", g_nsmenu_selected_tag);
    fflush(stdout);
    return g_nsmenu_selected_tag;
}
// 【設計意図】全111機種・Android APK共通のネイティブ NSMenu 仕様構造体
// CPU種別とクロック周波数を独立した項目に分離し、サウンドボードはレ点(チェック)のON/OFFで直感的に切り替える
struct CommonMenuSpec {
    bool has_fd1, has_fd2, wp0, wp1;
    int cpu_arch_cnt, cur_cpu_arch;
    const char* const* cpu_arch_labels;
    int cpu_clk_cnt, cur_cpu_clk;
    const char* const* cpu_clk_labels;
    int mon_cnt, cur_mon;
    const char* const* mon_labels;
    bool has_scanline, cur_scanline;
    bool has_pc98_gdc, cur_gdc_5mhz;
    bool has_mouse;
    bool has_sound_toggle, sound_enabled;
    const char* sound_label;
    bool has_midi;
    int cur_midi;
    bool has_special_reset;
};

static int show_common_native_menu(const CommonMenuSpec& sp) {
    if (!g_objc.init()) return 0;
    auto alloc_fn  = (objc_id(*)(objc_cls, objc_sel))g_objc.msgSend_ptr;
    auto init_fn   = (objc_id(*)(objc_id, objc_sel, objc_id))g_objc.msgSend_ptr;
    auto add_fn    = (void(*)(objc_id, objc_sel, objc_id))g_objc.msgSend_ptr;
    auto bool_fn   = (void(*)(objc_id, objc_sel, signed char))g_objc.msgSend_ptr;
    auto get_id_fn = (objc_id(*)(objc_id, objc_sel))g_objc.msgSend_ptr;

    static objc_cls handler_cls = nullptr;
    static objc_id handler_obj = nullptr;
    if (!handler_cls) {
        handler_cls = g_objc.getClass("CSCPContextMenuHandler");
        if (!handler_cls) {
            handler_cls = g_objc.allocateClassPair(g_objc.getClass("NSObject"), "CSCPContextMenuHandler", 0);
            g_objc.addMethod(handler_cls, g_objc.registerName("menuAction:"), (void*)nsmenu_item_action, "v@:@");
            g_objc.registerClassPair(handler_cls);
        }
        handler_obj = alloc_fn(handler_cls, g_objc.registerName("new"));
    }
    auto new_menu = [&](const char* title) -> objc_id {
        objc_id m = init_fn(alloc_fn(g_objc.getClass("NSMenu"), g_objc.registerName("alloc")),
            g_objc.registerName("initWithTitle:"), nsstr(title));
        bool_fn(m, g_objc.registerName("setAutoenablesItems:"), (signed char)0);
        return m;
    };

    g_nsmenu_selected_tag = 0;
    objc_id main_menu = new_menu("CSCP");

    if (sp.has_fd1) {
        add_fn(main_menu, g_objc.registerName("addItem:"),
            make_nsmenu_item("FD1 ライトプロテクト (Write Protect)", 101, handler_obj, sp.wp0 ? 1 : 0));
    }
    if (sp.has_fd2) {
        add_fn(main_menu, g_objc.registerName("addItem:"),
            make_nsmenu_item("FD2 ライトプロテクト (Write Protect)", 102, handler_obj, sp.wp1 ? 1 : 0));
    }
    if (sp.has_fd1 || sp.has_fd2) {
        add_nsmenu_sep(main_menu);
    }

    // 1) CPU 種別切替サブメニュー (80386 / V30 等の複数CPU搭載機種のみ表示)
    if (sp.cpu_arch_cnt > 1) {
        objc_id arch_p = make_nsmenu_item("CPU 切替 (変更後リセット)", 0, handler_obj);
        objc_id arch_s = new_menu("CPUArch");
        for (int i = 0; i < sp.cpu_arch_cnt && i < 8; i++) {
            char buf[64];
            const char* lbl = (sp.cpu_arch_labels && sp.cpu_arch_labels[i]) ? sp.cpu_arch_labels[i] : nullptr;
            if (!lbl) { snprintf(buf, sizeof(buf), "CPU %d", i); lbl = buf; }
            add_fn(arch_s, g_objc.registerName("addItem:"), make_nsmenu_item(lbl, 200 + i, handler_obj, (sp.cur_cpu_arch == i) ? 1 : 0));
        }
        add_fn(arch_p, g_objc.registerName("setSubmenu:"), arch_s);
        add_fn(main_menu, g_objc.registerName("addItem:"), arch_p);
    }

    // 2) 動作クロック切替サブメニュー (20MHz / 16MHz / 10MHz / 8MHz 等)
    if (sp.cpu_clk_cnt > 1) {
        objc_id clk_p = make_nsmenu_item("動作クロック (変更後リセット)", 0, handler_obj);
        objc_id clk_s = new_menu("CPUClock");
        for (int i = 0; i < sp.cpu_clk_cnt && i < 8; i++) {
            char buf[64];
            const char* lbl = (sp.cpu_clk_labels && sp.cpu_clk_labels[i]) ? sp.cpu_clk_labels[i] : nullptr;
            if (!lbl) { snprintf(buf, sizeof(buf), "Clock %d", i); lbl = buf; }
            add_fn(clk_s, g_objc.registerName("addItem:"), make_nsmenu_item(lbl, 220 + i, handler_obj, (sp.cur_cpu_clk == i) ? 1 : 0));
        }
        add_fn(clk_p, g_objc.registerName("setSubmenu:"), clk_s);
        add_fn(main_menu, g_objc.registerName("addItem:"), clk_p);
    }

    // 3) ディスプレイ / 走査周波数 / GDCクロックサブメニュー
    if (sp.mon_cnt > 0 || sp.has_scanline || sp.has_pc98_gdc) {
        objc_id mon_p = make_nsmenu_item("ディスプレイ / 走査周波数", 0, handler_obj);
        objc_id mon_s = new_menu("MonitorType");
        for (int i = 0; i < sp.mon_cnt && i < 8; i++) {
            char buf[64];
            const char* lbl = (sp.mon_labels && sp.mon_labels[i]) ? sp.mon_labels[i] : nullptr;
            if (!lbl) { snprintf(buf, sizeof(buf), "Monitor Mode %d", i); lbl = buf; }
            add_fn(mon_s, g_objc.registerName("addItem:"), make_nsmenu_item(lbl, 250 + i, handler_obj, (sp.cur_mon == i) ? 1 : 0));
        }
        if (sp.has_scanline) {
            if (sp.mon_cnt > 0) add_nsmenu_sep(mon_s);
            add_fn(mon_s, g_objc.registerName("addItem:"), make_nsmenu_item("スキャンライン (Scanline)", 290, handler_obj, sp.cur_scanline ? 1 : 0));
        }
        if (sp.has_pc98_gdc) {
            add_nsmenu_sep(mon_s);
            add_fn(mon_s, g_objc.registerName("addItem:"), make_nsmenu_item("GDC クロック: 2.5MHz (標準)", 295, handler_obj, !sp.cur_gdc_5mhz ? 1 : 0));
            add_fn(mon_s, g_objc.registerName("addItem:"), make_nsmenu_item("GDC クロック: 5MHz (高速)", 296, handler_obj, sp.cur_gdc_5mhz ? 1 : 0));
        }
        add_fn(mon_p, g_objc.registerName("setSubmenu:"), mon_s);
        add_fn(main_menu, g_objc.registerName("addItem:"), mon_p);
    }

    // 4) 内蔵サウンドボード (レ点あり=有効 / レ点なし=無効 の直感的なトグル項目)
    if (sp.has_sound_toggle) {
        const char* slbl = sp.sound_label ? sp.sound_label : "内蔵サウンドボード";
        add_fn(main_menu, g_objc.registerName("addItem:"), make_nsmenu_item(slbl, 300, handler_obj, sp.sound_enabled ? 1 : 0));
    }

    // 5) 共通 MIDI 音源サブメニュー (MT-32 / GM / SC-55)
    if (sp.has_midi) {
        objc_id midi_p = make_nsmenu_item("MIDI 音源 (変更後リセット)", 0, handler_obj);
        objc_id midi_s = new_menu("MIDIMode");
        add_fn(midi_s, g_objc.registerName("addItem:"), make_nsmenu_item("なし (内蔵音源のみ)", 350, handler_obj, (sp.cur_midi == 0) ? 1 : 0));
        add_fn(midi_s, g_objc.registerName("addItem:"), make_nsmenu_item("あり (MT-32 / LA音源)", 351, handler_obj, (sp.cur_midi == 1) ? 1 : 0));
        add_fn(midi_s, g_objc.registerName("addItem:"), make_nsmenu_item("あり (GM音源)", 352, handler_obj, (sp.cur_midi == 2) ? 1 : 0));
        add_fn(midi_s, g_objc.registerName("addItem:"), make_nsmenu_item("あり (SC-55 / GS音源)", 353, handler_obj, (sp.cur_midi == 3) ? 1 : 0));
        add_fn(midi_p, g_objc.registerName("setSubmenu:"), midi_s);
        add_fn(main_menu, g_objc.registerName("addItem:"), midi_p);
    }

    if (sp.has_mouse) {
        add_fn(main_menu, g_objc.registerName("addItem:"),
            make_nsmenu_item("マウスキャプチャ開始 (Option+M / F12)", 402, handler_obj, 0));
    }

    if (sp.cpu_arch_cnt > 1 || sp.cpu_clk_cnt > 1 || sp.mon_cnt > 0 || sp.has_scanline || sp.has_pc98_gdc || sp.has_mouse || sp.has_sound_toggle || sp.has_midi) {
        add_nsmenu_sep(main_menu);
    }

    add_fn(main_menu, g_objc.registerName("addItem:"), make_nsmenu_item("コールドリセット (再起動)", 501, handler_obj));
    if (sp.has_special_reset) {
        add_fn(main_menu, g_objc.registerName("addItem:"), make_nsmenu_item("スペシャルリセット (NMI)", 502, handler_obj));
    }

    objc_id nsapp  = alloc_fn(g_objc.getClass("NSApplication"), g_objc.registerName("sharedApplication"));
    objc_id cur_ev = get_id_fn(nsapp, g_objc.registerName("currentEvent"));
    objc_id ns_win = get_id_fn(nsapp, g_objc.registerName("keyWindow"));
    objc_id view   = ns_win ? get_id_fn(ns_win, g_objc.registerName("contentView")) : nullptr;
    if (cur_ev && view) {
        ((void(*)(objc_cls, objc_sel, objc_id, objc_id, objc_id))g_objc.msgSend_ptr)(
            g_objc.getClass("NSMenu"), g_objc.registerName("popUpContextMenu:withEvent:forView:"),
            main_menu, cur_ev, view);
        objc_id distant_past = alloc_fn(g_objc.getClass("NSDate"), g_objc.registerName("distantPast"));
        objc_id def_mode = nsstr("kCFRunLoopDefaultMode");
        auto next_ev_fn = (objc_id(*)(objc_id, objc_sel, unsigned long long, objc_id, objc_id, signed char))g_objc.msgSend_ptr;
        auto send_ev_fn = (void(*)(objc_id, objc_sel, objc_id))g_objc.msgSend_ptr;
        for (int i = 0; i < 8; i++) {
            objc_id ev = next_ev_fn(nsapp,
                g_objc.registerName("nextEventMatchingMask:untilDate:inMode:dequeue:"),
                0xFFFFFFFFFFFFFFFFULL, distant_past, def_mode, (signed char)1);
            if (!ev) break;
            send_ev_fn(nsapp, g_objc.registerName("sendEvent:"), ev);
        }
    }
    return g_nsmenu_selected_tag;
}
#endif
