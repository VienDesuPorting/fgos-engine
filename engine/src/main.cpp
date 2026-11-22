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
#include <SDL.h>
#include <cstring>
#include <cstdio>
#include <vector>
#include <string>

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
static const int NVL_DIM_ALPHA = 102;  // 40% toward (0,0,10)

struct GameHost : Host {
    // --- environment ---
    std::string game_dir;
    DirIndex sound_dir;        // Sound/*.wav  (SE, 22050 mono)
    DirIndex cdda_dir;         // CDDA/trackNN.wav (CD-DA BGM ripped from disc)
    DirIndex se_dir;           // se/*.ogg (CC: unpacked se.pd, 44100 Vorbis)
    FGFArchive event_fgf;      // 16Bit/event.fgf preferred
    FGFArchive system_fgf;     // 16Bit/system.fgf — UI sprites (sf-001/002)
    Audio audio;
    Font font;
    Font font_small;   // 18px bold mincho: name-entry field glyphs
    Font font_cand;    // 18px crisp gothic: name-entry candidate table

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
        if (n <= 1) { audio.stop_bgm(); return; }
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
        if (n < 0) return;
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
        // system.fgf bitmaps in the original; skeleton shows numbered options.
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
        sel.active = true;
        sel.title = q;
        sel.opts = opts;
        sel.sel = 0;
        if (!headless && !shot_dir.empty() && shots < 40) screenshot("choice");
        int r = run_selector();
        sel.active = false;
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
            SDL_Rect dst{0, 0, W, H};
            SDL_BlitScaled(bg, nullptr, frame, &dst);
        }
        if (!nvl.empty() && !text_hidden) draw_nvl();
        if (sel.active) draw_selector();
        // No toolbar over the main menu / system screens: the original title
        // capture has none (the toolbar setting is chosen by WM 11 *after*
        // the menu).
        if (show_toolbar && !sprite_menu && !sys_screen && !name_ui)
            draw_toolbar();   // topmost, like the child window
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

    void draw_text_outlined(int x, int y, const std::u32string& s, uint32_t color) {
        // 1px dark outline (4 passes) + fill — the PC reference text is white
        // with a thin dark border so it stays readable on bright CGs
        uint32_t dark = SDL_MapRGBA(frame->format, 16, 16, 24, 255);
        for (int dy = -1; dy <= 1; dy++)
            for (int dx = -1; dx <= 1; dx++)
                if (dx || dy) draw_text_raw(x + dx, y + dy, s, dark);
        draw_text_raw(x, y, s, color);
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
        // full-screen dim (the original dims the CG ~40% toward near-black
        // while the NVL window holds text)
        fill_rect_alpha({0, 0, W, H}, SDL_MapRGBA(frame->format, 0, 0, 10, NVL_DIM_ALPHA));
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
            // name text: one bold 20px glyph per widget cell (reference:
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
        if (headless) return sprite_menu ? 1 : sel.sel + 1;
        for (;;) {
            present();
            SDL_Event e;
            while (SDL_PollEvent(&e)) {
                if (e.type == SDL_QUIT) return sprite_menu ? MM_N : sel.sel + 1;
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
                    if (k.sym == SDLK_UP) { sel.sel = (sel.sel + (int)sel.opts.size() - 1) % (int)sel.opts.size(); }
                    else if (k.sym == SDLK_DOWN) { sel.sel = (sel.sel + 1) % (int)sel.opts.size(); }
                    else if (k.sym == SDLK_RETURN || k.sym == SDLK_KP_ENTER || k.sym == SDLK_SPACE)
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
                    // system screens: ESC closes, no other key actions
                    if (e.key.keysym.sym == SDLK_ESCAPE) return 1;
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
                if (e.type == SDL_MOUSEMOTION && !sel.opts.empty()) {
                    int line_h = font.line_height() + 12;
                    int my = e.motion.y;
                    int y0 = 120 + font.line_height() * 2;
                    int idx = (my - y0 + line_h - 1) / line_h;
                    if (idx >= 0 && idx < (int)sel.opts.size()) sel.sel = idx;
                }
                if (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == 1 && !sel.opts.empty()) {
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
        else if (a == "--help") {
            std::printf("fgos [--gamedir DIR] [--entry NAME] [--dialect auto|fgos|cc] "
                        "[--encoding auto|cp932|cp1251] [--font TTF] [--headless N] "
                        "[--scale N] [--screenshot-dir DIR] [--surname X] [--given Y] [--delay ms] "
                        "[--menu-choice 1-6]\n"
                        "  --menu-choice: headless only — first main-menu pick\n"
                        "  (2=load 3=omake 4=config 5=help) to smoke-test screens\n");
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
    if (!host.font.load(font_path, 23.0f, 30)) {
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
        host.window = SDL_CreateWindow("FGOS — Sadistic Medicine (skeleton)",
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
    host.sound_dir.scan(game_dir + "/Sound");
    host.cdda_dir.scan(game_dir + "/CDDA");
    host.se_dir.scan(game_dir + "/se");   // CC: unpacked se.pd (121 ogg)
    std::printf("fgos: event.fgf: %zu entries, sound: %zu files, cdda: %zu tracks, cc-se: %zu\n",
                host.event_fgf.entries().size(), host.sound_dir.entries().size(),
                host.cdda_dir.entries().size(), host.se_dir.entries().size());
    host.audio.init();

    Interpreter interp(host);
    host.interp = &interp;   // name entry (WM 6) commits &姓&/&名& directly
    host.font_small.load(font_path, 18.0f, 20, Font::RENDER_BOLD);  // name entry
    {   // candidate table: gothic (the reference uses a sans face there);
        // fall back to the mincho font in crisp mode if no gothic is found
        std::string gothic;
        if (!find_gothic_font(gothic)) gothic = font_path;
        if (!host.font_cand.load(gothic, 18.0f, 20, Font::RENDER_CRISP))
            host.font_cand.load(font_path, 18.0f, 20, Font::RENDER_CRISP);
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

    // ---- main loop ----
    if (host.headless) {
        host.sel.active = false;
        int clicks = 0;
        StepResult r = StepResult::Continue;
        while (clicks < headless_clicks && interp.steps_done < headless_clicks * 40) {
            r = interp.step();
            if (r == StepResult::Ended) break;
            if (r == StepResult::WaitClick) {
                host.waiting_click = true;   // indicator visible in shots
                host.wait_page_end = interp.wait_page_end();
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
        // WaitClick: render and pump until click
        host.waiting_click = true;
        host.wait_page_end = interp.wait_page_end();
        if (host.auto_mode && host.auto_wait_start == 0)
            host.auto_wait_start = SDL_GetTicks();
        host.present();
        bool advanced = host.auto_mode &&
                        SDL_GetTicks() - host.auto_wait_start > 1200;
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_QUIT) { return 0; }
            if (e.type == SDL_KEYDOWN) {
                SDL_Keysym k = e.key.keysym;
                if (k.sym == SDLK_ESCAPE) return 0;
                if (k.sym == SDLK_RETURN || k.sym == SDLK_SPACE || k.sym == SDLK_KP_ENTER)
                    advanced = true;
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
                    case 0:  // << quickload (no save system yet: the original
                             // is a no-op without ./system/game0.sav too)
                        host.log("toolbar: quickload — no ./system/game0.sav "
                                 "(save/load: roadmap)");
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
        if (advanced) {
            host.auto_wait_start = 0;
            r = interp.step();
        } else {
            SDL_Delay(10);
        }
    }
    host.present();
    std::printf("fgos: script chain ended (%s), %d steps\n",
                interp.current_file().c_str(), interp.steps_done);
    return 0;
}
