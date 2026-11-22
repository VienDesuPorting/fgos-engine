// fgos-engine: SDL2 front-end for the FGOS interpreter.
//
// Modes:
//   windowed  — real window, mouse/keyboard input (default)
//   --headless N — dummy video driver, autoplay N clicks, save screenshots
//                  (CI / sandbox smoke test; audio plays if a device exists)
//
// The whole frame is composed into a 640x480 ARGB software surface (BG ->
// textbox -> text -> overlays), then uploaded once per frame. This keeps the
// render path identical for windowed and headless runs, and is trivially
// portable to Android (SDL2 does the platform glue).
#include "script.h"
#include "fgf.h"
#include "bmp.h"
#include "text.h"
#include "audio.h"
#include "util.h"
#include "cp932.h"
#include "name_dict.h"
#include "sav.h"
#include <SDL.h>
#include <cstring>
#include <cstdio>
#include <ctime>
#include <vector>
#include <string>
#include <sys/stat.h>
#include <sys/types.h>

using namespace fgos;

static const int W = 640, H = 480;

// utf8 -> utf32 (for SDL text input)
static std::u32string utf8_to_utf32(const std::string& s) {
    std::u32string out;
    for (size_t i = 0; i < s.size();) {
        unsigned char c = s[i];
        char32_t cp = 0xFFFD; int len = 1;
        if (c < 0x80) { cp = c; len = 1; }
        else if ((c & 0xE0) == 0xC0 && i + 1 < s.size()) { cp = ((c & 0x1F) << 6) | (s[i+1] & 0x3F); len = 2; }
        else if ((c & 0xF0) == 0xE0 && i + 2 < s.size()) { cp = ((c & 0x0F) << 12) | ((s[i+1] & 0x3F) << 6) | (s[i+2] & 0x3F); len = 3; }
        else if ((c & 0xF8) == 0xF0 && i + 3 < s.size()) { cp = ((c & 0x07) << 18) | ((s[i+1] & 0x3F) << 12) | ((s[i+2] & 0x3F) << 6) | (s[i+3] & 0x3F); len = 4; }
        out.push_back(cp);
        i += len;
    }
    return out;
}

// NVL ("novel") window layout — measured from PC-version reference shots
// (VNDB, Sadistic Medicine PC): white 23px gothic text with a 1px dark
// outline, first line top at y≈11, 30px pitch, left margin 11px, up to 13
// visible lines (G_TEXT0..G_TEXT12), whole screen dimmed ~40% toward black.
static const int NVL_MAX_LINES = 13;
static const int NVL_MARGIN_L = 9;    // glyph left edge lands at x≈11-13 like the reference
static const int NVL_MARGIN_R = 17;
static const int NVL_BASELINE0 = 31;   // baseline of line 0 (glyph top ≈ 11)
static const int NVL_DIM_SUB = 64;     // NVL dim: v -> max(0, v-64), 0x4027f0(4)

struct GameHost : Host {
    // --- environment ---
    std::string game_dir;
    DirIndex sound_dir;        // Sound/*.wav  (SE, 22050 mono)
    DirIndex cdda_dir;         // CDDA/trackNN.wav (CD-DA BGM ripped from disc)
    DirIndex se_dir;           // se/*.ogg (CC: unpacked se.pd, 44100 Vorbis)
    FGFArchive event_fgf;      // 16Bit/event.fgf preferred
    FGFArchive system_fgf;     // 16Bit/system.fgf — UI sprites (sf-001/002)
    FGFArchive save_fgf;       // 16Bit/save.fgf — confirm panel + YES/NO
    FGFArchive load_fgf;       // 16Bit/load.fgf
    FGFArchive quit_fgf;       // 16Bit/quit.fgf
    Audio audio;
    Font font;
    Font font_small;   // 18px crisp mincho: name-entry field glyphs
    Font font_cand;    // 18px crisp gothic: name-entry candidate table
    Font font_slot;    // 18px antialiased gothic: save-slot data lines
                       // (crisp snap fattens thin strokes until a dense
                       // line of glyphs merges — verified against PIL)

    // --- frame composition ---
    SDL_Surface* frame = nullptr;      // 640x480 ARGB8888
    SDL_Surface* bg = nullptr;         // current CG
    SDL_Texture* frame_tex = nullptr;
    SDL_Renderer* renderer = nullptr;
    SDL_Window* window = nullptr;
    bool headless = false;
    int autoplay_delay_ms = 0;

    // --- NVL text window state ---
    struct NvlLine {
        std::u32string text;
        bool centered = false;
    };
    std::vector<NvlLine> nvl;          // visible lines, max NVL_MAX_LINES
    SDL_Surface* spr_click[2] = {};    // sf-001 / sf-002 (color-keyed)

    // --- toolbar (CToolbarWindow, reverse of Fgos.exe @0x412a90) ---
    // 640x24 bar at y=456: sf-006 base (white, S/M logos at both ends) +
    // four 145x24 marble cells from sf-005 (normal row / pressed row per
    // button, sheet layout 4 x 48px bands: [normal 24 | pressed 24]).
    SDL_Surface* spr_tb_face = nullptr;    // sf-006, opaque
    SDL_Surface* spr_tb_cells = nullptr;   // sf-005, white = transparent
    bool tb_pressed[4] = {};

    // --- main menu (window type 10, reverse of Fgos.exe @0x4047f0) ---
    // Background sf-003 (640x480 title art, no buttons) + button sheet
    // sf-004 (168x288: item i normal cell at y=i*48, selected at y=i*48+24;
    // the paint loop @0x404ff0 blits 160x24 from sheet x=0 to (240, 256+i*24),
    // no color key — cells are opaque plates; hit rects are the same
    // 160x24 bands, mouse hover switches to the selected cell).
    SDL_Surface* spr_menu_bg = nullptr;      // sf-003
    SDL_Surface* spr_menu_cells = nullptr;   // sf-004
    bool sprite_menu = false;                // type-10 menu is on screen
    bool menu_mouse_down = false;            // LMB held: hover shows only
                                             // while pressed (wParam MK_LBUTTON
                                             // is stored at +0xe0 by 0x4033a0;
                                             // the move handler 0x4050d0 ANDs
                                             // it with PtInRect, the down
                                             // handler 0x405080 highlights
                                             // unconditionally, the up handler
                                             // 0x405130 activates)
    static const int MM_X = 240, MM_Y0 = 256, MM_W = 160, MM_H = 24, MM_N = 6;

    // --- system screens (window types 12..15, ctors 0x411640/0x4108e0/
    // 0x40ae80/0x40a9a0; routing per start.psf: 2->14 load, 3->12 omake,
    // 4->13 config, 5->15 help) ---
    // Full-bg screens; types 13..15 additionally blit a 160x24
    // 「タイトルに戻る」 button at (240, 382) from sheets sf-019/028/030
    // (normal row y=0, pressed y=24 — paint 0x41114a, hit rects +0x590 /
    // +0x634 hold (240,382,400,406) on all three). Type 12 (S.M SOUND
    // OPERATING SYSTEM — omake gallery + CD player, sf-014/015/016/024)
    // has no return button; bg only for now.
    SDL_Surface* spr_sys_bg[4] = {};    // types 12..15 <- sf-013/017/020/029
    SDL_Surface* spr_sys_btn[4] = {};   // nullptr, sf-019, sf-028, sf-030
    int sys_screen = 0;                 // active screen type (0 = none)
    bool sys_btn_on = false;            // 戻る button pressed state
    int menu_choice = 0;                // --menu-choice: first headless pick
    static const int SB_X = 240, SB_Y = 382, SB_W = 160, SB_H = 24;

    // --- name entry (window type 6, CTextWindow ctor 0x40c730) ---
    // Sprites: sf-007 bg; sf-008/sf-009 = 7 mode buttons 100x24 (normal /
    // active); sf-010 = page arrows; sf-011/012/027 = 50-cell katakana
    // reading grid 30x30 (normal / blink / red). Layout from the rect init
    // 0x40cbb0: buttons cascade diagonally on the right; grid 10x5 at
    // (306,292); candidates = 16x6x20px text cells at (72,132) (hit test
    // 0x40d0cd); page arrows at (18,317)=next / (18,107)=prev. Default
    // name 外崎史也 is pre-filled (ctor +0x630/+0x640), state=4, kanji
    // mode with the ア page. 決定 stores both buffers (0x40d598 → options
    // 0x420c20/0x420c1c → here: interpreter &姓&/&名& fields).
    SDL_Surface* spr_ne_bg = nullptr;       // sf-007
    SDL_Surface* spr_ne_btn = nullptr;      // sf-008
    SDL_Surface* spr_ne_btn_hi = nullptr;   // sf-009
    SDL_Surface* spr_ne_arrow = nullptr;    // sf-010
    SDL_Surface* spr_ne_kb = nullptr;       // sf-011
    SDL_Surface* spr_ne_kb_hi = nullptr;    // sf-012
    SDL_Surface* spr_ne_kb_red = nullptr;   // sf-027
    bool name_ui = false;                   // sprite name-entry active
    int ne_state = 4;                       // next slot 0..4
    uint16_t ne_buf[2][2] = {{0x8a4f, 0x8de8}, {0x8e6a, 0x96e7}};  // 外崎/史也
    int ne_mode = 3;                        // 0=平仮名 1=片仮名 2=英数字 3=漢字
    int ne_scroll = 0;                      // kanji page offset (flat dict)
    int ne_group = -1;                      // selected reading cell (red)
    uint16_t ne_cand[96] = {};              // candidate page (CP932, 0 = blank)
    int ne_hover_btn = -1, ne_hover_cell = -1, ne_hover_cand = -1,
        ne_hover_arrow = -1;
    Interpreter* interp = nullptr;          // set by main() for &姓&/&名&
    static constexpr int NE_BTN_RECT[7][4] = {
        {497, 85, 597, 109}, {467, 115, 567, 139}, {437, 145, 537, 169},
        {407, 175, 507, 199}, {525, 175, 625, 199}, {495, 205, 595, 229},
        {465, 235, 565, 259}};
    static constexpr int NE_GRID_X = 306, NE_GRID_Y = 292, NE_CELL = 30;  // 10x5
    static constexpr int NE_CAND_X = 72, NE_CAND_Y = 132, NE_CCELL = 20;  // 16x6
    static constexpr int NE_ARROW_RECT[2][4] = {{18, 317, 48, 347},
                                                {18, 107, 48, 137}};  // next, prev
    // name text: fixed 20px widget cells measured from the PC reference
    // (ink 外崎 at x 155.5, 史也 at 298.5, ink y 70..86 — widget call
    // 0x40a670 passes y = 0x46 = 70)
    static constexpr int NE_NAME_X[2] = {155, 298}, NE_NAME_CELL = 20,
                         NE_NAME_Y = 87;

    // --- save system (CFgosData, Fgos.exe 0x407e80 save / 0x408220 load) ---
    // Right-click while reading opens the context menu (sf-022: labels
    // スクリーン/メッセージ/効果音/BGM/セーブ/ロード/ヘルプ/終了 baked into the
    // bitmap). セーブ/ロード open the 10-slot list: sf-025 (save) / sf-026
    // (load) 360x200 panels with 「ファイル 1..10」 labels baked in at a
    // ~19.5px pitch; the engine draws the slot data (player name + save
    // time "%s %s%s %d/%02d/%02d %02d:%02d", 0x40b5c4) beside each label —
    // empty slot => 「｜データがありません｜」 (0x421074). Picking a slot asks
    // for confirmation (save.fgf/load.fgf svf/lf-001 240x120 panels +
    // YES/NO buttons svf-002..005). The original writes ./SYSTEM/GAME%d.sav
    // (1..10; slot 0 = the toolbar << quickload slot). The four settings
    // items open the config screen (window type 13, sf-017 — same screen
    // as the title menu), ヘルプ the help screen (type 15), 終了 the quit
    // confirm (quit.fgf). Panel placement is centered — no reference
    // capture of the open menu yet; to be trued up against a wine
    // screenshot later.
    enum class Ov { None, Ctx, SlotList, Confirm };
    Ov overlay = Ov::None;
    int ov_sel = 0;               // ctx item / slot (0-based)
    int ov_slot_mode = 0;         // SlotList: 1 = save, 2 = load
    int confirm_kind = 0;         // Confirm: 0 = save, 1 = load, 2 = quit
    int confirm_slot = 0;
    bool confirm_on_yes = false;  // hover state of the YES button
    SDL_Surface* spr_ctx_menu = nullptr;    // sf-022 (300x160, 8 rows)
    SDL_Surface* spr_slots[2] = {};         // sf-025 save / sf-026 load
    SDL_Surface* spr_sphere = nullptr;      // sf-021 cell 0 (48x30 bullet)
    SDL_Surface* spr_confirm[3] = {};       // svf-001 / lf-001 / qf-001
    SDL_Surface* spr_btn_yes[2] = {};       // normal / highlight
    SDL_Surface* spr_btn_no[2] = {};        // normal / highlight
    int cur_cd_track = 0;         // last CDP n -> G_CDTRACK
    int cur_cg_number = -1;       // last GL n -> G_GRPINDEX
    bool ctx_allowed = false;     // context menu only at a reading wait
    bool just_loaded = false;     // a load happened mid-wait: stay put
    bool quit_requested = false;  // quit confirm YES
    // settings (context menu opens the config screen; keys act on it —
    // the sf-017 selection markers are not reversed yet)
    bool cfg_fullscreen = false;
    int cfg_speed = 1;            // 0 遅い / 1 標準 / 2 速い / 3 ウェイト無し
    bool cfg_sound = true;
    static const int CTX_N = 8;
    // sf-022 is a 3-column sheet (100x160 each): col0 normal, col1 the
    // red-purple SELECTED tint, col2 pressed (col0/col2 are near-identical,
    // 14512/16000 px). The menu shows ONE column; the selected row blits
    // its 100x20 strip from col1 — the original's highlight mechanism.
    static constexpr int CTX_X = 270, CTX_Y = 160, CTX_W = 100, CTX_H = 160,
                         CTX_ROW_H = 20;
    static constexpr int SLOT_PX = 140, SLOT_PY = 140, SLOT_N = 10;
    // label pitch measured on the sf-025 panel: ファイル 1 at y=10,
    // ファイル 10 at y=186 -> 19.55px/row (fixed point x100)
    static constexpr int SLOT_ROW0 = 10, SLOT_PITCH_X100 = 1955;
    static constexpr int CONF_PX = 200, CONF_PY = 150, CONF_BW = 100,
                         CONF_BH = 24, CONF_BY = 292;
    // slot list cache (refreshed when the list opens)
    struct SlotInfo {
        bool exists = false;
        std::u32string line;      // name + date, or 「データがありません」
    };
    SlotInfo slot_cache[SLOT_N];

    void refresh_slot_cache() {
        for (int i = 0; i < SLOT_N; i++) {
            slot_cache[i] = SlotInfo{};
            char path[64];
            std::snprintf(path, sizeof path, "GAME%d.sav", i + 1);
            SavFile g;
            if (!g.load(sav_path(path))) continue;
            slot_cache[i].exists = true;
            std::u32string name1 = cp932_to_utf32(g.get_str("G_NAME1"));
            std::u32string name2 = cp932_to_utf32(g.get_str("G_NAME2"));
            int32_t t = g.get_int("G_TIME", 0);
            char dbuf[40];
            time_t tt = (time_t)t;
            struct tm* tmv = localtime(&tt);
            // the original prints tm_year raw (98 on a 1998 machine); we
            // print the real year — a deliberate port fix
            if (tmv)
                std::snprintf(dbuf, sizeof dbuf, " %04d/%02d/%02d %02d:%02d",
                              tmv->tm_year + 1900, tmv->tm_mon + 1,
                              tmv->tm_mday, tmv->tm_hour, tmv->tm_min);
            else
                std::snprintf(dbuf, sizeof dbuf, " ----/--/-- --:--");
            slot_cache[i].line = name1 + U" " + name2 + utf8_to_utf32(dbuf);
        }
    }

    std::string sav_dir() const { return game_dir + "/System"; }
    std::string sav_path(const char* name) const {
        return sav_dir() + "/" + name;
    }
    void ensure_sav_dir() const {
        // the original expects ./SYSTEM to exist next to the exe; we
        // create it on demand (first save)
        mkdir(sav_dir().c_str(), 0755);
    }

    // build the GAME save from live state (record set of 0x407e80 + the
    // user's reference save GAME1.sav)
    void save_game(int slot) {
        ensure_sav_dir();
        SavFile g = SavFile::create("FGOS GAME DATA FILE V1.0", 256);
        g.set_str("G_SCRIPT", interp ? interp->current_file() : "start");
        g.set_int("G_STEP", interp ? interp->node_index() : 0);
        g.set_str("G_FGFNAME", "System.fgf");
        g.set_int("G_GRPINDEX", cur_cg_number);
        g.set_str("G_GRPNAME", "");
        g.set_int("G_GRPLASTLOAD", 1);
        g.set_int("G_CDTRACK", cur_cd_track);
        g.set_int("G_TIME", (int32_t)time(nullptr));
        g.set_str("G_NAME1", utf32_to_cp932(interp ? interp->surname : U"？？？"));
        g.set_str("G_NAME2", utf32_to_cp932(interp ? interp->given_name : U"？？？"));
        for (int i = 0; i < NVL_MAX_LINES; i++) {
            char name[16];
            std::snprintf(name, sizeof name, "G_TEXT%d", i);
            g.set_str(name, i < (int)nvl.size()
                               ? utf32_to_cp932(nvl[i].text)
                               : "");
        }
        g.set_int("G_TEXTFIGUR", 0);
        g.set_int("G_TEXTLINE", (int32_t)nvl.size());
        // G_FIG/G_LIN are internal text-window counters of the original
        // (not mirrored here; values from the reference save kept as-is)
        g.set_int("G_FIG", 8);
        g.set_int("G_LIN", 0);
        g.set_int("TOOL", show_toolbar ? 1 : 0);
        g.set_int("NOVEL", auto_mode ? 1 : 0);
        char path[64];
        std::snprintf(path, sizeof path, "GAME%d.sav", slot);
        if (!g.save(sav_path(path))) {
            log(std::string("save failed: ") + sav_path(path));
            return;
        }
        log(std::string("saved: ") + path + " (" + interp->current_file() +
            " node " + std::to_string(interp->node_index()) + ", " +
            std::to_string(nvl.size()) + " lines)");
        // The original persists SYSTEM.SAV only at app exit (0x4096b3
        // case 2); we also snapshot it at save time so a killed process
        // cannot lose the script variables.
        persist_system_sav();
    }

    // restore a GAME save: interpreter position, NVL page, names, CG, BGM
    bool load_game(int slot) {
        char path[64];
        std::snprintf(path, sizeof path, "GAME%d.sav", slot);
        SavFile g;
        if (!g.load(sav_path(path))) {
            log(std::string("load: no save ") + sav_path(path));
            return false;
        }
        std::string script = g.get_str("G_SCRIPT");
        int node = g.get_int("G_STEP", -1);
        if (script.empty() || node < 0 || !interp ||
            !interp->resume(script, node)) {
            log("load: bad G_SCRIPT/G_STEP in " + std::string(path));
            return false;
        }
        // NVL page (G_TEXT0..12 + G_TEXTLINE)
        nvl.clear();
        for (int i = 0; i < NVL_MAX_LINES; i++) {
            char name[16];
            std::snprintf(name, sizeof name, "G_TEXT%d", i);
            std::string raw = g.get_str(name);
            if (raw.empty()) continue;
            NvlLine l;
            l.text = cp932_to_utf32(raw);
            nvl.push_back(l);
        }
        text_hidden = false;
        // names (the original mirrors them back into script vars C/D)
        interp->surname = cp932_to_utf32(g.get_str("G_NAME1"));
        interp->given_name = cp932_to_utf32(g.get_str("G_NAME2"));
        interp->var_set("c", utf32_to_utf8(interp->surname));
        interp->var_set("d", utf32_to_utf8(interp->given_name));
        // CG: the loader hardcodes event.fgf + group index (0x408402)
        cur_cg_number = g.get_int("G_GRPINDEX", -1);
        if (cur_cg_number >= 0) {
            load_cg(cur_cg_number);
            show_cg(1);   // the original resumes through the GI-1 fade
        } else {
            clear_cg();
        }
        // BGM
        cur_cd_track = g.get_int("G_CDTRACK", 0);
        if (cfg_sound) bgm_play(cur_cd_track, true);
        // window options
        show_toolbar = g.get_int("TOOL", 1) != 0 && interp->dialect() != Dialect::CC;
        auto_mode = g.get_int("NOVEL", 0) != 0;
        log("loaded: " + std::string(path) + " -> " + script + " node " +
            std::to_string(node) + " (" + std::to_string(nvl.size()) +
            " page lines, CG " + std::to_string(cur_cg_number) + ")");
        return true;
    }

    // SYSTEM.SAV = the 26 script variables A..Z (persisted across
    // sessions; the original writes it at app exit). Our variables are
    // strings; numeric content round-trips as int records.
    void persist_system_sav() {
        if (!interp || interp->dialect() != Dialect::FGOS) return;
        ensure_sav_dir();
        SavFile s = SavFile::create("FGOS SYSTEM DATA FILE V1.0", 26);
        for (char c = 'A'; c <= 'Z'; c++) {
            std::string key(1, c);
            std::string val = interp->var_get(key, "");
            if (val.empty()) continue;   // never assigned: unused slot
            char name[2] = {c, 0};
            // numeric -> int record, else CP932 string record
            bool num = !val.empty();
            for (char d : val)
                if (d < '0' || d > '9') { num = false; break; }
            if (num) s.set_int(name, std::atoi(val.c_str()));
            else s.set_str(name, utf32_to_cp932(utf8_to_utf32(val)));
        }
        s.save(sav_path("SYSTEM.SAV"));
    }

    void restore_system_sav() {
        SavFile s;
        if (!s.load(sav_path("SYSTEM.SAV")) || !interp) return;
        for (const SavVar& v : s.slots()) {
            if (v.name.size() != 1 || v.type == 0) continue;
            std::string key = v.name;
            key[0] = (char)std::tolower((unsigned char)key[0]);
            if (v.type == 1)
                interp->var_set(key, std::to_string(v.int_val));
            else
                interp->var_set(key, utf32_to_utf8(cp932_to_utf32(v.str_val)));
            // 'C'/'D' carry the player name (see sav.h)
            if (v.name == "C" && v.type == 2)
                interp->surname = cp932_to_utf32(v.str_val);
            if (v.name == "D" && v.type == 2)
                interp->given_name = cp932_to_utf32(v.str_val);
        }
        log("system: SYSTEM.SAV variables restored (" +
            std::to_string(s.slots().size()) + " slots)");
    }

    bool show_toolbar = false;             // FGOS dialect only
    bool text_hidden = false;              // btn3 (x): hide the NVL window
    bool auto_mode = false;                // btn2 (<>): auto-advance waits
    bool waiting_click = false;            // interpreter is at WaitClick
    bool wait_page_end = false;            // TL wait (sf-001) vs TP/page (sf-002)
    Uint32 auto_wait_start = 0;            // ticks when the current wait began

    static const int TB_Y = 456, TB_BTN_X0 = 30, TB_BTN_W = 145, TB_BTNS = 4;

    // --- overlays ---
    struct Selector {
        bool active = false;
        std::u32string title;
        std::vector<std::u32string> opts;
        int sel = 0;
        bool cs_choice = false;               // CS развилка (оригинальный layout)
        bool name_entry = false;              // WM type 6
        std::string input_utf8;
    } sel;

    // --- screenshot bookkeeping ---
    std::string shot_dir;
    int shots = 0, cg_count = 0;

    void log(const std::string& msg) override { std::printf("[fgos] %s\n", msg.c_str()); }

    // ---------------- Host: presentation ----------------
    size_t append_text(const std::vector<std::u32string>& lines, bool centered) override {
        // Returns how many INPUT lines were fully placed (a page never splits
        // a script line: if its wrapped form does not fit, the whole line
        // goes to the next page).
        size_t consumed = 0;
        for (auto& l : lines) {
            auto wrapped = font.wrap(l, W - NVL_MARGIN_L - NVL_MARGIN_R);
            if (nvl.size() + wrapped.size() > (size_t)NVL_MAX_LINES) {
                if (nvl.empty() && wrapped.size() > (size_t)NVL_MAX_LINES) {
                    // pathological: one script line longer than a whole page
                    // (not present in shipped scripts) — fill the page, clip
                    for (int i = 0; i < NVL_MAX_LINES; i++)
                        nvl.push_back({wrapped[(size_t)i], centered});
                    return consumed + 1;
                }
                break;
            }
            for (auto& wl : wrapped) nvl.push_back({wl, centered});
            consumed++;
        }
        return consumed;
    }
    void clear_text() override { nvl.clear(); }

    void set_bg_from_bmp(const BmpImage& img) {
        if (bg) { SDL_FreeSurface(bg); bg = nullptr; }
        if (!img.valid()) return;
        bg = SDL_CreateRGBSurfaceWithFormat(0, img.width(), img.height(), 32,
                                            SDL_PIXELFORMAT_ARGB8888);
        SDL_LockSurface(bg);
        std::memcpy(bg->pixels, img.rgba.data(), (size_t)img.width() * img.height() * 4);
        SDL_UnlockSurface(bg);
    }

    void load_cg(int number) override {
        cur_cg_number = number;    // G_GRPINDEX (save system)
        char name[16];
        std::snprintf(name, sizeof name, "%03d.bmp", number);
        const FGFEntry* e = event_fgf.find(name);
        if (!e) { log(std::string("CG not found: ") + name); return; }
        BmpImage img;
        std::vector<uint8_t> data = event_fgf.read(*e);
        if (!img.load(data.data(), data.size())) { log(std::string("CG decode failed: ") + name); return; }
        if (img.is_stub()) {           // 1x1 placeholder slots = "no CG"
            clear_cg();
            return;
        }
        set_bg_from_bmp(img);
        cg_count++;
        if (!shot_dir.empty() && shots < 40) screenshot("cg");
    }
    void clear_cg() override {
        if (bg) { SDL_FreeSurface(bg); bg = nullptr; }
        cg_fade_active = false;      // a reset kills any running transition
        nvl_dim_latch = false;       // scene reset: the scrim goes with it
    }

    // ---- GI fade-in (reverse of Fgos.exe 0x401f90/0x402170) ----
    // State 6: SetTimer(hwnd, 0, 3ms, NULL) — WM_TIMER coalesces to ~50ms
    // on Win9x (calibrated by the click-indicator blink: toggle every 10
    // ticks = 500ms, 0x40e97e/0x40e9a8). Each of the 15 ticks lifts every
    // channel of every pixel by +16, clamped at the target color; the
    // start state is target&15 (8-bit palette path) / zeroed buffer
    // (24-bit path) — visually "develops" from black, dark colors settle
    // first. The window is input-disabled for the duration (state 6 ->
    // EnableWindow(hwnd,0), restored at state 9) — but the script itself
    // does NOT pause: 0x410770 returns at once, the executor steps into
    // the first text wait, and the wait turns interactive only after the
    // 15th tick (state 9).
    static const int FADE_TICKS = 15;
    static const int FADE_TICK_MS = 50;
    Uint32 cg_fade_start = 0;
    bool cg_fade_active = false;
    bool nvl_dim_latch = false;      // scrim held across the fade window

    bool show_cg(int mode) override {
        if (mode != 1 || !bg || headless) return false;   // 0 = instant
        cg_fade_active = true;
        cg_fade_start = SDL_GetTicks();
        nvl_dim_latch = true;
        return true;
    }

    // display value at tick t: min(target, (target&15) + 16*t)
    void apply_cg_fade() {
        int tick = (int)(SDL_GetTicks() - cg_fade_start) / FADE_TICK_MS;
        if (tick >= FADE_TICKS) { cg_fade_active = false; return; }
        SDL_LockSurface(frame);
        Uint32* px = (Uint32*)frame->pixels;
        int n = frame->w * frame->h;
        Uint32 lift = 16u * (Uint32)tick;
        for (int i = 0; i < n; i++) {
            Uint32 p = px[i];
            Uint32 r = (p >> 16) & 0xFF, g = (p >> 8) & 0xFF, b = p & 0xFF;
            r = std::min(r, (r & 0xFu) + lift);
            g = std::min(g, (g & 0xFu) + lift);
            b = std::min(b, (b & 0xFu) + lift);
            px[i] = 0xFF000000u | (r << 16) | (g << 8) | b;
        }
        SDL_UnlockSurface(frame);
    }

    // ---------------- Host: audio ----------------
    void bgm_play(int n, bool loop) override {
        // CDP n f maps to MCI cdaudio TMSF play of physical track n (proven
        // in Fgos.exe @0x40bb90: MCI_OPEN "cdaudio" -> MCI_SET TMSF ->
        // MCI_PLAY with dwFrom = track byte; loop via MM_MCINOTIFY + field
        // 0x414). Track 1 is the disc's data track: MCI "plays" it as
        // silence, audibly stopping the previous BGM — so 0 and 1 both mean
        // stop here. Tracks 2..17 are CD-DA audio; they live in
        // <gamedir>/CDDA/ as trackNN.wav extracted from the original disc.
        if (n <= 1) { audio.stop_bgm(); cur_cd_track = 0; return; }
        cur_cd_track = n;      // G_CDTRACK (save system)
        if (!cfg_sound) return;   // sound OFF: remember the track, stay quiet
        char name[32];
        std::snprintf(name, sizeof name, "track%02d.wav", n);
        std::string p = cdda_dir.find(name);
        if (p.empty()) {
            log(std::string("cdda track missing: ") + name +
                " — rip audio tracks into <gamedir>/CDDA/");
            audio.stop_bgm();
            return;
        }
        if (!audio.play_bgm(p, loop)) { log("cdda load failed: " + p); return; }
        log(std::string("bgm: ") + name + (loop ? " (loop)" : " (once)"));
    }
    void bgm_stop() override { audio.stop_bgm(); }
    void se_play(int n) override {
        if (n < 0 || !cfg_sound) return;
        std::string p = sound_dir.find(Audio::wav_name(n));
        if (p.empty()) { log("se missing: " + Audio::wav_name(n)); return; }
        audio.play_se(p);
    }
    void se_stop() override { audio.stop_se(); }

    // ---------------- Host: Cross Channel (logged stubs) ----------------
    // SE comes from the unpacked se.pd (game_dir/se, PackOnly container,
    // plain Ogg Vorbis 44.1 kHz); voice/bgm need voice.pd/bgm.pd which are
    // not unpacked yet. Slot semantics: 0=voice 1=BGM 2/3=SE (cc.exe WVP).
    void audio_play(int slot, const std::string& file, int f1, int, int) override {
        const char* ch_name[] = {"voice", "bgm", "se", "se2"};
        const char* nm = slot >= 0 && slot < 4 ? ch_name[slot] : "?";
        if (slot != Audio::Se && slot != Audio::Se2) {
            log(std::string("cc audio[") + nm + "]: " + file +
                " — needs voice.pd/bgm.pd (not unpacked yet)");
            return;
        }
        std::string path = se_dir.find(file);   // case-insensitive
        if (path.empty()) {
            log(std::string("cc audio[") + nm + "]: missing " + file);
            return;
        }
        audio.play(slot == Audio::Se ? Audio::Se : Audio::Se2, path, f1 != 0);
        log(std::string("cc audio[") + nm + "]: playing " + file +
            (f1 ? " (loop)" : ""));
    }
    void audio_stop_slot(int slot) override {
        if (slot >= 0 && slot < 4) audio.stop((Audio::Slot)slot);
    }
    void system_se(int n, int mode) override {
        // SEF n mode: system sound by number; 9/10/99/101 map into se.pd,
        // 0/109/152/153/155 are install-dir sounds we do not have yet
        char name[16];
        std::snprintf(name, sizeof name, "se%03d.ogg", n);
        std::string path = se_dir.find(name);
        if (path.empty()) {
            log("cc sef " + std::to_string(n) + " mode " + std::to_string(mode) +
                ": not in se.pd (system sound, needs Sound/ dir)");
            return;
        }
        audio.play(Audio::Se, path, mode == 1);
    }
    void movie_play(const std::string& name, int flag) override {
        log("cc movie: " + name + (flag ? " (loop)" : ""));
    }
    void movie_stop() override { log("cc movie: stop"); }
    void load_cg_file(int layer, const std::string& name) override {
        log("cc cg[" + std::to_string(layer) + "]: " + name);
    }
    void window_open(int id, const std::string& mode, int x, int y, int w, int h) override {
        log("cc window " + std::to_string(id) + " open: " + mode +
            " " + std::to_string(x) + "," + std::to_string(y) +
            " " + std::to_string(w) + "x" + std::to_string(h));
    }
    void window_close(int id) override {
        log("cc window " + std::to_string(id) + " close");
    }
    void cc_misc(const std::string& cmd, const std::string& args) override {
        log("cc misc: " + cmd + (args.empty() ? "" : " " + args));
    }

    // ---------------- Host: interaction ----------------
    int show_menu(const std::u32string& title, int type) override {
        if (type == 6) return name_entry();
        if (type == 9 || type == 11) {
            // start.psf :MAIN after the name entry: WM 9 creates the script
            // (NVL) window, WM 11 the CToolbarWindow (factory 0x409e12, ctors
            // 0x40df10 / 0x412a90). Window creation, not a selector: the
            // original returns immediately ($A is only stored into
            // $NOVEL/$TOOL and fed back to the AW no-op). Showing a menu
            // here blocked the 決定 → new-game flow.
            if (type == 11) {
                show_toolbar = true;
            } else {
                nvl.clear();          // fresh script window
                text_hidden = false;
            }
            return 1;
        }
        if (type == 10) {
            // Main menu = window type 10 (ctor 0x4047f0): sf-003 background
            // + six 160x24 button cells from sf-004 at (240, 256+i*24).
            // Labels are baked into the sprites (最初から始める…ゲーム終了);
            // result is $I = 1..6 per start.psf. Falls back to a text menu
            // only when system.fgf is missing (CC mode).
            if (spr_menu_bg && spr_menu_cells) {
                sprite_menu = true;
                sel.active = true;
                sel.title.clear();
                sel.opts.clear();
                sel.sel = -1;   // nothing hovered until the button is pressed
                menu_mouse_down = false;
                // The original plays the title BGM from the window itself:
                // after creating the type-10 window the engine calls the CDS
                // handler (stop) and then CDP 7 1 (0x404c14/0x404c2a) — CD-DA
                // track 7 looped; on close (WM_TIMER state 3 @0x404dec) it
                // stops again.
                bgm_play(7, true);
                if (!shot_dir.empty() && shots < 40) screenshot("mainmenu");
                int r;
                if (headless && menu_choice != 0) {  // --menu-choice test hook
                    r = menu_choice;
                    menu_choice = 0;
                } else {
                    r = run_selector();
                }
                bgm_stop();
                sprite_menu = false;
                sel.active = false;
                return r;
            }
            static const char* items[] = {
                "はじめから", "つづきから", "おまけ", "設定", "補足説明", "やめる",
            };
            sel.active = true;
            sel.title = title;
            sel.opts.clear();
            for (auto* s : items) sel.opts.push_back(utf8_to_utf32(s));
            sel.sel = 0;
            int r = run_selector();
            sel.active = false;
            return r;
        }
        if (type >= 12 && type <= 15) {
            // System screens (start.psf routing: load=14, omake=12, config=13,
            // help=15). Sprite screens from system.fgf; the script ignores the
            // result (JP :HEAD back to the menu). Config/load/omake are
            // display-only for now: no .SAV system, no options engine yet.
            int i = type - 12;
            if (spr_sys_bg[i]) {
                sys_screen = type;
                sys_btn_on = false;
                menu_mouse_down = false;
                sel.active = true;
                sel.title.clear();
                sel.opts.clear();
                char tag[16];
                std::snprintf(tag, sizeof tag, "screen%d", type);
                if (!shot_dir.empty() && shots < 40) screenshot(tag);
                if (headless) {  // screens close immediately, menu returns
                    sys_screen = 0;
                    sel.active = false;
                    return 1;
                }
                int r = run_selector();
                sys_screen = 0;
                sel.active = false;
                return r;
            }
        }
        // generic selector (window style etc.) — option texts live in
        // system.fgf bitmaps in the original; the fallback shows numbered
        // placeholder options until those windows are reversed.
        sel.active = true;
        sel.title = title;
        sel.opts = { utf8_to_utf32("オプション１"), utf8_to_utf32("オプション２") };
        sel.sel = 0;
        int r = run_selector();
        sel.active = false;
        return r;
    }

    int show_choice(const std::u32string& q, const std::vector<std::u32string>& opts) override {
        if (opts.empty()) return 1;
        // 0x40fd20: opening the choice window CLEARS the text window first
        // (0x40fa00: buffer zeroed, line count and cursor reset) — no
        // leftover lines and no CLICK indicator on the choice screen (the
        // PC reference shows none).
        nvl.clear();
        waiting_click = false;
        sel.active = true;
        sel.cs_choice = true;
        sel.title = q;
        sel.opts = opts;
        sel.sel = -1;   // original: gfx+0xd28 = -1 — no highlight until input
        if (getenv("FGOS_DEBUG_UI") && !opts.empty()) {
            fprintf(stderr, "[dbg] CS q='%ls' opt0 cells:", sel.title.c_str());
            for (char32_t c : opts[0]) fprintf(stderr, " %04X", (unsigned)c);
            fprintf(stderr, " (n=%zu)\n", opts[0].size());
        }
        if (!headless && !shot_dir.empty() && shots < 40) screenshot("choice");
        int r = run_selector();
        sel.active = false;
        sel.cs_choice = false;
        return r;
    }

    // ---- name entry helpers (CTextWindow semantics) ----
    void ne_build_page() {
        if (ne_mode == 0) {
            for (int i = 0; i < 96; i++) ne_cand[i] = nd::HIRA[i];
        } else if (ne_mode == 1) {
            for (int i = 0; i < 96; i++) ne_cand[i] = nd::KATA[i];
        } else if (ne_mode == 2) {
            for (int i = 0; i < 96; i++) ne_cand[i] = i < 80 ? nd::ALNUM[i] : 0;
        } else {
            // kanji dictionary page (0x40d890): flat [scroll..scroll+96)
            int off = ne_scroll % nd::TOTAL;
            if (off < 0) off += nd::TOTAL;
            for (int i = 0; i < 96; i++)
                ne_cand[i] = nd::CHARS[(off + i) % nd::TOTAL];
        }
    }

    std::u32string ne_field_text(int f) {
        std::string bytes;
        for (int i = 0; i < 2; i++)
            if (ne_buf[f][i]) {
                bytes += (char)(ne_buf[f][i] >> 8);
                bytes += (char)(ne_buf[f][i] & 0xff);
            }
        return cp932_to_utf32(bytes);
    }

    void ne_reset_default() {
        // 取消 (0x40d548): reset to 外崎史也, state 4
        ne_state = 4;
        ne_buf[0][0] = 0x8a4f; ne_buf[0][1] = 0x8de8;
        ne_buf[1][0] = 0x8e6a; ne_buf[1][1] = 0x96e7;
    }

    int name_entry() {
        // Original opens with the default name pre-filled, kanji mode and
        // the ア page (open 0x40c8d1 calls the dictionary builder 0x40d890
        // with scroll 0). Result value is unused by start.psf (JP :MAIN).
        if (!spr_ne_bg || !spr_ne_btn || !spr_ne_kb) {
            // sprite fallback: keep the old text-input stub
            sel.active = true;
            sel.name_entry = true;
            sel.title = utf8_to_utf32("名前を入力（姓 名） — Enterで決定");
            sel.opts.clear();
            SDL_StartTextInput();
            int r = run_selector();
            SDL_StopTextInput();
            sel.active = false;
            sel.name_entry = false;
            return r;
        }
        ne_reset_default();
        ne_mode = 3;
        ne_scroll = 0;
        ne_group = -1;
        ne_hover_btn = ne_hover_cell = ne_hover_cand = ne_hover_arrow = -1;
        menu_mouse_down = false;
        ne_build_page();
        name_ui = true;
        sel.active = true;
        sel.title.clear();
        sel.opts.clear();
        if (!shot_dir.empty() && shots < 40) screenshot("nameentry");
        int r = 1;
        if (!headless) r = run_selector();
        name_ui = false;
        sel.active = false;
        if (r == 1 && interp) {
            // 決定 (0x40d598): store surname/given for &姓&/&名&
            interp->surname = ne_field_text(0);
            interp->given_name = ne_field_text(1);
            log("name: " + utf32_to_utf8(interp->surname) + " " +
                utf32_to_utf8(interp->given_name));
        }
        return r;
    }

    // ---------------- rendering ----------------
    void compose_frame() {
        SDL_FillRect(frame, nullptr, SDL_MapRGBA(frame->format, 0, 0, 0, 255));
        if (bg) {
            // CG at NATIVE size, 1:1, centered in the 640x456 drawing area
            // (the exe has no StretchBlt anywhere — CBmp::CopyBits 0x4042e0
            // is a rep-movsd 1:1 copier; the 1998 reference shows CG 200
            // 640x394 at y=31 with black letterbox bands above and below;
            // the layer→screen blit is 640x456, toolbar at y=456)
            SDL_Rect dst{(W - bg->w) / 2, (456 - bg->h) / 2, bg->w, bg->h};
            SDL_BlitSurface(bg, nullptr, frame, &dst);
        }
        // NVL dim — reverse of Fgos.exe 0x4027f0(level): per channel
        // v -> max(0, v - 16*level). The scene runs at level 4 (=64,
        // "push 0x4" at 0x40e9ea / 0x40eca0 / 0x4027b8): a SUBTRACTIVE
        // crush, not an alpha scrim — dark tones clip to pure black, the
        // CG's warm midtones survive (the 1998 reference measures raw-64
        // exactly across the range). The x0.615-toward-(0,0,9) dim seen in
        // VNDB captures belongs to the Plus 2000 release, a different
        // render path. Text glyphs (palette 246+) and the toolbar child
        // window are outside the 236-entry dim loop and stay bright.
        // nvl_dim_latch (set by show_cg mode 1) keeps the dim continuous
        // across the fade and the gap after TP; GO resets it with the scene.
        bool nvl_scrim = (!nvl.empty() || nvl_dim_latch) && !text_hidden;
        if (nvl_scrim) dim_sub(NVL_DIM_SUB);
        // GI-1 fade-in transforms the CG+dim composite only: text glyphs
        // stay bright (the original's fade touches palette entries 0..235,
        // the static text colors 246+ are untouched) and the toolbar is a
        // separate child window in the original, drawn after. The fade
        // develops toward the DIMMED targets (the palette it syncs was
        // already dimmed by 0x4027f0 before the transition ticker runs).
        if (cg_fade_active) apply_cg_fade();
        if (!nvl.empty() && !text_hidden) draw_nvl();
        if (sel.active) draw_selector();
        if (overlay != Ov::None) draw_overlay();
        // No toolbar over the main menu / system screens: the original title
        // capture has none (the toolbar setting is chosen by WM 11 *after*
        // the menu).
        if (show_toolbar && !sprite_menu && !sys_screen && !name_ui)
            draw_toolbar();   // topmost, like the child window
    }

    // BMP entry -> ARGB surface (shared by every sprite loader here)
    SDL_Surface* bmp_to_surface(FGFArchive& arc, const FGFEntry* e,
                                bool key_white) {
        if (!e) return nullptr;
        std::vector<uint8_t> data = arc.read(*e);
        BmpImage img;
        if (!img.load(data.data(), data.size())) return nullptr;
        SDL_Surface* s = SDL_CreateRGBSurfaceWithFormat(
            0, img.width(), img.height(), 32, SDL_PIXELFORMAT_ARGB8888);
        if (!s) return nullptr;
        SDL_LockSurface(s);
        std::memcpy(s->pixels, img.rgba.data(),
                    (size_t)img.width() * img.height() * 4);
        SDL_UnlockSurface(s);
        if (key_white)
            SDL_SetColorKey(s, SDL_TRUE, SDL_MapRGB(s->format, 255, 255, 255));
        return s;
    }

    // load sf-001/sf-002 ("CLICK" banners) from system.fgf, green (0,128,0)
    // keyed out — they are the original 1998 release's click indicator
    // (the Plus 2000 release uses a smaller 25x21 sprite)
    void load_ui_sprites() {
        const char* names[2] = {"sf-001.bmp", "sf-002.bmp"};
        for (int i = 0; i < 2; i++) {
            const FGFEntry* e = system_fgf.find(names[i]);
            if (!e) continue;
            std::vector<uint8_t> data = system_fgf.read(*e);
            BmpImage img;
            if (!img.load(data.data(), data.size())) continue;
            SDL_Surface* s = SDL_CreateRGBSurfaceWithFormat(
                0, img.width(), img.height(), 32, SDL_PIXELFORMAT_ARGB8888);
            if (!s) continue;
            SDL_LockSurface(s);
            std::memcpy(s->pixels, img.rgba.data(),
                        (size_t)img.width() * img.height() * 4);
            SDL_UnlockSurface(s);
            SDL_SetColorKey(s, SDL_TRUE, SDL_MapRGB(s->format, 0, 128, 0));
            spr_click[i] = s;
        }
        // toolbar: sf-006 base bar (opaque) + sf-005 button cells (white key).
        // Sheet geometry from the CToolbarWindow paint loop (0x412e10):
        // cell i normal at (0, i*48), pressed at (0, i*48+24), 145x24 each.
        const FGFEntry* e6 = system_fgf.find("sf-006.bmp");
        const FGFEntry* e5 = system_fgf.find("sf-005.bmp");
        auto load_bmp = [&](const FGFEntry* e, bool key_white) -> SDL_Surface* {
            if (!e) return nullptr;
            std::vector<uint8_t> data = system_fgf.read(*e);
            BmpImage img;
            if (!img.load(data.data(), data.size())) return nullptr;
            SDL_Surface* s = SDL_CreateRGBSurfaceWithFormat(
                0, img.width(), img.height(), 32, SDL_PIXELFORMAT_ARGB8888);
            if (!s) return nullptr;
            SDL_LockSurface(s);
            std::memcpy(s->pixels, img.rgba.data(),
                        (size_t)img.width() * img.height() * 4);
            SDL_UnlockSurface(s);
            if (key_white)
                SDL_SetColorKey(s, SDL_TRUE, SDL_MapRGB(s->format, 255, 255, 255));
            return s;
        };
        spr_tb_face = load_bmp(e6, false);
        spr_tb_cells = load_bmp(e5, true);
        if (spr_click[0]) log("ui: sf-001/sf-002 click indicator loaded");
        if (spr_tb_face && spr_tb_cells) log("ui: toolbar sf-005/sf-006 loaded");
        // main menu (window type 10, ctor 0x4047f0): sf-003 background +
        // sf-004 button sheet — both opaque, no color key
        spr_menu_bg = load_bmp(system_fgf.find("sf-003.bmp"), false);
        spr_menu_cells = load_bmp(system_fgf.find("sf-004.bmp"), false);
        if (spr_menu_bg && spr_menu_cells)
            log("ui: main menu sf-003/sf-004 loaded");
        // system screens (types 12..15): backgrounds + 戻る button sheets
        const char* bg_names[4] = {"sf-013.bmp", "sf-017.bmp", "sf-020.bmp",
                                   "sf-029.bmp"};
        const char* btn_names[4] = {nullptr, "sf-019.bmp", "sf-028.bmp",
                                    "sf-030.bmp"};
        int loaded = 0;
        for (int i = 0; i < 4; i++) {
            spr_sys_bg[i] = load_bmp(system_fgf.find(bg_names[i]), false);
            spr_sys_btn[i] =
                btn_names[i] ? load_bmp(system_fgf.find(btn_names[i]), false)
                             : nullptr;
            if (spr_sys_bg[i]) loaded++;
        }
        if (loaded)
            log("ui: system screens sf-013/017/020/029 loaded (" +
                std::to_string(loaded) + "/4)");
        // name-entry screen (type 6): sf-007 bg, sf-008/009 buttons,
        // sf-010 arrows, sf-011/012/027 reading grid
        spr_ne_bg = load_bmp(system_fgf.find("sf-007.bmp"), false);
        spr_ne_btn = load_bmp(system_fgf.find("sf-008.bmp"), false);
        spr_ne_btn_hi = load_bmp(system_fgf.find("sf-009.bmp"), false);
        spr_ne_arrow = load_bmp(system_fgf.find("sf-010.bmp"), false);
        spr_ne_kb = load_bmp(system_fgf.find("sf-011.bmp"), false);
        spr_ne_kb_hi = load_bmp(system_fgf.find("sf-012.bmp"), false);
        spr_ne_kb_red = load_bmp(system_fgf.find("sf-027.bmp"), false);
        if (spr_ne_bg && spr_ne_btn && spr_ne_kb)
            log("ui: name entry sf-007..012/027 loaded");
        // context menu (right-click while reading): sf-022 panel (labels
        // baked in); slot lists sf-025 (save) / sf-026 (load) with the
        // 「ファイル 1..10」 labels baked in; sf-021 sphere bullet strip
        spr_ctx_menu = load_bmp(system_fgf.find("sf-022.bmp"), false);
        spr_slots[0] = load_bmp(system_fgf.find("sf-025.bmp"), false);
        spr_slots[1] = load_bmp(system_fgf.find("sf-026.bmp"), false);
        if (const FGFEntry* e = system_fgf.find("sf-021.bmp")) {
            SDL_Surface* strip = load_bmp(e, true);
            if (strip && strip->w >= 48) {
                SDL_Rect cut{0, 0, 48, 30};
                spr_sphere = SDL_CreateRGBSurfaceWithFormat(
                    0, 48, 30, 32, SDL_PIXELFORMAT_ARGB8888);
                if (spr_sphere) {
                    SDL_SetColorKey(spr_sphere, SDL_TRUE,
                                    SDL_MapRGB(spr_sphere->format, 255, 255, 255));
                    SDL_BlitSurface(strip, &cut, spr_sphere, nullptr);
                }
                SDL_FreeSurface(strip);
            }
        }
        if (spr_ctx_menu && spr_slots[0])
            log("ui: context menu sf-022 + slot panels sf-025/026 loaded");
    }

    // save/load/quit confirmation panels (called once the archives are
    // open — see main())
    void load_confirm_sprites() {
        struct { FGFArchive* arc; const char* panel, *yes, *yes_hi,
                 *no, *no_hi; } conf[3] = {
            {&save_fgf, "svf-001.bmp", "svf-002.bmp", "svf-003.bmp",
             "svf-004.bmp", "svf-005.bmp"},
            {&load_fgf, "lf-001.bmp", "lf-002.bmp", "lf-003.bmp",
             "lf-004.bmp", "lf-005.bmp"},
            {&quit_fgf, "qf-001.bmp", "qf-002.bmp", "qf-003.bmp",
             "qf-004.bmp", "qf-005.bmp"},
        };
        int panels = 0;
        for (int i = 0; i < 3; i++) {
            FGFArchive& a = *conf[i].arc;
            if (!a.entries().empty()) {
                spr_confirm[i] = bmp_to_surface(a, a.find(conf[i].panel), false);
                spr_btn_yes[0] = bmp_to_surface(a, a.find(conf[i].yes), false);
                spr_btn_yes[1] = bmp_to_surface(a, a.find(conf[i].yes_hi), false);
                spr_btn_no[0] = bmp_to_surface(a, a.find(conf[i].no), false);
                spr_btn_no[1] = bmp_to_surface(a, a.find(conf[i].no_hi), false);
                if (spr_confirm[i]) panels++;
            }
        }
        if (panels) log("ui: save/load/quit confirm panels loaded (" +
                        std::to_string(panels) + "/3)");
    }

    void blit_glyph(Font& f, const Font::Glyph& g, int px, int py,
                    uint32_t color) {
        const uint8_t* atlas = f.atlas_data();
        uint32_t* dst = (uint32_t*)frame->pixels;
        int fw = frame->pitch / 4;
        for (int y = 0; y < g.h; y++) {
            int dy = py + g.y0 + y;
            if (dy < 0 || dy >= H) continue;
            for (int x = 0; x < g.w; x++) {
                int dx = px + g.x0 + x;
                if (dx < 0 || dx >= W) continue;
                uint8_t a = atlas[(size_t)(g.ay + y) * f.atlas_w() + g.ax + x];
                if (!a) continue;
                uint32_t bgpix = dst[dy * fw + dx];
                uint32_t br = (bgpix >> 16) & 0xFF, bgg = (bgpix >> 8) & 0xFF, bb = bgpix & 0xFF;
                uint32_t r = (color >> 16) & 0xFF, gr = (color >> 8) & 0xFF, b = color & 0xFF;
                uint32_t na = a;
                dst[dy * fw + dx] = 0xFF000000u |
                    ((((br * (255 - na) + r * na) / 255) & 0xFF) << 16) |
                    ((((bgg * (255 - na) + gr * na) / 255) & 0xFF) << 8) |
                    (((bb * (255 - na) + b * na) / 255) & 0xFF);
            }
        }
    }
    void blit_glyph(const Font::Glyph& g, int px, int py, uint32_t color) {
        blit_glyph(font, g, px, py, color);
    }

    void draw_text(Font& f, int x, int y, const std::u32string& s,
                   uint32_t color) {
        int cx = x;
        for (char32_t c : s) {
            const Font::Glyph* g = f.glyph(c);
            if (g) blit_glyph(f, *g, cx, y, color);
            cx += f.char_advance(c);
        }
    }

    void draw_text(int x, int y, const std::u32string& s, uint32_t color) {
        draw_text(font, x, y, s, color);
    }

    void fill_rect_alpha(const SDL_Rect& r, uint32_t rgba) {
        SDL_Surface* tmp = SDL_CreateRGBSurfaceWithFormat(0, r.w, r.h, 32, SDL_PIXELFORMAT_ARGB8888);
        SDL_FillRect(tmp, nullptr, rgba);
        SDL_BlitSurface(tmp, nullptr, frame, (SDL_Rect*)&r);
        SDL_FreeSurface(tmp);
    }

    // NVL dim, reverse of Fgos.exe 0x4027f0(level) — the truecolor loop at
    // 0x402970: per channel, v < 16*level -> 0, else v - 16*level (the
    // code adds byte(240*level), i.e. subtracts 16*level mod 256). The
    // palette variant at 0x402859 walks the 236 game entries; entries 236+
    // (text colors, toolbar) are never dimmed.
    void dim_sub(int amount) {
        SDL_LockSurface(frame);
        Uint32* px = (Uint32*)frame->pixels;
        int n = frame->w * frame->h;
        for (int i = 0; i < n; i++) {
            Uint32 p = px[i];
            Uint32 r = (p >> 16) & 0xFF, g = (p >> 8) & 0xFF, b = p & 0xFF;
            r = r > (Uint32)amount ? r - (Uint32)amount : 0;
            g = g > (Uint32)amount ? g - (Uint32)amount : 0;
            b = b > (Uint32)amount ? b - (Uint32)amount : 0;
            px[i] = 0xFF000000u | (r << 16) | (g << 8) | b;
        }
        SDL_UnlockSurface(frame);
    }

    void draw_text_outlined(int x, int y, const std::u32string& s, uint32_t color) {
        // 1px dark outline (4 passes) + fill — the PC reference text is white
        // with a thin dark border so it stays readable on bright CGs
        uint32_t dark = SDL_MapRGBA(frame->format, 16, 16, 24, 255);
        for (int dy = -1; dy <= 1; dy++)
            for (int dx = -1; dx <= 1; dx++)
                if (dx || dy) draw_text_raw(x + dx, y + dy, s, dark);
        draw_text_raw(x, y, s, color);
    }

    // same, for a caller-chosen font (save-slot data over the panel texture)
    void draw_text_outlined(Font& f, int x, int y, const std::u32string& s,
                            uint32_t color) {
        uint32_t dark = SDL_MapRGBA(frame->format, 16, 16, 24, 255);
        for (int dy = -1; dy <= 1; dy++)
            for (int dx = -1; dx <= 1; dx++)
                if (dx || dy) draw_text(f, x + dx, y + dy, s, dark);
        draw_text(f, x, y, s, color);
    }

    void draw_text_raw(int x, int y, const std::u32string& s, uint32_t color) {
        int cx = x;
        for (char32_t c : s) {
            const Font::Glyph* g = font.glyph(c);
            if (g) blit_glyph(*g, cx, y, color);
            cx += font.char_advance(c);
        }
    }

    void draw_nvl() {
        // text + wait indicator; the NVL scrim itself is drawn in
        // compose_frame (it must cover the fade window before the first
        // line too — the canonical first-scene frame shows the dim with
        // no text yet)
        uint32_t white = SDL_MapRGBA(frame->format, 255, 255, 255, 255);
        int pitch = font.line_height();
        int last_pen_x = -1, last_line_y = 0;
        for (size_t i = 0; i < nvl.size(); i++) {
            int baseline = NVL_BASELINE0 + (int)i * pitch;
            int x = NVL_MARGIN_L;
            if (nvl[i].centered) {
                int w = 0;
                for (char32_t c : nvl[i].text) w += font.char_advance(c);
                x = NVL_MARGIN_L + (W - NVL_MARGIN_L - NVL_MARGIN_R - w) / 2;
                if (x < NVL_MARGIN_L) x = NVL_MARGIN_L;
            }
            draw_text_outlined(x, baseline, nvl[i].text, white);
            // pen position after the last glyph = where the original puts the
            // wait indicator (script window 0x40fac0/0x40fc20: x = margin +
            // col*charW, y = margin + row*charH — i.e. right after the text
            // cursor of the current line)
            int pen = x;
            for (char32_t c : nvl[i].text) pen += font.char_advance(c);
            last_pen_x = pen;
            last_line_y = baseline;
        }
        // wait indicator: sf-001 (CLICK) while the page still has room,
        // sf-002 (paper sheet) when the page is full — drawn as a 26x26
        // cell right after the last line, blinking (the original toggles it
        // every 10 WM_TIMER ticks, 0x40e97e/0x40e9a8). Hidden together with
        // the text window by the toolbar x button (flag 0xd24).
        if (waiting_click && !text_hidden && last_pen_x >= 0 &&
            (spr_click[0] || spr_click[1])) {
            bool blink_on = headless || (SDL_GetTicks() / 500) % 2 == 0;
            if (blink_on) {
                // TL wait -> sf-001 (CLICK); TP wait / page overflow ->
                // sf-002 (paper) — the original's script-window states 2/3
                // vs 4/5 (0x40fa40 / 0x40fbc0)
                SDL_Surface* s = spr_click[wait_page_end ? 1 : 0];
                if (s) {
                    SDL_Rect src{0, 0, 26, 26};
                    // vertical: the box top sits on the text row's glyph top,
                    // not on the baseline — measured on the PC reference:
                    // line 0 (baseline 31) shows the indicator at dst.y 12.5,
                    // i.e. baseline - 19; the sprite's ink then spans the whole
                    // row band (antenna at the glyph tops, CLICK letters at the
                    // glyph bottoms) exactly like the original
                    SDL_Rect dst{last_pen_x, last_line_y - 19, 26, 26};
                    if (dst.x + 26 > W) dst.x = W - 26;   // keep on screen
                    int blr = SDL_BlitSurface(s, &src, frame, &dst);
                    if (getenv("FGOS_DEBUG_UI"))
                        fprintf(stderr, "[dbg] indicator %s at (%d,%d) blit=%d s=%dx%d\n",
                                wait_page_end ? "sf-002" : "sf-001", dst.x, dst.y, blr, s->w, s->h);
                }
            }
        }
    }

    // The four toolbar buttons: hit rects from CToolbarWindow::Create
    // (0x412b1d): x = 30 + i*145, width 144, y 0..23 (window-local).
    // Actions (LButtonUp dispatcher 0x412f40 jump table):
    //   0 <<  quickload ./system/game0.sav if it exists (0x412df0)
    //   1 <   advance: PostMessage(WM_LBUTTONDOWN) to the script window (0x412d10)
    //   2 <>  set skip flag 0x4253d0 + advance (0x412de0) — we expose it as
    //         an auto-mode toggle, the useful modern reading
    //   3 x   toggle text window visibility (0x412d70, flag 0xd24)
    int toolbar_button_at(int x, int y) const {
        if (y < TB_Y || y >= TB_Y + 24) return -1;
        int bx = x - TB_BTN_X0;
        if (bx < 0 || bx >= TB_BTN_W * TB_BTNS) return -1;   // end caps inert
        return bx / TB_BTN_W;
    }

    void draw_toolbar() {
        if (!spr_tb_face || !spr_tb_cells) return;
        SDL_Rect face{0, TB_Y, W, 24};
        SDL_BlitSurface(spr_tb_face, nullptr, frame, &face);
        for (int i = 0; i < TB_BTNS; i++) {
            SDL_Rect src{0, i * 48 + (tb_pressed[i] ? 24 : 0), TB_BTN_W, 24};
            SDL_Rect dst{TB_BTN_X0 + i * TB_BTN_W, TB_Y, TB_BTN_W, 24};
            SDL_BlitSurface(spr_tb_cells, &src, frame, &dst);
        }
    }

    void draw_selector() {
        if (sprite_menu) {
            // Main menu (window type 10): opaque sf-003 art covers the frame,
            // then six 160x24 cells from sf-004 (normal row y=i*48, selected
            // row y=i*48+24 when hovered, exactly like the 0x404ff0 loop).
            if (spr_menu_bg) {
                SDL_Rect dst{0, 0, W, H};
                SDL_BlitSurface(spr_menu_bg, nullptr, frame, &dst);
            }
            if (spr_menu_cells) {
                for (int i = 0; i < MM_N; i++) {
                    SDL_Rect src{0, i * 48 + (i == sel.sel ? 24 : 0), MM_W, MM_H};
                    SDL_Rect dst{MM_X, MM_Y0 + i * MM_H, MM_W, MM_H};
                    SDL_BlitSurface(spr_menu_cells, &src, frame, &dst);
                }
            }
            return;
        }
        if (sys_screen) {
            // System screen (types 12..15): opaque background, then the
            // タイトルに戻る button at (240, 382) for types 13..15 (paint
            // 0x41114a: 160x24 from the sheet, pressed = second row).
            int i = sys_screen - 12;
            if (spr_sys_bg[i]) {
                SDL_Rect dst{0, 0, W, H};
                SDL_BlitSurface(spr_sys_bg[i], nullptr, frame, &dst);
            }
            if (spr_sys_btn[i]) {
                SDL_Rect src{0, sys_btn_on ? 24 : 0, SB_W, SB_H};
                SDL_Rect dst{SB_X, SB_Y, SB_W, SB_H};
                SDL_BlitSurface(spr_sys_btn[i], &src, frame, &dst);
            }
            if (sys_screen == 13) {
                // config screen live values — our own status line (the
                // sf-017 selection markers are not reversed yet); keys:
                // F fullscreen, 1-4 message speed, M sound
                const char* speed[4] = {"遅い", "標準", "速い", "ウェイト無し"};
                std::u32string line =
                    utf8_to_utf32("画面: ") +
                    (cfg_fullscreen ? U"フルスクリーン" : U"ウィンドウ") +
                    U"  [F]   速度: " + utf8_to_utf32(speed[cfg_speed]) +
                    U"  [1-4]   音: " + (cfg_sound ? U"ON" : U"OFF") + U"  [M]";
                uint32_t white = SDL_MapRGBA(frame->format, 255, 255, 255, 255);
                draw_text_outlined(40, 440, line, white);
            }
            return;
        }
        if (name_ui) {
            // Name entry (type 6). bg + button cascade + arrows + reading
            // grid (paint 0x40cda0) + candidate/name text.
            SDL_Rect full{0, 0, W, H};
            SDL_BlitSurface(spr_ne_bg, nullptr, frame, &full);
            // 7 mode buttons: normal sf-008, hovered/pressed sf-009 row i.
            // The active input mode does NOT get a pressed look — the PC
            // reference shows 漢字 unpressed while kanji candidates are up.
            for (int i = 0; i < 7; i++) {
                bool hi = (i == ne_hover_btn);
                SDL_Surface* s = hi ? spr_ne_btn_hi : spr_ne_btn;
                if (!s) continue;
                SDL_Rect src{0, i * 24, 100, 24};
                SDL_Rect dst{NE_BTN_RECT[i][0], NE_BTN_RECT[i][1], 100, 24};
                SDL_BlitSurface(s, &src, frame, &dst);
            }
            // page arrows from sf-010 (40x180 sheet, six 30x30 rows):
            // rows 0/30 = up arrow normal/dark(hover), rows 90/120 = down
            // arrow normal/dark(hover); rows 60/150 are red-bodied variants
            // the reference does not use on this screen.
            for (int a = 0; a < 2; a++) {
                if (!spr_ne_arrow) break;
                int cell_y = a == 0 ? (ne_hover_arrow == 0 ? 120 : 90)
                                    : (ne_hover_arrow == 1 ? 30 : 0);
                SDL_Rect src{0, cell_y, 30, 30};
                SDL_Rect dst{NE_ARROW_RECT[a][0], NE_ARROW_RECT[a][1], 30, 30};
                SDL_BlitSurface(spr_ne_arrow, &src, frame, &dst);
            }
            // 50-cell reading grid: m = 10*row + col (col left->right);
            // red = selected group, blink = hover, else normal
            for (int m = 0; m < 50; m++) {
                int col = m % 10, row = m / 10;
                SDL_Surface* s = m == ne_group     ? spr_ne_kb_red
                                 : m == ne_hover_cell ? spr_ne_kb_hi
                                                      : spr_ne_kb;
                if (!s) continue;
                SDL_Rect src{col * 30, row * 30, 30, 30};
                SDL_Rect dst{NE_GRID_X + col * 30, NE_GRID_Y + row * 30, 30,
                             30};
                SDL_BlitSurface(s, &src, frame, &dst);
            }
            // name text: one crisp 20px glyph per widget cell (reference:
            // fixed cells at x 155/298, ink y 70..86) + blinking cursor
            uint32_t white = SDL_MapRGBA(frame->format, 255, 255, 255, 255);
            uint32_t yellow = SDL_MapRGBA(frame->format, 255, 220, 60, 255);
            for (int f = 0; f < 2; f++) {
                std::u32string txt = ne_field_text(f);
                for (size_t i = 0; i < txt.size(); i++)
                    draw_text(font_small, NE_NAME_X[f] + (int)i * NE_NAME_CELL,
                              NE_NAME_Y, std::u32string(1, txt[i]), white);
                if (ne_state / 2 == f && (SDL_GetTicks() / 400) % 2 == 0)
                    draw_text(font_small,
                              NE_NAME_X[f] + (int)txt.size() * NE_NAME_CELL,
                              NE_NAME_Y, utf8_to_utf32("▁"), white);
            }
            // candidate window: 16x6 bold 20px cells (widget color 0xffffff;
            // reference glyphs 18.4px wide, ink rows at 133+20k)
            for (int i = 0; i < 96; i++) {
                uint16_t c = ne_cand[i];
                if (!c) continue;
                char b[2] = {(char)(c >> 8), (char)(c & 0xff)};
                std::u32string t = cp932_to_utf32(b, 2);
                if (t.empty()) continue;
                int cx = NE_CAND_X + (i % 16) * NE_CCELL;
                int cy = NE_CAND_Y + (i / 16) * NE_CCELL + 19;
                draw_text(font_cand, cx, cy, t,
                          i == ne_hover_cand ? yellow : white);
            }
            return;
        }
        if (sel.cs_choice) {
            // CS choice screen, reverse of 0x40fd20 + the PC reference
            // capture: the question is TEXT LINE 1 of the cleared text
            // window and the options are lines 2..n — drawn verbatim with
            // their 　《…》 brackets and author padding (the padding aligns
            // the closing brackets in a column). No scrim over the CG
            // (O0.psf shows CG 238 — a black frame with the baked-in
            // 'several alternatives' label at the bottom right, faded in
            // by GI 1 while the choice is already up). No highlight until
            // input: the original starts with gfx+0xd28 = -1 and the
            // reference shows both option lines identical gray-white.
            // Layout measured on the reference (capture ×1.98): question
            // ink x 19 → origin 16 (the text margin; S1 lines carry a
            // leading 　 that pushes their ink to ~41); option ink x 53 →
            // origin 16 + the token's leading fullwidth space = 40;
            // baselines 34 / 66 / 96 (30px pitch).
            uint32_t white = SDL_MapRGBA(frame->format, 255, 255, 255, 255);
            uint32_t yellow = SDL_MapRGBA(frame->format, 255, 220, 60, 255);
            if (!sel.title.empty()) draw_text(16, 34, sel.title, white);
            for (size_t i = 0; i < sel.opts.size(); i++)
                draw_text(16, 66 + (int)i * 30, sel.opts[i],
                          (int)i == sel.sel ? yellow : white);
            return;
        }
        fill_rect_alpha({0, 0, W, H}, SDL_MapRGBA(frame->format, 0, 0, 0, 120));
        uint32_t white = SDL_MapRGBA(frame->format, 255, 255, 255, 255);
        uint32_t yellow = SDL_MapRGBA(frame->format, 255, 220, 60, 255);
        int y = 120;
        if (!sel.title.empty()) {
            int w = 0;
            for (char32_t c : sel.title) w += font.char_advance(c);
            draw_text((W - w) / 2, y, sel.title, white);
            y += font.line_height() * 2;
        }
        if (sel.name_entry) {
            std::u32string txt = utf8_to_utf32(sel.input_utf8 + "|");
            int w = 0;
            for (char32_t c : txt) w += font.char_advance(c);
            fill_rect_alpha({W / 2 - 220, y - 8, 440, font.line_height() + 16},
                            SDL_MapRGBA(frame->format, 20, 24, 40, 220));
            draw_text((W - w) / 2, y, txt, white);
            return;
        }
        for (size_t i = 0; i < sel.opts.size(); i++) {
            int w = 0;
            for (char32_t c : sel.opts[i]) w += font.char_advance(c);
            int x = (W - w) / 2;
            bool on = (int)i == sel.sel;
            draw_text(x, y, sel.opts[i], on ? yellow : white);
            if (on) draw_text(x - font.char_advance(U'▶') - 8, y, utf8_to_utf32("▶"), yellow);
            y += font.line_height() + 12;
        }
    }

    void present() {
        compose_frame();
        if (window && renderer) {
            if (!frame_tex)
                frame_tex = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888,
                                             SDL_TEXTUREACCESS_STREAMING, W, H);
            SDL_UpdateTexture(frame_tex, nullptr, frame->pixels, frame->pitch);
            SDL_RenderClear(renderer);
            SDL_RenderCopy(renderer, frame_tex, nullptr, nullptr);
            SDL_RenderPresent(renderer);
        }
    }

    // ---------------- save-system overlays (right-click menu) ---------------
    void draw_overlay() {
        if (overlay == Ov::None) return;
        fill_rect_alpha({0, 0, W, H}, 0xA0000000);   // scene behind dialogs
        if (overlay == Ov::Ctx && spr_ctx_menu) {
            // one 100x160 column of the sf-022 sheet; the selected row
            // comes from the red-purple col1 (see CTX constants)
            SDL_Rect src{0, 0, CTX_W, CTX_H};
            SDL_Rect d{CTX_X, CTX_Y, CTX_W, CTX_H};
            SDL_BlitSurface(spr_ctx_menu, &src, frame, &d);
            if (ov_sel >= 0) {
                SDL_Rect hsrc{CTX_W, ov_sel * CTX_ROW_H, CTX_W, CTX_ROW_H};
                SDL_Rect hdst{CTX_X, CTX_Y + ov_sel * CTX_ROW_H, CTX_W,
                              CTX_ROW_H};
                SDL_BlitSurface(spr_ctx_menu, &hsrc, frame, &hdst);
            }
        } else if (overlay == Ov::SlotList) {
            SDL_Surface* p = spr_slots[ov_slot_mode - 1];
            if (p) {
                SDL_Rect d{SLOT_PX, SLOT_PY, p->w, p->h};
                SDL_BlitSurface(p, nullptr, frame, &d);
                uint32_t white = SDL_MapRGBA(frame->format, 255, 255, 255, 255);
                uint32_t gray = SDL_MapRGBA(frame->format, 205, 205, 205, 255);
                for (int i = 0; i < SLOT_N; i++) {
                    // row top; draw_text takes a BASELINE (glyphs rise
                    // from it — blit_glyph draws at py+g.y0), so ink lands
                    // at y..y+14 like the baked ファイル N labels
                    int y = SLOT_PY + SLOT_ROW0 + (i * SLOT_PITCH_X100) / 100;
                    if (i == ov_sel)
                        fill_rect_alpha({SLOT_PX + 4, y - 2, p->w - 8,
                                         SLOT_PITCH_X100 / 100 + 4}, 0x50FFD070);
                    const SlotInfo& s = slot_cache[i];
                    // outlined: the panel is a busy cloud texture — plain
                    // white glyphs drown in it
                    if (!s.exists) {
                        draw_text_outlined(font_slot, SLOT_PX + 128, y + 17,
                                           U"｜データがありません｜", gray);
                    } else {
                        draw_text_outlined(font_slot, SLOT_PX + 128, y + 17,
                                           s.line, white);
                    }
                }
            }
        } else if (overlay == Ov::Confirm && spr_confirm[confirm_kind]) {
            SDL_Surface* p = spr_confirm[confirm_kind];
            SDL_Rect d{CONF_PX, CONF_PY, p->w, p->h};
            SDL_BlitSurface(p, nullptr, frame, &d);
            if (spr_btn_yes[0] && spr_btn_no[0]) {
                SDL_Rect dy{CONF_PX + 10, CONF_BY, CONF_BW, CONF_BH};
                SDL_Rect dn{CONF_PX + 130, CONF_BY, CONF_BW, CONF_BH};
                SDL_BlitSurface(spr_btn_yes[confirm_on_yes ? 1 : 0],
                                nullptr, frame, &dy);
                SDL_BlitSurface(spr_btn_no[confirm_on_yes ? 0 : 1],
                                nullptr, frame, &dn);
            }
        }
    }

    int slot_row_at(int x, int y) const {
        SDL_Surface* p = spr_slots[ov_slot_mode - 1];
        if (!p) return -1;
        if (x < SLOT_PX || x >= SLOT_PX + p->w || y < SLOT_PY ||
            y >= SLOT_PY + p->h)
            return -1;
        int r = (y - SLOT_PY - SLOT_ROW0) * 100 / SLOT_PITCH_X100;
        return (r >= 0 && r < SLOT_N) ? r : -1;
    }

    // one event while an overlay is up; may perform the pending action.
    void handle_overlay_event(const SDL_Event& e) {
        auto ctx_row = [&](int x, int y) -> int {
            if (x < CTX_X || x >= CTX_X + CTX_W || y < CTX_Y ||
                y >= CTX_Y + CTX_H)
                return -1;
            return (y - CTX_Y) / CTX_ROW_H;
        };
        if (overlay == Ov::Ctx) {
            if (e.type == SDL_MOUSEMOTION)
                ov_sel = ctx_row(e.motion.x, e.motion.y);
            if (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == 1)
                ov_sel = ctx_row(e.button.x, e.button.y);
            if (e.type == SDL_MOUSEBUTTONUP && e.button.button == 1 &&
                ov_sel >= 0 && ctx_row(e.button.x, e.button.y) == ov_sel) {
                int item = ov_sel;
                overlay = Ov::None;
                switch (item) {
                case 0: case 1: case 2: case 3:   // スクリーン/メッセージ/効果音/BGM
                    // the config screen (window type 13, sf-017) — same
                    // screen the title menu opens
                    sys_screen = 13;
                    sel.active = true;
                    sel.title.clear();
                    run_selector();
                    sys_screen = 0;
                    sel.active = false;
                    break;
                case 4:                          // セーブ
                    ov_slot_mode = 1;
                    refresh_slot_cache();
                    overlay = Ov::SlotList;
                    ov_sel = -1;
                    break;
                case 5:                          // ロード
                    ov_slot_mode = 2;
                    refresh_slot_cache();
                    overlay = Ov::SlotList;
                    ov_sel = -1;
                    break;
                case 6: {                        // ヘルプ (type 15)
                    sys_screen = 15;
                    sel.active = true;
                    sel.title.clear();
                    run_selector();
                    sys_screen = 0;
                    sel.active = false;
                    break;
                }
                case 7:                          // 終了 -> quit confirm
                    confirm_kind = 2;
                    confirm_slot = 0;
                    confirm_on_yes = false;
                    overlay = Ov::Confirm;
                    break;
                }
            }
            if (e.type == SDL_KEYDOWN) {
                SDL_Keysym k = e.key.keysym;
                if (k.sym == SDLK_UP) ov_sel = ov_sel < 0 ? CTX_N - 1 : (ov_sel + CTX_N - 1) % CTX_N;
                if (k.sym == SDLK_DOWN) ov_sel = ov_sel < 0 ? 0 : (ov_sel + 1) % CTX_N;
                if ((k.sym == SDLK_RETURN || k.sym == SDLK_KP_ENTER ||
                     k.sym == SDLK_SPACE) && ov_sel >= 0) {
                    SDL_Event fake;
                    std::memset(&fake, 0, sizeof fake);
                    fake.type = SDL_MOUSEBUTTONUP;
                    fake.button.button = 1;
                    handle_overlay_event(fake);
                }
                if (k.sym == SDLK_ESCAPE) overlay = Ov::None;
            }
            if (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == 3)
                overlay = Ov::None;   // right click closes
            return;
        }
        if (overlay == Ov::SlotList) {
            if (e.type == SDL_MOUSEMOTION) ov_sel = slot_row_at(e.motion.x, e.motion.y);
            if (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == 1)
                ov_sel = slot_row_at(e.button.x, e.button.y);
            if (e.type == SDL_MOUSEBUTTONUP && e.button.button == 1 &&
                ov_sel >= 0 && slot_row_at(e.button.x, e.button.y) == ov_sel) {
                confirm_kind = ov_slot_mode - 1;   // 0 save / 1 load
                confirm_slot = ov_sel + 1;
                confirm_on_yes = false;
                overlay = Ov::Confirm;
            }
            if (e.type == SDL_KEYDOWN) {
                SDL_Keysym k = e.key.keysym;
                if (k.sym == SDLK_UP) ov_sel = ov_sel < 0 ? SLOT_N - 1 : (ov_sel + SLOT_N - 1) % SLOT_N;
                if (k.sym == SDLK_DOWN) ov_sel = ov_sel < 0 ? 0 : (ov_sel + 1) % SLOT_N;
                if ((k.sym == SDLK_RETURN || k.sym == SDLK_KP_ENTER ||
                     k.sym == SDLK_SPACE) && ov_sel >= 0) {
                    SDL_Event fake;
                    std::memset(&fake, 0, sizeof fake);
                    fake.type = SDL_MOUSEBUTTONUP;
                    fake.button.button = 1;
                    handle_overlay_event(fake);
                }
                if (k.sym == SDLK_ESCAPE) overlay = Ov::None;
            }
            if (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == 3)
                overlay = Ov::None;
            return;
        }
        if (overlay == Ov::Confirm) {
            auto on_yes = [&](int x, int y) -> bool {
                return x >= CONF_PX + 10 && x < CONF_PX + 10 + CONF_BW &&
                       y >= CONF_BY && y < CONF_BY + CONF_BH;
            };
            if (e.type == SDL_MOUSEMOTION) confirm_on_yes = on_yes(e.motion.x, e.motion.y);
            if (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == 1)
                confirm_on_yes = on_yes(e.button.x, e.button.y);
            if (e.type == SDL_MOUSEBUTTONUP && e.button.button == 1) {
                bool yes = confirm_on_yes;
                bool inside = on_yes(e.button.x, e.button.y) ||
                              (e.button.x >= CONF_PX + 130 &&
                               e.button.x < CONF_PX + 130 + CONF_BW &&
                               e.button.y >= CONF_BY &&
                               e.button.y < CONF_BY + CONF_BH);
                if (inside) {
                    overlay = Ov::None;
                    if (yes) {
                        if (confirm_kind == 0) save_game(confirm_slot);
                        else if (confirm_kind == 1) just_loaded = load_game(confirm_slot);
                        else quit_requested = true;
                    }
                } else {
                    confirm_on_yes = false;
                }
            }
            if (e.type == SDL_KEYDOWN) {
                SDL_Keysym k = e.key.keysym;
                if (k.sym == SDLK_LEFT || k.sym == SDLK_RIGHT)
                    confirm_on_yes = !confirm_on_yes;
                if (k.sym == SDLK_RETURN || k.sym == SDLK_KP_ENTER ||
                    k.sym == SDLK_SPACE) {
                    bool yes = confirm_on_yes;
                    overlay = Ov::None;
                    if (yes) {
                        if (confirm_kind == 0) save_game(confirm_slot);
                        else if (confirm_kind == 1) just_loaded = load_game(confirm_slot);
                        else quit_requested = true;
                    }
                }
                if (k.sym == SDLK_ESCAPE) overlay = Ov::None;
            }
            return;
        }
    }

    void screenshot(const std::string& tag) {
        if (shot_dir.empty()) return;
        compose_frame();  // make sure the frame reflects current state
        char path[512];
        std::snprintf(path, sizeof path, "%s/%03d_%s.bmp",
                      shot_dir.c_str(), shots++, tag.c_str());
        SDL_SaveBMP(frame, path);
    }

    // ---------------- selector event loop (blocks until chosen) ------------
    int run_selector() {
        if (headless) return sprite_menu ? 1 : (sel.sel >= 0 ? sel.sel + 1 : 1);
        Uint32 t0 = SDL_GetTicks();
        bool late_shot = false;
        for (;;) {
            present();
            // debug hook: a second frame ~1s in (post-fade, like the
            // reference captures) when --screenshot-dir is active
            if (!late_shot && !shot_dir.empty() && SDL_GetTicks() - t0 > 1000) {
                late_shot = true;
                screenshot("choice_late");
            }
            SDL_Event e;
            while (SDL_PollEvent(&e)) {
                if (e.type == SDL_QUIT)
                    return sprite_menu ? MM_N : (sel.sel >= 0 ? sel.sel + 1 : 1);
                if (e.type == SDL_KEYDOWN && sprite_menu) {
                    // image menu: cycle the six hit rects, Enter picks
                    // (mouse-only in the original; keys are a port convenience)
                    SDL_Keysym k = e.key.keysym;
                    if (k.sym == SDLK_UP)
                        sel.sel = sel.sel < 0 ? MM_N - 1 : (sel.sel + MM_N - 1) % MM_N;
                    else if (k.sym == SDLK_DOWN)
                        sel.sel = sel.sel < 0 ? 0 : (sel.sel + 1) % MM_N;
                    else if ((k.sym == SDLK_RETURN || k.sym == SDLK_KP_ENTER ||
                              k.sym == SDLK_SPACE) && sel.sel >= 0)
                        return sel.sel + 1;
                    else if (k.sym == SDLK_ESCAPE) return MM_N;  // ゲーム終了
                    continue;
                }
                if (e.type == SDL_KEYDOWN) {
                    SDL_Keysym k = e.key.keysym;
                    if (sel.name_entry) {
                        if (k.sym == SDLK_RETURN || k.sym == SDLK_KP_ENTER) {
                            std::u32string nm = utf8_to_utf32(sel.input_utf8);
                            size_t sp = nm.find(U' ');
                            if (sp != std::u32string::npos && sp + 1 < nm.size()) {
                                // reached via Interpreter fields — set below
                            }
                            return sel.sel + 1;
                        }
                        continue;
                    }
                    if (k.sym == SDLK_UP) { sel.sel = sel.sel < 0 ? 0 : (sel.sel + (int)sel.opts.size() - 1) % (int)sel.opts.size(); }
                    else if (k.sym == SDLK_DOWN) { sel.sel = sel.sel < 0 ? 0 : (sel.sel + 1) % (int)sel.opts.size(); }
                    else if ((k.sym == SDLK_RETURN || k.sym == SDLK_KP_ENTER ||
                              k.sym == SDLK_SPACE) && sel.sel >= 0)
                        return sel.sel + 1;
                    else if (k.sym == SDLK_ESCAPE) return sel.opts.size(); // last = quit-ish
                }
                if (e.type == SDL_TEXTINPUT && sel.name_entry) {
                    sel.input_utf8 += e.text.text;
                }
                // ---- main menu: press-style hover, exactly like the
                // original (WM_MOUSEMOVE 0x4050d0 highlights only while the
                // button is held; WM_LBUTTONDOWN 0x405080 highlights the item
                // under the cursor unconditionally; WM_LBUTTONUP 0x405130
                // activates the item whose state is set).
                if (e.type == SDL_MOUSEMOTION && sprite_menu) {
                    bool inside =
                        e.motion.x >= MM_X && e.motion.x < MM_X + MM_W &&
                        e.motion.y >= MM_Y0 && e.motion.y < MM_Y0 + MM_H * MM_N;
                    sel.sel = (inside && menu_mouse_down)
                                  ? (e.motion.y - MM_Y0) / MM_H
                                  : -1;
                }
                if (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == 1 &&
                    sprite_menu) {
                    menu_mouse_down = true;
                    if (e.button.x >= MM_X && e.button.x < MM_X + MM_W &&
                        e.button.y >= MM_Y0 && e.button.y < MM_Y0 + MM_H * MM_N)
                        sel.sel = (e.button.y - MM_Y0) / MM_H;
                }
                if (e.type == SDL_MOUSEBUTTONUP && e.button.button == 1 &&
                    sprite_menu) {
                    menu_mouse_down = false;
                    if (sel.sel >= 0) return sel.sel + 1;
                }
                // ---- system screens: the 戻る button closes (types 13..15);
                // type 12 has no button — ESC closes.
                if (e.type == SDL_MOUSEMOTION && sys_screen) {
                    bool inside = e.motion.x >= SB_X && e.motion.x < SB_X + SB_W &&
                                  e.motion.y >= SB_Y && e.motion.y < SB_Y + SB_H;
                    sys_btn_on = menu_mouse_down && inside;
                }
                if (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == 1 &&
                    sys_screen) {
                    menu_mouse_down = true;
                    sys_btn_on = e.button.x >= SB_X && e.button.x < SB_X + SB_W &&
                                  e.button.y >= SB_Y && e.button.y < SB_Y + SB_H;
                }
                if (e.type == SDL_MOUSEBUTTONUP && e.button.button == 1 &&
                    sys_screen) {
                    bool was_on = sys_btn_on;
                    menu_mouse_down = false;
                    sys_btn_on = false;
                    if (was_on) return 1;
                }
                if (e.type == SDL_KEYDOWN && sys_screen) {
                    // system screens: ESC closes; the config screen also
                    // takes the settings keys (see draw_selector)
                    SDL_Keysym k = e.key.keysym;
                    if (k.sym == SDLK_ESCAPE) return 1;
                    if (sys_screen == 13) {
                        if (k.sym == SDLK_f) {
                            cfg_fullscreen = !cfg_fullscreen;
                            if (window)
                                SDL_SetWindowFullscreen(
                                    window, cfg_fullscreen
                                                ? SDL_WINDOW_FULLSCREEN_DESKTOP
                                                : 0);
                        } else if (k.sym == SDLK_m) {
                            cfg_sound = !cfg_sound;
                            if (!cfg_sound) audio.stop_bgm();
                            else if (cur_cd_track > 1) bgm_play(cur_cd_track, true);
                        } else if (k.sym >= SDLK_1 && k.sym <= SDLK_4) {
                            cfg_speed = k.sym - SDLK_1;
                        }
                    }
                    continue;
                }
                // ---- name entry (CTextWindow): press-style hover like
                // the rest (0x40d284/0x40d301 read the [+0xe0] flag);
                // release activates the hovered element.
                if (e.type == SDL_MOUSEMOTION && name_ui) {
                    int x = e.motion.x, y = e.motion.y;
                    bool held = menu_mouse_down;
                    auto btn = [&](int i) {
                        return held && x >= NE_BTN_RECT[i][0] &&
                               x < NE_BTN_RECT[i][2] && y >= NE_BTN_RECT[i][1] &&
                               y < NE_BTN_RECT[i][3];
                    };
                    ne_hover_btn = -1;
                    for (int i = 0; i < 7; i++)
                        if (btn(i)) ne_hover_btn = i;
                    ne_hover_arrow =
                        (held && x >= 18 && x < 48 && y >= NE_ARROW_RECT[0][1] &&
                         y < NE_ARROW_RECT[0][3])
                            ? 0
                        : (held && x >= 18 && x < 48 &&
                               y >= NE_ARROW_RECT[1][1] &&
                               y < NE_ARROW_RECT[1][3])
                            ? 1
                            : -1;
                    ne_hover_cell =
                        (held && x >= NE_GRID_X &&
                         x < NE_GRID_X + 10 * NE_CELL && y >= NE_GRID_Y &&
                         y < NE_GRID_Y + 5 * NE_CELL)
                            ? (y - NE_GRID_Y) / NE_CELL * 10 +
                                  (x - NE_GRID_X) / NE_CELL
                            : -1;
                    ne_hover_cand =
                        (held && x >= NE_CAND_X &&
                         x < NE_CAND_X + 16 * NE_CCELL && y >= NE_CAND_Y &&
                         y < NE_CAND_Y + 6 * NE_CCELL)
                            ? (y - NE_CAND_Y) / NE_CCELL * 16 +
                                  (x - NE_CAND_X) / NE_CCELL
                            : -1;
                }
                if (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == 1 &&
                    name_ui) {
                    menu_mouse_down = true;
                    int x = e.button.x, y = e.button.y;
                    ne_hover_btn = ne_hover_arrow = ne_hover_cell =
                        ne_hover_cand = -1;
                    for (int i = 0; i < 7; i++)
                        if (x >= NE_BTN_RECT[i][0] && x < NE_BTN_RECT[i][2] &&
                            y >= NE_BTN_RECT[i][1] && y < NE_BTN_RECT[i][3])
                            ne_hover_btn = i;
                    if (x >= 18 && x < 48) {
                        if (y >= NE_ARROW_RECT[0][1] && y < NE_ARROW_RECT[0][3])
                            ne_hover_arrow = 0;
                        if (y >= NE_ARROW_RECT[1][1] && y < NE_ARROW_RECT[1][3])
                            ne_hover_arrow = 1;
                    }
                    if (x >= NE_GRID_X && x < NE_GRID_X + 10 * NE_CELL &&
                        y >= NE_GRID_Y && y < NE_GRID_Y + 5 * NE_CELL)
                        ne_hover_cell = (y - NE_GRID_Y) / NE_CELL * 10 +
                                        (x - NE_GRID_X) / NE_CELL;
                    if (x >= NE_CAND_X && x < NE_CAND_X + 16 * NE_CCELL &&
                        y >= NE_CAND_Y && y < NE_CAND_Y + 6 * NE_CCELL)
                        ne_hover_cand = (y - NE_CAND_Y) / NE_CCELL * 16 +
                                        (x - NE_CAND_X) / NE_CCELL;
                }
                if (e.type == SDL_MOUSEBUTTONUP && e.button.button == 1 &&
                    name_ui) {
                    int b = ne_hover_btn, cell = ne_hover_cell,
                        cand = ne_hover_cand, arr = ne_hover_arrow;
                    menu_mouse_down = false;
                    ne_hover_btn = ne_hover_arrow = -1;
                    // hovers stay for the candidate/grid to pick the char
                    ne_hover_cell = ne_hover_cand = -1;
                    if (b == 0 || b == 1 || b == 2 || b == 3) {
                        ne_mode = b;              // 平仮名/片仮名/英数字/漢字
                        ne_scroll = 0;
                        ne_build_page();
                    } else if (b == 4) {
                        // 後退: delete the last entered char (0x40d48e)
                        if (ne_state > 0) {
                            ne_state--;
                            ne_buf[ne_state / 2][ne_state % 2] = 0;
                        }
                    } else if (b == 5) {
                        ne_reset_default();        // 取消
                    } else if (b == 6) {
                        // 決定: both fields must be non-empty (0x40d598
                        // refuses when a length is 0)
                        if (ne_buf[0][0] && ne_buf[1][0]) return 1;
                    } else if (arr == 0) {
                        ne_scroll += 96;           // next page (0x40d3e0)
                        ne_build_page();
                    } else if (arr == 1) {
                        ne_scroll -= 96;           // prev page (0x40d407)
                        ne_build_page();
                    } else if (cell >= 0) {
                        // reading cell -> group page (0x40d6c9):
                        // group = row + 5*(9-col) in gojuon order
                        int group = cell / 10 + 5 * (9 - cell % 10);
                        if (nd::GROUP_OFF[group] != nd::GROUP_OFF[group + 1]) {
                            ne_group = cell;
                            ne_scroll = nd::GROUP_OFF[group];
                            ne_build_page();
                        }
                    } else if (cand >= 0 && ne_cand[cand] && ne_state < 4) {
                        ne_buf[ne_state / 2][ne_state % 2] = ne_cand[cand];
                        ne_state++;
                    }
                    continue;
                }
                if (e.type == SDL_KEYDOWN && name_ui) {
                    SDL_Keycode k = e.key.keysym.sym;
                    // port convenience: Enter = 決定, ESC = confirm default
                    if ((k == SDLK_RETURN || k == SDLK_KP_ENTER) &&
                        ne_buf[0][0] && ne_buf[1][0])
                        return 1;
                    if (k == SDLK_ESCAPE) return 1;
                    if (k == SDLK_BACKSPACE && ne_state > 0) {
                        ne_state--;
                        ne_buf[ne_state / 2][ne_state % 2] = 0;
                    }
                    continue;
                }
                if (e.type == SDL_MOUSEMOTION && !sel.opts.empty() && sel.cs_choice) {
                    // choice rows: option i occupies y 42+30i .. 72+30i
                    // (baselines 66+30i, 24px glyphs), x from the margin on
                    int idx = (e.motion.y - 42) / 30;
                    sel.sel = (e.motion.y >= 42 && idx >= 0 &&
                               idx < (int)sel.opts.size() && e.motion.x >= 16 &&
                               e.motion.x < 624)
                                  ? idx : -1;
                }
                if (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == 1 &&
                    !sel.opts.empty() && sel.cs_choice) {
                    int idx = (e.button.y - 42) / 30;
                    if (e.button.y >= 42 && idx >= 0 && idx < (int)sel.opts.size() &&
                        e.button.x >= 16 && e.button.x < 624)
                        return idx + 1;
                }
                if (e.type == SDL_MOUSEMOTION && !sel.opts.empty() && !sel.cs_choice) {
                    int line_h = font.line_height() + 12;
                    int my = e.motion.y;
                    int y0 = 120 + font.line_height() * 2;
                    int idx = (my - y0 + line_h - 1) / line_h;
                    if (idx >= 0 && idx < (int)sel.opts.size()) sel.sel = idx;
                }
                if (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == 1 &&
                    !sel.opts.empty() && !sel.cs_choice) {
                    int line_h = font.line_height() + 12;
                    int my = e.button.y;
                    int y0 = 120 + font.line_height() * 2;
                    int idx = (my - y0 + line_h - 1) / line_h;
                    if (idx >= 0 && idx < (int)sel.opts.size()) return idx + 1;
                }
            }
            SDL_Delay(16);
        }
    }
};

// ----------------------------------------------------------------------------
// Directory of the running executable (with trailing slash), "" if unknown.
static std::string exe_dir() {
    char* base = SDL_GetBasePath();
    if (!base) return "";
    std::string s = base;
    SDL_free(base);
    return s;
}

static bool find_font(const std::string& arg, std::string& out) {
    // Original Fgos.exe draws text with "ＭＳ 明朝" (MS Mincho) via
    // CreateFontIndirectA + TextOutA (string table @0x1e960, CFontText class).
    // IPA Mincho is the closest freely redistributable stand-in and is bundled
    // in engine/assets. The bundle is located relative to the *executable*
    // first (cmake puts the binary in build/ while assets stay in
    // engine/assets/), then relative to the CWD, then via common system font
    // paths (.ttc works — Font::load picks face index 0, the JP one in Noto).
    // NotoSansSC is deliberately absent: it silently renders Chinese glyph
    // variants; pass --font to use it explicitly if ever needed.
    const std::string exed = exe_dir();
    const std::string candidates[] = {
        exed + "assets/ipam.ttf",                    // exe in engine/
        exed + "../engine/assets/ipam.ttf",          // exe in build/ (cmake)
        exed + "../assets/ipam.ttf",                 // exe in a sibling dir
        "assets/ipam.ttf",                           // CWD = engine/
        "engine/assets/ipam.ttf",                    // CWD = repo root
        "/usr/share/fonts/opentype/ipafont-mincho/ipam.ttf",
        "/usr/share/fonts/truetype/fonts-japanese-mincho.ttf",
        "/usr/share/fonts/opentype/noto/NotoSerifCJK-Regular.ttc",  // Debian fonts-noto-cjk
        "/usr/share/fonts/noto-cjk/NotoSerifCJK-Regular.ttc",       // Arch noto-fonts-cjk
        "/usr/share/fonts/opentype/ipafont-gothic/ipag.ttf",        // gothic: style mismatch
        "/usr/share/fonts/truetype/fonts-japanese-gothic.ttf",
        "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/opentype/unifont/unifont_jp.otf",
        "/System/Library/Fonts/HiraginoSans-W3.ttc",
        "C:/Windows/Fonts/msmincho.ttc",             // the real ＭＳ 明朝 on Windows
        "C:/Windows/Fonts/msgothic.ttc",
    };
    if (!arg.empty() && file_exists(arg)) { out = arg; return true; }
    const char* env = std::getenv("FGOS_FONT");
    if (env && file_exists(env)) { out = env; return true; }
    for (const auto& c : candidates)
        if (!c.empty() && file_exists(c)) { out = c; return true; }
    return false;
}

static bool find_gothic_font(std::string& out) {
    // The name-entry candidate table uses a sans (gothic) face in the PC
    // reference — uniform ~2px strokes, unlike the serif mincho elsewhere.
    // IPA Gothic is bundled in engine/assets like ipam.ttf.
    const std::string exed = exe_dir();
    const std::string candidates[] = {
        exed + "assets/ipag.ttf",
        exed + "../engine/assets/ipag.ttf",
        exed + "../assets/ipag.ttf",
        "assets/ipag.ttf",
        "engine/assets/ipag.ttf",
        "/usr/share/fonts/opentype/ipafont-gothic/ipag.ttf",
        "/usr/share/fonts/truetype/fonts-japanese-gothic.ttf",
        "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc",
        "C:/Windows/Fonts/msgothic.ttc",
    };
    const char* env = std::getenv("FGOS_FONT_GOTHIC");
    if (env && file_exists(env)) { out = env; return true; }
    for (const auto& c : candidates)
        if (file_exists(c)) { out = c; return true; }
    return false;
}

int main(int argc, char** argv) {
    std::string game_dir = "SadisticMedicine", font_arg, shot_dir, surname_arg, given_arg;
    std::string entry_arg = "start", dialect_arg = "auto", enc_arg = "auto";
    int headless_clicks = 0, scale = 1, delay_ms = 0, menu_choice = 0;
    int load_slot = 0;
    bool savetest = false;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
        if (a == "--gamedir") game_dir = next();
        else if (a == "--font") font_arg = next();
        else if (a == "--headless") headless_clicks = std::atoi(next().c_str());
        else if (a == "--scale") scale = std::max(1, std::atoi(next().c_str()));
        else if (a == "--screenshot-dir") shot_dir = next();
        else if (a == "--surname") surname_arg = next();
        else if (a == "--given") given_arg = next();
        else if (a == "--delay") delay_ms = std::atoi(next().c_str());
        else if (a == "--entry") entry_arg = next();
        else if (a == "--menu-choice") menu_choice = std::atoi(next().c_str());
        else if (a == "--dialect") dialect_arg = next();   // auto|fgos|cc
        else if (a == "--encoding") enc_arg = next();      // auto|cp932|cp1251
        else if (a == "--load-slot") load_slot = std::atoi(next().c_str());
        else if (a == "--savetest") savetest = true;
        else if (a == "--help") {
            std::printf("fgos [--gamedir DIR] [--entry NAME] [--dialect auto|fgos|cc] "
                        "[--encoding auto|cp932|cp1251] [--font TTF] [--headless N] "
                        "[--scale N] [--screenshot-dir DIR] [--surname X] [--given Y] [--delay ms] "
                        "[--menu-choice 1-6] [--load-slot N] [--savetest]\n"
                        "  --menu-choice: headless only — first main-menu pick\n"
                        "  (2=load 3=omake 4=config 5=help) to smoke-test screens\n"
                        "  --load-slot N: load ./System/GAMEn.sav right after boot\n"
                        "  --savetest: headless only — save/load roundtrip check\n");
            return 0;
        }
    }
    Dialect dialect = Dialect::Auto;
    if (dialect_arg == "fgos") dialect = Dialect::FGOS;
    else if (dialect_arg == "cc") dialect = Dialect::CC;
    Enc enc = Enc::Auto;
    if (enc_arg == "cp932") enc = Enc::CP932;
    else if (enc_arg == "cp1251") enc = Enc::CP1251;

    GameHost host;
    host.game_dir = game_dir;
    host.headless = headless_clicks > 0;
    host.menu_choice = menu_choice;
    host.autoplay_delay_ms = delay_ms;
    host.shot_dir = shot_dir.empty() ? (host.headless ? "shots" : "") : shot_dir;
    if (!host.shot_dir.empty()) {
        std::string cmd = "mkdir -p '" + host.shot_dir + "'";
        if (system(cmd.c_str()) != 0) { /* ignore */ }
    }

    std::string font_path;
    if (!find_font(font_arg, font_path)) {
        std::fprintf(stderr,
                     "fgos: no usable TTF font found\n"
                     "fgos: expected engine/assets/ipam.ttf next to the binary (exe dir/build/..),\n"
                     "fgos: a system JP font (IPA Mincho/Noto CJK), or pass --font TTF / set FGOS_FONT\n");
        return 2;
    }
    // 24px cells (the original's ＭＳ明朝 metrics: the reference's choice
    // options span exactly 24 fullwidth cells — 24 cells × 24px = 576,
    // measured 575±3 on the capture; at 23px the column metrics drift a
    // full cell over the line) with the 30px line pitch the original's
    // text window uses (choice lines measured at a 30px pitch).
    if (!host.font.load(font_path, 24.0f, 30)) {
        std::fprintf(stderr, "fgos: cannot load font %s\n", font_path.c_str());
        return 2;
    }
    std::printf("fgos: font %s @ %.0fpx (line %d)\n",
                font_path.c_str(), host.font.size(), host.font.line_height());

    // SDL init
    if (host.headless) SDL_SetHint(SDL_HINT_VIDEODRIVER, "dummy");
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO) != 0) {
        std::fprintf(stderr, "fgos: SDL_Init: %s\n", SDL_GetError());
        return 1;
    }
    host.frame = SDL_CreateRGBSurfaceWithFormat(0, W, H, 32, SDL_PIXELFORMAT_ARGB8888);
    if (!host.headless) {
        host.window = SDL_CreateWindow("FGOS — Sadistic Medicine",
                                       SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                       W * scale, H * scale, SDL_WINDOW_RESIZABLE);
        host.renderer = SDL_CreateRenderer(host.window, -1,
                                           SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
        if (!host.renderer)
            host.renderer = SDL_CreateRenderer(host.window, -1, SDL_RENDERER_SOFTWARE);
        // logical 640x480: render scale + mouse coords stay in game space
        // (the toolbar hit-test and the selector need unscaled coordinates)
        if (host.renderer) SDL_RenderSetLogicalSize(host.renderer, W, H);
    }

    // game data (event.fgf is an FGOS asset; CC graphics live in PackPlus
    // archives that are not unpacked yet — missing fgf is not fatal there)
    bool cc_mode = dialect == Dialect::CC;
    if (dialect == Dialect::Auto) {   // same sniff as Interpreter::boot
        DirIndex probe;
        probe.scan(game_dir + "/script");
        for (auto& kv : probe.entries())
            if (ends_with_ci(kv.first, ".dsf")) { cc_mode = true; break; }
    }
    std::string fgf16 = game_dir + "/16Bit/event.fgf";
    std::string fgf8 = game_dir + "/8Bit/event.fgf";
    if (!host.event_fgf.open(file_exists(fgf16) ? fgf16 : fgf8)) {
        if (cc_mode)
            std::printf("fgos: no event.fgf (CC mode: graphics via .pd archives — not unpacked)\n");
        else {
            std::fprintf(stderr, "fgos: cannot open event.fgf in %s\n", game_dir.c_str());
            return 1;
        }
    }
    std::string sys16 = game_dir + "/16Bit/system.fgf";
    std::string sys8 = game_dir + "/8Bit/system.fgf";
    if (host.system_fgf.open(file_exists(sys16) ? sys16 : sys8))
        host.load_ui_sprites();
    else
        std::printf("fgos: system.fgf not found (no click indicator)\n");
    // save/load/quit confirm archives (svf-/lf-/qf- sprites)
    {
        struct { FGFArchive* arc; const char* name; } conf_arch[3] = {
            {&host.save_fgf, "save"}, {&host.load_fgf, "load"},
            {&host.quit_fgf, "quit"}};
        for (auto& ca : conf_arch) {
            std::string p16 = game_dir + "/16Bit/" + ca.name + ".fgf";
            std::string p8 = game_dir + "/8Bit/" + ca.name + ".fgf";
            ca.arc->open(file_exists(p16) ? p16 : p8);
        }
        if (host.save_fgf.entries().size()) host.load_confirm_sprites();
    }
    host.sound_dir.scan(game_dir + "/Sound");
    host.cdda_dir.scan(game_dir + "/CDDA");
    host.se_dir.scan(game_dir + "/se");   // CC: unpacked se.pd (121 ogg)
    std::printf("fgos: event.fgf: %zu entries, sound: %zu files, cdda: %zu tracks, cc-se: %zu\n",
                host.event_fgf.entries().size(), host.sound_dir.entries().size(),
                host.cdda_dir.entries().size(), host.se_dir.entries().size());
    host.audio.init();

    Interpreter interp(host);
    host.interp = &interp;   // name entry (WM 6) commits &姓&/&名& directly
    // field glyphs: heavy pixel mincho per the reference (~2.6px strokes —
    // MS Mincho embedded bitmaps; IPA Mincho needs the low snap threshold
    // to reach that weight, rast_test4 sweep + vlm_namefont check)
    host.font_small.load(font_path, 18.0f, 20, Font::RENDER_CRISP, 70);
    {   // candidate table: gothic (the reference uses a sans face there);
        // fall back to the mincho font in crisp mode if no gothic is found
        std::string gothic;
        if (!find_gothic_font(gothic)) gothic = font_path;
        if (!host.font_cand.load(gothic, 18.0f, 20, Font::RENDER_CRISP))
            host.font_cand.load(font_path, 18.0f, 20, Font::RENDER_CRISP);
        // save-slot data: same face, antialiased
        if (!host.font_slot.load(gothic, 18.0f, 20, Font::RENDER_AA))
            host.font_slot.load(font_path, 18.0f, 20, Font::RENDER_AA);
    }
    if (!surname_arg.empty()) interp.surname = utf8_to_utf32(surname_arg);
    if (!given_arg.empty()) interp.given_name = utf8_to_utf32(given_arg);
    if (!interp.boot(game_dir, entry_arg, dialect, enc)) {
        std::fprintf(stderr, "fgos: cannot load entry script '%s' from %s\n",
                     entry_arg.c_str(), game_dir.c_str());
        return 1;
    }
    std::printf("fgos: dialect: %s (entry %s, encoding %s)\n",
                interp.dialect() == Dialect::CC ? "Cross Channel" : "FGOS",
                interp.current_file().c_str(), enc_arg.c_str());
    host.show_toolbar = interp.dialect() != Dialect::CC;   // FGOS-only UI

    // persistent script variables (SYSTEM.SAV); headless runs stay pure so
    // the regression is deterministic
    if (!host.headless) host.restore_system_sav();
    if (load_slot > 0) host.load_game(load_slot);

    // ---- headless: save/load roundtrip self-check ----
    if (savetest && host.headless) {
        // run to the first text wait, save slot 99 (test slot), wipe the
        // page, load it back and verify the state
        StepResult r = StepResult::Continue;
        while (r == StepResult::Continue) r = interp.step();
        bool ok = r == StepResult::WaitClick;
        std::string script = interp.current_file();
        int node = interp.node_index();
        size_t lines = host.nvl.size();
        std::u32string first_line =
            host.nvl.empty() ? std::u32string() : host.nvl[0].text;
        host.save_game(99);
        host.nvl.clear();
        ok = ok && host.load_game(99) && host.nvl.size() == lines &&
             (host.nvl.empty() || host.nvl[0].text == first_line) &&
             interp.current_file() == script && interp.node_index() == node;
        std::remove(host.sav_path("GAME99.sav").c_str());
        std::printf("SAVTEST %s: %s node %d, %zu page lines\n",
                    ok ? "PASS" : "FAIL", script.c_str(), node, lines);
        return ok ? 0 : 1;
    }

    // ---- main loop ----
    if (host.headless) {
        host.sel.active = false;
        // debug aid: capture the save-system overlays (context menu, slot
        // list, confirm) at the first wait, like FGOS_FADE_SHOTS
        bool ov_shots = getenv("FGOS_OVERLAY_SHOTS") != nullptr;
        int clicks = 0;
        StepResult r = StepResult::Continue;
        while (clicks < headless_clicks && interp.steps_done < headless_clicks * 40) {
            r = interp.step();
            if (r == StepResult::Ended) break;
            if (r == StepResult::WaitClick) {
                host.waiting_click = true;   // indicator visible in shots
                host.wait_page_end = interp.wait_page_end();
                if (ov_shots && clicks == 0) {
                    host.overlay = GameHost::Ov::Ctx;
                    host.ov_sel = 4;             // hover セーブ
                    host.screenshot("ov_menu");
                    host.ov_slot_mode = 1;
                    host.refresh_slot_cache();
                    host.overlay = GameHost::Ov::SlotList;
                    host.ov_sel = 0;
                    host.screenshot("ov_slots");
                    host.confirm_kind = 0;
                    host.confirm_slot = 1;
                    host.overlay = GameHost::Ov::Confirm;
                    host.screenshot("ov_confirm");
                    host.overlay = GameHost::Ov::None;
                }
                if (clicks == 0) host.screenshot("first_text");
                else if (clicks < 12) host.screenshot("wait");  // NVL accumulation sequence
                clicks++;
                if (host.autoplay_delay_ms) SDL_Delay(host.autoplay_delay_ms);
            } else {
                host.waiting_click = false;
            }
        }
        host.present();
        host.screenshot("final");
        std::printf("fgos: headless run done: %d steps, %d clicks, files visited: %zu\n",
                    interp.steps_done, clicks, interp.trace_files.size());
        for (auto& f : interp.trace_files)
            if (f != interp.trace_files.back()) std::printf("  -> %s\n", f.c_str());
        return 0;
    }

    StepResult r = StepResult::Continue;
    for (;;) {
        if (r == StepResult::Ended) break;
        if (r == StepResult::Continue) {
            host.waiting_click = false;
            r = interp.step();
            continue;
        }
        // WaitClick: render and pump until click. If a GI-1 fade is still
        // running, the original's window is input-disabled for it (state 6
        // -> EnableWindow(hwnd,0), restored at the state-9 finish): hold
        // the wait WITHOUT the click indicator and swallow input while
        // compose_frame advances the fade — the text line is already on
        // screen by then (the executor never paused on GI).
        bool mid_shot = false;
        int last_tick_shot = -1;
        bool every_tick = getenv("FGOS_FADE_SHOTS") != nullptr;
        while (host.cg_fade_active) {
            host.waiting_click = false;   // no CLICK indicator mid-fade
            host.present();
            // verification aid: one capture at the halfway tick (only with
            // --shots, like every other screenshot); FGOS_FADE_SHOTS=1
            // captures every tick instead (dark CGs barely change past
            // tick ~5 — the clamp only bites channels above 16*tick)
            int tick = (int)(SDL_GetTicks() - host.cg_fade_start)
                       / GameHost::FADE_TICK_MS;
            if ((!mid_shot && tick >= GameHost::FADE_TICKS / 2) ||
                (every_tick && tick > last_tick_shot)) {
                char tag[16];
                if (every_tick) std::snprintf(tag, sizeof tag, "fade_t%d", tick);
                else std::snprintf(tag, sizeof tag, "fade_mid");
                host.screenshot(tag);
                if (tick >= GameHost::FADE_TICKS / 2) mid_shot = true;
                last_tick_shot = tick;
            }
            SDL_Event e;
            while (SDL_PollEvent(&e)) {
                if (e.type == SDL_QUIT) { host.persist_system_sav(); return 0; }
                if (e.type == SDL_KEYDOWN && e.key.keysym.sym == SDLK_ESCAPE) {
                    host.persist_system_sav();
                    return 0;
                }
            }
            SDL_Delay(10);
        }
        host.waiting_click = true;
        host.wait_page_end = interp.wait_page_end();
        host.ctx_allowed = !host.sel.active;   // reading wait: menu available
        if (host.auto_mode && host.auto_wait_start == 0)
            host.auto_wait_start = SDL_GetTicks();
        host.present();
        // auto-advance delay follows the message-speed setting
        static const int ADV_MS[4] = {2000, 1200, 700, 300};
        bool advanced = host.auto_mode &&
                        SDL_GetTicks() - host.auto_wait_start >
                            (unsigned)ADV_MS[host.cfg_speed];
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_QUIT) { host.persist_system_sav(); return 0; }
            // ---- save-system overlays own all input while open ----
            if (host.overlay != GameHost::Ov::None) {
                host.handle_overlay_event(e);
                if (host.quit_requested) {
                    host.persist_system_sav();
                    return 0;
                }
                continue;
            }
            if (e.type == SDL_KEYDOWN) {
                SDL_Keysym k = e.key.keysym;
                if (k.sym == SDLK_ESCAPE) {
                    if (host.ctx_allowed) {
                        // ESC at a reading wait: open the right-click menu
                        host.overlay = GameHost::Ov::Ctx;
                        host.ov_sel = -1;
                        continue;
                    }
                    host.persist_system_sav();
                    return 0;
                }
                if (k.sym == SDLK_RETURN || k.sym == SDLK_SPACE || k.sym == SDLK_KP_ENTER)
                    advanced = true;
            }
            if (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == 3 &&
                host.ctx_allowed) {
                // right click while reading: context menu (sf-022)
                host.overlay = GameHost::Ov::Ctx;
                host.ov_sel = -1;
                continue;
            }
            if (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == 1) {
                int btn = host.toolbar_button_at(e.button.x, e.button.y);
                if (btn >= 0) host.tb_pressed[btn] = true;
                else advanced = true;
            }
            if (e.type == SDL_MOUSEBUTTONUP && e.button.button == 1) {
                int btn = host.toolbar_button_at(e.button.x, e.button.y);
                if (btn >= 0 && host.tb_pressed[btn]) {
                    // fire only if still released inside the same button,
                    // like the original hit-test (states []510 + rects)
                    host.tb_pressed[btn] = false;
                    switch (btn) {
                    case 0:  // << quickload: the original reads slot 0
                             // (./SYSTEM/GAME0.sav — a no-op without it)
                        if (!host.load_game(0))
                            host.log("toolbar: quickload — no ./System/GAME0.sav");
                        else
                            host.just_loaded = true;
                        break;
                    case 1:  // < advance
                        advanced = true;
                        break;
                    case 2:  // <> auto mode
                        host.auto_mode = !host.auto_mode;
                        host.log(host.auto_mode
                                     ? "toolbar: auto mode ON"
                                     : "toolbar: auto mode OFF");
                        break;
                    case 3:  // x hide/show the text window (view the CG)
                        host.text_hidden = !host.text_hidden;
                        break;
                    }
                } else {
                    for (int i = 0; i < 4; i++) host.tb_pressed[i] = false;
                }
            }
        }
        if (host.just_loaded) {
            // a load happened mid-wait: the restored page is already on
            // screen — stay at the WaitClick, do not step the interpreter
            host.just_loaded = false;
            host.auto_wait_start = 0;
        } else if (advanced) {
            host.auto_wait_start = 0;
            r = interp.step();
        } else {
            SDL_Delay(10);
        }
    }
    host.present();
    std::printf("fgos: script chain ended (%s), %d steps\n",
                interp.current_file().c_str(), interp.steps_done);
    host.persist_system_sav();
    return 0;
}
