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
#include "movie.h"
#include "util.h"
#include "cp932.h"
#include "name_dict.h"
#include "sav.h"
#include <SDL.h>
#if defined(__has_include)
#  if __has_include(<SDL_misc.h>)
#    include <SDL_misc.h>   // SDL_OpenURL (SDL >= 2.0.14)
#  endif
#endif
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <vector>
#include <string>
#include <sys/stat.h>
#include <sys/types.h>

using namespace fgos;

static const int W = 640, H = 480;

// utf8 -> utf32 — moved into the codec (cp932.h utf8_to_utf32, tolerant
// decode with U+FFFD on invalid sequences); the local copy is gone

// NVL ("novel") window layout — measured from PC-version reference shots
// (VNDB, Sadistic Medicine PC): white 23px gothic text with a 1px dark
// outline, first line top at y≈11, 30px pitch, left margin 11px, up to 13
// visible lines (G_TEXT0..G_TEXT12), whole screen dimmed ~40% toward black.
static const int NVL_MAX_LINES = 13;
static const int NVL_MARGIN_L = 9;    // glyph left edge lands at x≈11-13 like the reference
static const int NVL_MARGIN_R = 17;
static const int NVL_BASELINE0 = 31;   // baseline of line 0 (glyph top ≈ 11)
static const int NVL_DIM_SUB = 64;     // NVL dim: v -> max(0, v-64), 0x4027f0(4)

// Text fields of the saves: the standard records are CP932 capped at 83
// bytes (SavFile::VAL_MAX), which translated pages do not survive — CP932
// has no codepoints for —/…/«», lines over 83 bytes truncate mid-word (a
// real save showed «...не стоит. Пер» and the next line picked up the tail
// mid-word). Write BOTH: the compatible CP932 record (what the original
// exe reads) and the exact UTF-8 in the trailing extension block (sav.h).
static void sav_set_text(SavFile& g, const char* name, const std::u32string& t) {
    std::string cp = utf32_to_cp932(t);
    bool lossless = cp.size() < SavFile::VAL_MAX && cp932_to_utf32(cp) == t;
    g.set_str(name, cp);
    if (!lossless) g.set_str_utf8(name, utf32_to_utf8(t));
}
// extension first (exact bytes), else the CP932 record as before
static std::u32string sav_get_text(const SavFile& g, const char* name) {
    std::string u8;
    if (g.get_str_utf8(name, u8)) return utf8_to_utf32(u8);
    return cp932_to_utf32(g.get_str(name));
}

struct GameHost : Host {
    // --- environment ---
    std::string game_dir;
    DirIndex sound_dir;        // Sound/*.wav  (SE, 22050 mono)
    DirIndex cdda_dir;         // CDDA/trackNN.wav (CD-DA BGM ripped from disc)
    DirIndex se_dir;           // se/*.ogg (CC: unpacked se.pd, 44100 Vorbis)
    DirIndex root_dir;         // game root — opening.avi, MVP "<name>.avi"
    FGFArchive event_fgf;      // 16Bit/event.fgf preferred
    FGFArchive system_fgf;     // 16Bit/system.fgf — UI sprites (sf-001/002)
    FGFArchive save_fgf;       // 16Bit/save.fgf — confirm panel + YES/NO
    FGFArchive load_fgf;       // 16Bit/load.fgf
    FGFArchive quit_fgf;       // 16Bit/quit.fgf
    FGFArchive title_fgf;      // 16Bit/title.fgf — «return to title» confirm
    Audio audio;
    Font font;
    Font font_small;   // 18px crisp mincho: name-entry field glyphs
    Font font_cand;    // 18px crisp gothic: name-entry candidate table
    Font font_slot;    // ~14px antialiased mincho: save-slot row text
    Font font_slot_big;  // ~16px: type-14 list labels (per the PC capture)
    Font font_slot_s;    // ~13px: type-14 list data — name+date+time must
                         // fit the capsule (the user's requested fix)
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
    // has no return button.
    SDL_Surface* spr_sys_bg[4] = {};    // types 12..15 <- sf-013/017/020/029
    SDL_Surface* spr_sys_btn[4] = {};   // nullptr, sf-019, sf-028, sf-030
    // omake player buttons (window slots 1..3 = sf-014/015/016; the WM_CREATE
    // loader 0x401aa0 maps sheet N+1 -> slot N): sf-014 = the PREV/NEXT/STOP/
    // EXIT cascade, 36x288 = 8 stacked 36x36 frames (normal i*72, pressed
    // i*72+36 — opaque, the frame background matches the strip paper);
    // sf-015 = the PLAY pair 59x102 = two 59x51 frames; sf-016 = the four
    // CG-page buttons, 240x220 = 2 cols x 4 rows of 115x55 (white key;
    // col 1 = current page, rows follow the TL/BL/TR/BR rect order)
    SDL_Surface* spr_om_btns = nullptr;   // sf-014
    SDL_Surface* spr_om_play = nullptr;   // sf-015
    SDL_Surface* spr_om_cg = nullptr;     // sf-016
    int sys_screen = 0;                 // active screen type (0 = none)
    bool sys_btn_on = false;            // 戻る button pressed state
    int cd_idx = 0;                     // omake CD track index ([obj+0x56c],
                                        // 0-based; physical track = idx + 2)
    bool cd_playing = false;            // omake play flag ([obj+0x570])
    int cg_page = 0;                    // omake CG page ([obj+0x978] / 16)
    int sys_pbtn = -1;                  // type 12: player button held down
    int menu_choice = 0;                // --menu-choice: first headless pick
    static const int SB_X = 240, SB_Y = 382, SB_W = 160, SB_H = 24;
    // type 14 (ロード) slot list: the sf-020 background carries the ten
    // dark capsules (left col x=47..310, right col x=343..606, rows
    // y=105..131 step 50) and the RED indicator spheres (center x≈40,
    // row 0 y≈104..130); a GREEN sphere (sf-021 cell 0, the 26x26 orb at
    // the cell's left edge) is blitted over the red one for occupied
    // slots. Row text is runtime white mincho: FILE01.. labels from the
    // 0x420fd8 table at pill-rel x≈24, ink y pill_top+6..+20 (baseline
    // +19), then the data column at pill-rel x≈88 — "%s %s%s %d/%02d/
    // %02d %02d:%02d" (0x421090) or, empty, "%s －データがありません－"
    // (0x421074). The original's fixed columns let the time overflow
    // past the pill's rounded right end on 4-digit years — we keep the
    // columns but clip the data at the capsule's flat interior edge
    // (a deliberate port fix; the raw tm_year "126" still fits).
    static constexpr int SLOT_COL_X[2] = {47, 343}, SLOT_COL_W = 264,
                         SLOT_ROW0_Y = 105, SLOT_ROW_PITCH = 50,
                         SLOT_TXT_BASE = 19, SLOT_TXT_LABEL_X = 24,
                         SLOT_TXT_DATA_X = 85;
    int sys_slot = -1;   // type 14: pill held down (0-based slot)

    // pill hit test for the type-14 list (click = press + release inside)
    int load_slot_at(int x, int y) const {
        for (int col = 0; col < 2; col++) {
            if (x < SLOT_COL_X[col] || x >= SLOT_COL_X[col] + SLOT_COL_W)
                continue;
            int row = (y - SLOT_ROW0_Y) / SLOT_ROW_PITCH;
            if (row < 0 || row >= 5) continue;
            if (y < SLOT_ROW0_Y + row * SLOT_ROW_PITCH ||
                y >= SLOT_ROW0_Y + row * SLOT_ROW_PITCH + 26)
                continue;
            return col * 5 + row;
        }
        return -1;
    }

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
    // Right-click while reading opens the context menu — in the original a
    // Win32 owner-draw popup (TrackPopupMenu @0x403278, rebuilt per click
    // @0x402b40): sf-022 rows (100x20 cells: col0 normal / col1 hover /
    // col2 pressed), submenus for the settings (sf-023 120x20 cells: col0
    // unchecked / col1 hover / col2 checked-current, ID base 0x9ca4) and
    // for セーブ/ロード the 10-slot lists (IDs 0x9cac-0x9cbb save /
    // 0x9d14-0x9d1d load): each row a 310x20 marble strip cut from
    // sf-026 (save) / sf-025 (load) at x=2..312 in natural 20px tiling —
    // the baked ファイル 1..10 labels ride along and ARE the row labels
    // (their strokes map 1:1 onto the PC capture; the "FILE01".."FILE10"
    // table 0x420fd8 and the "%s ..." formats 0x421074/0x421090 belong
    // to the fullscreen save/load list, not this cascade). Runtime draws
    // only the data column: "%s%s %d/%02d/%02d %02d:%02d" (surname+given
    // glued, raw tm_year — 126 on a 2026 machine, confirmed on the PC
    // capture) or the empty-slot －－データがありません－－ 0x421250; MS
    // Mincho ~14px, solid dark, no hover highlight, no submenu arrows
    // (verified against the capture). Clicking a slot opens the confirm
    // dialog (0x40c1a0 'save'/'load'/'title'/'quit' -> <name>.fgf: panel
    // 240x120 + YES/NO 100x24). ヘルプ = WinHelpA("SM.HLP", HELP_FINDER)
    // @0x40e7bd; 終了 = the 'title' dialog (tf-001 «タイトル画面に戻ります。
    // Return "Main Title" ?») — YES destroys the script window and returns
    // to the main menu; the app-level quit (qf-001 «Quit "SADISTIC
    // MEDICINE" ?») belongs to the window close / title-menu 終了. Saves
    // go to ./SYSTEM/GAME%d.sav (1..10; slot 0 = the toolbar << quickload).
    enum class Ov { None, Ctx, Confirm };
    Ov overlay = Ov::None;
    int ov_sel = 0;               // ctx item / slot (0-based)
    int ov_slot_mode = 0;         // slot cascade: 1 = save, 2 = load
    int confirm_kind = 0;         // Confirm: 0 = save, 1 = load, 2 = quit
    int confirm_slot = 0;
    bool confirm_on_yes = false;  // hover state of the YES button
    SDL_Surface* spr_ctx_menu = nullptr;    // sf-022 (300x160, 8 rows)
    SDL_Surface* spr_opts = nullptr;        // sf-023 (360x160): option panels
    // slot cascade sheets: [0] = load (sf-025), [1] = save (sf-026) — the
    // original paints the セーブ items from sprite slot 9 (sf-026) and the
    // ロード items from slot 8 (sf-025); both 360x200 sheets carry baked
    // ファイル 1..10 labels (x=27..93) that double as the cascade's row
    // labels — the cascade window x=2..312 keeps them in view
    SDL_Surface* spr_slots[2] = {};
    SDL_Surface* spr_sphere = nullptr;      // sf-021 cell 0 (48x30 bullet)
    // confirm panels: 0=save(svf-001) 1=load(lf-001) 2=quit(qf-001)
    // 3=return-to-title(tf-001); YES/NO buttons shared (identical art)
    SDL_Surface* spr_confirm[4] = {};
    SDL_Surface* spr_btn_yes[2] = {};       // normal / highlight
    SDL_Surface* spr_btn_no[2] = {};        // normal / highlight
    int cur_cd_track = 0;         // last CDP n -> G_CDTRACK
    int cur_cg_number = -1;       // last GL n -> G_GRPINDEX
    bool ctx_allowed = false;     // context menu only at a reading wait
    bool just_loaded = false;     // a load happened mid-wait: stay put
    bool quit_requested = false;  // quit confirm YES (qf-001)
    bool to_title = false;        // title confirm YES (tf-001): back to menu
    // settings (context menu opens the config screen; keys act on it —
    // the sf-017 selection markers are not reversed yet)
    bool cfg_fullscreen = false;
    int cfg_speed = 1;            // 0 遅い / 1 標準 / 2 速い / 3 ウェイト無し
    bool cfg_sound = true;
    bool cfg_bgm = true;
    static const int CTX_N = 8;
    // sf-022 is a 3-column sheet (100x160 each): col0 normal, col1 the
    // red-purple SELECTED tint, col2 pressed (col0/col2 are near-identical,
    // 14512/16000 px). The menu shows ONE column; the selected row blits
    // its 100x20 strip from col1 — the original's highlight mechanism.
    // The panel opens AT the right-click point (PC reference capture:
    // panel top-left lands by the cursor, any screen position works),
    // clamped to stay fully on screen; ctx_x/ctx_y hold the live position,
    // CTX_X/CTX_Y the centered fallback.
    static constexpr int CTX_X = 270, CTX_Y = 160, CTX_W = 100, CTX_H = 160,
                         CTX_ROW_H = 20;
    int ctx_x = CTX_X, ctx_y = CTX_Y;
    int mouse_x = -1, mouse_y = -1;   // last motion, logical 640x480 coords

    void open_ctx_menu(int x, int y) {
        overlay = Ov::Ctx;
        ov_sel = -1;
        ctx_open = -1;
        sub_sel = -1;
        // top-left at the click point (Win32 context-menu convention;
        // the reference capture shows the panel opening right by the
        // cursor), clamped so the whole panel stays visible
        ctx_x = x;
        ctx_y = y;
        if (ctx_x < 0) ctx_x = 0;
        if (ctx_x > W - CTX_W) ctx_x = W - CTX_W;
        if (ctx_y < 0) ctx_y = 0;
        if (ctx_y > H - CTX_H) ctx_y = H - CTX_H;
    }

    // ---- hover cascades (PC reference) ----
    // Hovering スクリーン/メッセージ/効果音/BGM opens that item's option
    // panel flush right of the menu, top at the hovered row. Panels are
    // row bands of the sf-023 sheet (360x160 = 3 columns of 120x160:
    // col0 dim base, col1 hover tint, col2 current value with the red
    // check). Sections: rows 0-1 フルスクリーン/ウィンドウ (screen),
    // rows 2-5 遅い/標準/速い/ウェイト無し (message speed, sheet y=40),
    // rows 6-7 ON/OFF (効果音 and BGM, sheet y=120). The reference BGM
    // capture measures a 124x44 box for the 2-row section: 120x40 crop
    // + a 2px white frame the engine draws around it (the sheet itself
    // only carries a 1px light top/left edge, dark separators between
    // columns/sections). The blue seam arrow (~7x11, RGB ~(65,157,248))
    // is drawn, not a sprite — no blue triangle exists in any BMP.
    static constexpr int OPT_W = 120, OPT_FRAME = 2;
    struct OptSec { int y0, n; };
    static constexpr OptSec CTX_SEC[4] = {
        {0, 2}, {40, 4}, {120, 2}, {120, 2}};
    int ctx_open = -1;   // item whose option panel is shown (-1 none)
    int sub_sel = -1;    // hovered option row inside that panel

    int ctx_opt_cur(int item) const {
        switch (item) {
        case 0: return cfg_fullscreen ? 0 : 1;
        case 1: return cfg_speed;
        case 2: return cfg_sound ? 0 : 1;
        case 3: return cfg_bgm ? 0 : 1;
        }
        return -1;
    }
    SDL_Rect ctx_sub_rect() const {
        // items 0-3: option panels (sf-023 sections); items 4-5: the slot
        // list cascade — the original's Win32 submenus of the セーブ/ロード
        // rows. Slot panel = the sf-025/026 window x=2..312 (310x200: ten
        // 310x20 marble strips stacked naturally, baked ファイル N labels
        // included). Placement per the PC capture: flush right of the
        // parent row; slid left to the screen edge when it would overflow
        // (may overlap the menu itself); flipped up so the panel bottom
        // meets the parent row's top when it does not fit below (cascade
        // top = item_top - 200 there)
        if (ctx_open >= 4) {
            int w = 310, h = 200;
            int x = ctx_x + CTX_W;
            if (x + w + 1 > W) x = W - w - 1;
            if (x < 0) x = 0;
            int item_top = ctx_y + ctx_open * CTX_ROW_H;
            // Win32 submenu placement, minimal-shift form: top-aligned
            // with the parent row, then slid up just enough to stay on
            // screen (the PC capture shows the full flip above the row;
            // we keep the panel low per the user's request — closer to
            // the cursor when the menu opens over the text window)
            int y = item_top;
            if (y + h + 1 > H) y = H - h - 1;
            if (y < 0) y = 0;
            return {x, y, w, h};
        }
        const OptSec& s = CTX_SEC[ctx_open];
        int w = OPT_W + 2 * OPT_FRAME, h = s.n * CTX_ROW_H + 2 * OPT_FRAME;
        int x = ctx_x + CTX_W;                      // flush right of the menu
        if (x + w > W) x = ctx_x - w + OPT_FRAME;   // flip left near the edge
        return {x, ctx_y + ctx_open * CTX_ROW_H, w, h};
    }
    int ctx_sub_row(int x, int y) const {
        if (ctx_open < 0) return -1;
        SDL_Rect r = ctx_sub_rect();
        if (x < r.x || x >= r.x + r.w || y < r.y || y >= r.y + r.h)
            return -1;
        if (ctx_open >= 4) {   // slot rows = the 20px strips, text at +18
            int row = (y - r.y) / CTX_ROW_H;
            return (row >= 0 && row < SLOT_N) ? row : -1;
        }
        if (!spr_opts) return -1;
        int row = (y - r.y - OPT_FRAME) / CTX_ROW_H;
        if (row < 0 || row >= CTX_SEC[ctx_open].n) return -1;
        return row;
    }
    void ctx_apply_option(int item, int opt) {
        switch (item) {
        case 0:  // スクリーン: フルスクリーン / ウィンドウ
            if (cfg_fullscreen != (opt == 0)) {
                cfg_fullscreen = (opt == 0);
                if (window)
                    SDL_SetWindowFullscreen(window, cfg_fullscreen
                                                    ? SDL_WINDOW_FULLSCREEN_DESKTOP
                                                    : 0);
            }
            break;
        case 1: cfg_speed = opt; break;   // 遅い/標準/速い/ウェイト無し
        case 2: cfg_sound = (opt == 0); break;
        case 3:                          // BGM ON / OFF
            cfg_bgm = (opt == 0);
            if (cfg_bgm) {
                if (cur_cd_track > 1) bgm_play(cur_cd_track, true);
            } else {
                audio.stop_bgm();
            }
            break;
        }
    }
    static constexpr int SLOT_N = 10;
    // slot cascade metrics from the PC capture: the panel is the sheet
    // window x=2..312 (the baked ファイル 1..10 labels ARE the row labels —
    // their strokes map onto the capture at x0=2 with natural 20px
    // tiling); the runtime draws ONLY the data column at x=110 (name+date
    // or the －－データがありません－－ constant 0x421250), MS Mincho ~14px,
    // solid dark, baseline strip_top+17
    static constexpr int SLOT_ROW_H = 20, SLOT_BASELINE = 17,
                         SLOT_DATA_X = 110;
    static constexpr int CONF_PX = 200, CONF_PY = 150, CONF_BW = 100,
                         CONF_BH = 24, CONF_BY = 292;
    // slot list cache (refreshed when the list opens)
    struct SlotInfo {
        bool exists = false;
        std::u32string line;      // name + date; empty slots draw the
                                  // －－データがありません－－ constant
    };
    SlotInfo slot_cache[SLOT_N];

    void refresh_slot_cache() {
        for (int i = 0; i < SLOT_N; i++) {
            slot_cache[i] = SlotInfo{};
            SavFile g;
            if (!g.load(sav_path(sav_slot_name(i + 1).c_str()))) continue;
            slot_cache[i].exists = true;
            // "%s %s%s %d/%02d/%02d %02d:%02d" (0x421090): surname+given
            // concatenated without a space, then the date with tm_year
            // RAW like the original — 98 on a 1998 machine, 126 today
            // (confirmed on the PC capture)
            std::u32string name = sav_get_text(g, "G_NAME1") +
                                  sav_get_text(g, "G_NAME2");
            int32_t t = g.get_int("G_TIME", 0);
            char dbuf[40];
            time_t tt = (time_t)t;
            struct tm* tmv = localtime(&tt);
            if (tmv)
                std::snprintf(dbuf, sizeof dbuf, " %d/%02d/%02d %02d:%02d",
                              tmv->tm_year, tmv->tm_mon + 1, tmv->tm_mday,
                              tmv->tm_hour, tmv->tm_min);
            else
                std::snprintf(dbuf, sizeof dbuf, " ----/--/-- --:--");
            slot_cache[i].line = name + utf8_to_utf32(dbuf);
        }
    }

    std::string sav_dir() const { return game_dir + "/System"; }
    std::string sav_path(const char* name) const {
        return sav_dir() + "/" + name;
    }
    // slot number -> the fixed save file name (original naming, slots 1..10;
    // slot 0 = the toolbar quickload) — one source for all call sites
    static std::string sav_slot_name(int slot) {
        char path[64];
        std::snprintf(path, sizeof path, "GAME%d.sav", slot);
        return path;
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
        sav_set_text(g, "G_NAME1", interp ? interp->surname : U"？？？");
        sav_set_text(g, "G_NAME2", interp ? interp->given_name : U"？？？");
        for (int i = 0; i < NVL_MAX_LINES; i++) {
            char name[16];
            std::snprintf(name, sizeof name, "G_TEXT%d", i);
            sav_set_text(g, name,
                         i < (int)nvl.size() ? nvl[i].text : std::u32string());
        }
        g.set_int("G_TEXTFIGUR", 0);
        g.set_int("G_TEXTLINE", (int32_t)nvl.size());
        // G_FIG/G_LIN are internal text-window counters of the original
        // (not mirrored here; values from the reference save kept as-is)
        g.set_int("G_FIG", 8);
        g.set_int("G_LIN", 0);
        g.set_int("TOOL", show_toolbar ? 1 : 0);
        g.set_int("NOVEL", auto_mode ? 1 : 0);
        std::string path = sav_slot_name(slot);
        if (!g.save(sav_path(path.c_str()))) {
            log(std::string("save failed: ") + sav_path(path.c_str()));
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
        SavFile g;
        std::string p = sav_slot_name(slot);
        if (!g.load(sav_path(p.c_str()))) {
            log(std::string("load: no save ") + sav_path(p.c_str()));
            return false;
        }
        std::string script = g.get_str("G_SCRIPT");
        int node = g.get_int("G_STEP", -1);
        if (script.empty() || node < 0 || !interp ||
            !interp->resume(script, node)) {
            log("load: bad G_SCRIPT/G_STEP in " + p);
            return false;
        }
        // NVL page (G_TEXT0..12 + G_TEXTLINE) — extension block preferred
        nvl.clear();
        for (int i = 0; i < NVL_MAX_LINES; i++) {
            char name[16];
            std::snprintf(name, sizeof name, "G_TEXT%d", i);
            std::u32string t = sav_get_text(g, name);
            if (t.empty()) continue;
            NvlLine l;
            l.text = t;
            nvl.push_back(l);
        }
        text_hidden = false;
        // names (the original mirrors them back into script vars C/D)
        interp->surname = sav_get_text(g, "G_NAME1");
        interp->given_name = sav_get_text(g, "G_NAME2");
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
        if (cfg_bgm) bgm_play(cur_cd_track, true);
        // window options
        show_toolbar = g.get_int("TOOL", 1) != 0 && interp->dialect() != Dialect::CC;
        auto_mode = g.get_int("NOVEL", 0) != 0;
        log("loaded: " + p + " -> " + script + " node " +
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
            else sav_set_text(s, name, utf8_to_utf32(val));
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
                interp->var_set(key, utf32_to_utf8(sav_get_text(s, v.name.c_str())));
            // 'C'/'D' carry the player name (see sav.h)
            if (v.name == "C" && v.type == 2)
                interp->surname = sav_get_text(s, v.name.c_str());
            if (v.name == "D" && v.type == 2)
                interp->given_name = sav_get_text(s, v.name.c_str());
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
    Uint32 blink_t0 = 0;                   // wait-indicator blink anchor: the
    bool blink_armed = false;              // original counts [obj+0xd5c] from 0
    bool blink_page_end = false;           // at wait entry (0x40fa8a), not from
                                           // global time — re-anchor per wait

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

    // ---- WM window fade ----
    // The same ±0x10 ticker drives the window-manager transitions. Every
    // WM window ctor ends with EnableWindow(hwnd,0) + `push 1; call
    // 0x402560` -> 0x401f90 (state 6: palette channels start at target&15,
    // each WM_TIMER tick +0x10 clamped at the target, 0x402170; the
    // truecolor branch runs the same math per RGB byte), and every close
    // point calls 0x402340 (state 7: 0x402380, -0x10 per channel toward
    // zero): menu activation 0x405318, the 戻る buttons 0x40ad84/0x40b159/
    // 0x410d30/0x412990, name-entry 決定 0x40d6c1. 15 ticks each way at
    // the ~50ms Win9x WM_TIMER period (calibration above) -> ~750ms.
    // State 9/10 ends the fade: input re-enabled / window destroyed, and
    // the next window's ctor starts its own fade-in — the screen is fully
    // black between the two. Popups (context menu, confirm dialogs) never
    // fade, and the script window (type 9, ctor 0x40df10) is the one
    // window that does NOT fade on creation — only the toolbar (WM 11)
    // does; the game's opening fade is the script's own GI-1.
    enum class WmFade { None, In, Out };
    static const int WM_FADE_TICKS = 15;
    WmFade wm_fade = WmFade::None;
    Uint32 wm_fade_start = 0;

    void apply_wm_fade() {
        if (wm_fade == WmFade::None) return;
        int tick = (int)(SDL_GetTicks() - wm_fade_start) / FADE_TICK_MS;
        if (tick >= WM_FADE_TICKS) { wm_fade = WmFade::None; return; }
        SDL_LockSurface(frame);
        Uint32* px = (Uint32*)frame->pixels;
        int n = frame->w * frame->h;
        Uint32 lift = 16u * (Uint32)tick;
        bool in = wm_fade == WmFade::In;
        for (int i = 0; i < n; i++) {
            Uint32 p = px[i];
            Uint32 r = (p >> 16) & 0xFF, g = (p >> 8) & 0xFF, b = p & 0xFF;
            if (in) {   // 0x402170: +0x10/tick clamped at the target
                r = std::min(r, (r & 0xFu) + lift);
                g = std::min(g, (g & 0xFu) + lift);
                b = std::min(b, (b & 0xFu) + lift);
            } else {    // 0x402380: -0x10/tick toward black
                r = (lift >= r) ? 0 : r - lift;
                g = (lift >= g) ? 0 : g - lift;
                b = (lift >= b) ? 0 : b - lift;
            }
            px[i] = 0xFF000000u | (r << 16) | (g << 8) | b;
        }
        SDL_UnlockSurface(frame);
    }

    // Blocking fade over the current screen state; input is consumed for
    // the duration (EnableWindow(hwnd,0) in the original). Headless runs
    // skip it entirely — tests stay instant and deterministic. Debug aid:
    // with FGOS_WMFADE_SHOTS a headless screenshot run fakes the tick
    // sequence synchronously (t = 0/7/14) instead of skipping, so the
    // fade frames can be captured and checked.
    void wm_fade_run(WmFade dir) {
        if (headless) {
            if (getenv("FGOS_WMFADE_SHOTS") == nullptr) return;
            const char* tag = dir == WmFade::In ? "wmfade_in" : "wmfade_out";
            for (int t : {0, 7, 14}) {
                wm_fade = dir;
                wm_fade_start = SDL_GetTicks() - t * FADE_TICK_MS;
                char name[32];
                std::snprintf(name, sizeof name, "%s_t%d", tag, t);
                screenshot(name);
            }
            wm_fade = WmFade::None;
            return;
        }
        wm_fade = dir;
        wm_fade_start = SDL_GetTicks();
        bool mid_taken = false;
        while (wm_fade != WmFade::None) {
            SDL_Event e;
            while (SDL_PollEvent(&e))
                if (e.type == SDL_QUIT) {
                    quit_requested = true;
                    wm_fade = WmFade::None;
                    break;
                }
            present();
            if (!mid_taken) {
                int t = (int)(SDL_GetTicks() - wm_fade_start) / FADE_TICK_MS;
                if (t >= WM_FADE_TICKS / 2) {
                    mid_taken = true;
                    screenshot(dir == WmFade::In ? "wmfade_in_mid"
                                                 : "wmfade_out_mid");
                }
            }
            SDL_Delay(10);
        }
    }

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

    // ---------------- Host: AVI movies (MVP / boot opening) --------------
    // Reverse of Fgos.exe: the boot plays "opening.avi" (WinMain
    // @0x40957d) in a class-"MOVIE" child window, 320x240 at (160,120) —
    // the movie's native size, centered on the 640x480 main window; the
    // script command "MVP <name>" (@0x410840) opens "<name>.avi" in a
    // class-"MOVIE2" window, 640x480 at (0,0). Both WndProcs
    // (0x409ab0/0x409b70) end on MM_MCINOTIFY (natural end) or
    // WM_LBUTTONDOWN — a click skips; the movie's own ADPCM track is the
    // sound (MCI plays it; the game's CD/WAV audio is untouched). We
    // reproduce that with a blocking loop like wm_fade_run: 1:1 blit of
    // the current frame (MCI stretches only if the rect and the native
    // size disagree, which the shipped files never do), black surround,
    // LMB skip (plus ESC as a port convenience), headless = no-op so
    // tests stay deterministic. CC note: cc.exe's MVP carries a loop
    // flag and pairs with MVS; we honor `loop` but keep playback
    // blocking — revisit if Cross Channel's movies turn out concurrent.
    void blit_movie_px(const std::vector<uint32_t>& px, int w, int h,
                       bool fullscreen) {
        SDL_FillRect(frame, nullptr,
                     SDL_MapRGBA(frame->format, 0, 0, 0, 255));
        // dst rect: native size centered (opening) / the full 640x480
        // MOVIE2 rect (MVP) — identical for the shipped files
        int dw = fullscreen ? W : w, dh = fullscreen ? H : h;
        int x0 = (W - dw) / 2, y0 = (H - dh) / 2;
        if (dw == w && dh == h) {
            SDL_LockSurface(frame);
            for (int y = 0; y < h; y++)
                std::memcpy((Uint8*)frame->pixels + (size_t)(y0 + y) * frame->pitch +
                                (size_t)x0 * 4,
                            px.data() + (size_t)y * w, (size_t)w * 4);
            SDL_UnlockSurface(frame);
            return;
        }
        // nearest-neighbour stretch (only for hypothetical off-size files)
        SDL_LockSurface(frame);
        for (int y = 0; y < dh; y++) {
            const uint32_t* srow = px.data() + (size_t)(y * h / dh) * w;
            Uint32* drow = (Uint32*)((Uint8*)frame->pixels +
                                     (size_t)(y0 + y) * frame->pitch) + x0;
            for (int x = 0; x < dw; x++) drow[x] = srow[x * w / dw];
        }
        SDL_UnlockSurface(frame);
    }

    void present_movie_frame() {
        // present() would recompose the game scene — the movie replaces
        // it entirely, so upload `frame` as-is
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

    bool play_movie(const std::string& path, bool fullscreen, bool loop) {
        MoviePlayer mp;
        if (!mp.open(path)) {
            log("movie: cannot open " + path);
            return false;
        }
        char hdr[96];
        std::snprintf(hdr, sizeof hdr, "movie: %s %dx%d %.3ffps %d frames",
                      path.c_str(), mp.width(), mp.height(), mp.fps(),
                      mp.frame_count());
        log(std::string(hdr) + (mp.pcm_rate ? " +adpcm" : " (silent)") +
            (loop ? " (loop)" : ""));
        if (headless) {
            // FGOS_MOVIE_SHOTS: synchronous capture of the first / middle
            // / last frame, like FGOS_WMFADE_SHOTS for the fades
            if (getenv("FGOS_MOVIE_SHOTS") == nullptr) return true;
            std::vector<uint32_t> px;
            for (int n : {0, mp.frame_count() / 2, mp.frame_count() - 1}) {
                mp.decode_frame(n, px);
                blit_movie_px(px, mp.width(), mp.height(), fullscreen);
                char tag[32];
                std::snprintf(tag, sizeof tag, "movie_f%d", n);
                screenshot_raw(tag);
            }
            return true;
        }
        if (mp.pcm_rate)
            audio.play_pcm(Audio::Movie, std::move(mp.pcm), mp.pcm_rate,
                           mp.pcm_ch, loop);
        // master clock = the audio device (drift-free A/V over 4 min);
        // fall back to the wall clock when there is no device or sound
        bool audio_clock = audio.has_device() && mp.pcm_rate != 0;
        Uint32 t0 = SDL_GetTicks();
        std::vector<uint32_t> px;
        int shown = -1;
        for (;;) {
            SDL_Event e;
            while (SDL_PollEvent(&e)) {
                if (e.type == SDL_QUIT) {
                    quit_requested = true;
                    audio.stop(Audio::Movie);
                    return true;
                }
                // WM_LBUTTONDOWN skips (@0x409b23 / @0x409bed); ESC is a
                // port convenience (the original has no key skip)
                if (e.type == SDL_KEYDOWN && e.key.keysym.sym == SDLK_ESCAPE)
                    goto done;
                if (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == 1)
                    goto done;
            }
            double sec;
            if (audio_clock) {
                uint64_t f = audio.position_frames(Audio::Movie);
                sec = (double)f / mp.pcm_rate;
                if (!audio.slot_playing(Audio::Movie)) {
                    // channel drained — the ADPCM tail runs a touch longer
                    // than the video in both shipped files; hold the last
                    // frame for the remainder, wall-clock measured
                    double wall = (SDL_GetTicks() - t0) / 1000.0;
                    if (wall > sec) sec = wall;
                }
            } else {
                sec = (SDL_GetTicks() - t0) / 1000.0;
            }
            if (!loop && sec >= mp.duration()) break;
            int n = (int)(sec * mp.fps());
            if (loop) n %= mp.frame_count();
            if (n != shown) {
                mp.decode_frame(n, px);
                blit_movie_px(px, mp.width(), mp.height(), fullscreen);
                shown = n;
            }
            present_movie_frame();
            SDL_Delay(5);
        }
    done:
        audio.stop(Audio::Movie);
        return true;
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
        if (!cfg_bgm) return;   // BGM OFF: remember the track, stay quiet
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
    // MVP <name> [flag] — movie playback. FGOS: "MVP ending" opens
    // ending.avi in the fullscreen MOVIE2 window (@0x410840, "%s.avi");
    // CC adds a loop flag. MVS stops (only meaningful if a future CC
    // player turns non-blocking — see play_movie).
    void movie_play(const std::string& name, int flag) override {
        if (name.empty()) return;
        std::string base = name;
        if (to_lower(base).find(".avi") == std::string::npos) base += ".avi";
        std::string p = root_dir.find(base);
        if (p.empty()) {
            log("movie: missing " + base + " in " + game_dir);
            return;
        }
        play_movie(p, true, flag != 0);
    }
    void movie_stop() override { audio.stop(Audio::Movie); }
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
                    wm_fade_run(WmFade::In);   // ctor fade-in (0x404a03)
                    r = run_selector();
                }
                wm_fade_run(WmFade::Out);  // activation fade-out (0x405318)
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
            // help=15). Sprite screens from system.fgf; the result feeds the
            // script (start.psf JP :HEAD) — r=2 from the type-14 list means
            // a save was loaded and the interpreter state has moved on.
            int i = type - 12;
            if (spr_sys_bg[i]) {
                sys_screen = type;
                sys_btn_on = false;
                sys_slot = -1;
                menu_mouse_down = false;
                if (type == 12) {  // omake ctor 0x4116d8: [obj+0x56c] =
                    cd_idx = 0;    // [obj+0x570] = 0, [obj+0x978] = 0
                    cd_playing = false;
                    cg_page = 0;
                }
                if (type == 14) refresh_slot_cache();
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
                wm_fade_run(WmFade::In);   // ctor fade-in (0x40afd3 etc.)
                int r = run_selector();
                wm_fade_run(WmFade::Out);  // 戻る/close fade-out
                if (type == 12) audio.stop_bgm();  // EXIT does CDS first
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
            // char32_t is not wchar_t: %ls expects the latter (and on
            // Windows they differ in size) — print codepoints instead
            fprintf(stderr, "[dbg] CS q=");
            for (char32_t c : sel.title) fprintf(stderr, "%04X", (unsigned)c);
            fprintf(stderr, " opt0 cells:");
            for (char32_t c : opts[0]) fprintf(stderr, " %04X", (unsigned)c);
            fprintf(stderr, " (n=%zu)\n", opts[0].size());
        }
        // headless: run_selector() returns immediately without rendering,
        // so capture the choice window ourselves (one frame, before the
        // pick) — regression shots for translated CS questions/options
        if (headless && !shot_dir.empty() && shots < 40) screenshot("choice");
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
        if (!headless) {
            wm_fade_run(WmFade::In);   // ctor fade-in (0x40c923)
            r = run_selector();
            wm_fade_run(WmFade::Out);  // 決定 fade-out (0x40d6c1)
        }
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
        // omake player buttons (type 12, window slots 1..3): the pressed
        // frames live in the sheets themselves — see the field comments
        spr_om_btns = load_bmp(system_fgf.find("sf-014.bmp"), false);
        spr_om_play = load_bmp(system_fgf.find("sf-015.bmp"), false);
        spr_om_cg = load_bmp(system_fgf.find("sf-016.bmp"), true);
        if (spr_om_btns && spr_om_play && spr_om_cg)
            log("ui: omake player buttons sf-014/015/016 loaded");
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
        // baked in); slot cascade sheets with the 「ファイル 1..10」 labels
        // baked in — sf-025 DARK labels (ロード base), sf-026 WHITE labels
        // (セーブ base, per the command-table 0x9cac/0x9d14 handlers);
        // the hovered row highlights via white runtime data text (ink-count match
        // against the save-cascade capture); sf-021
        // sphere bullet strip
        spr_ctx_menu = load_bmp(system_fgf.find("sf-022.bmp"), false);
        spr_opts = load_bmp(system_fgf.find("sf-023.bmp"), false);
        spr_slots[0] = load_bmp(system_fgf.find("sf-025.bmp"), false);  // load
        spr_slots[1] = load_bmp(system_fgf.find("sf-026.bmp"), false);  // save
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
        if (spr_ctx_menu && spr_opts && spr_slots[0])
            log("ui: context menu sf-022 + option panels sf-023 + "
                "slot panels sf-025/026 loaded");
    }

    // save/load/quit/title confirmation panels (called once the archives
    // are open — see main())
    void load_confirm_sprites() {
        struct { FGFArchive* arc; const char* panel, *yes, *yes_hi,
                 *no, *no_hi; } conf[4] = {
            {&save_fgf, "svf-001.bmp", "svf-002.bmp", "svf-003.bmp",
             "svf-004.bmp", "svf-005.bmp"},
            {&load_fgf, "lf-001.bmp", "lf-002.bmp", "lf-003.bmp",
             "lf-004.bmp", "lf-005.bmp"},
            {&quit_fgf, "qf-001.bmp", "qf-002.bmp", "qf-003.bmp",
             "qf-004.bmp", "qf-005.bmp"},
            {&title_fgf, "tf-001.bmp", "tf-002.bmp", "tf-003.bmp",
             "tf-004.bmp", "tf-005.bmp"},
        };
        int panels = 0;
        for (int i = 0; i < 4; i++) {
            FGFArchive& a = *conf[i].arc;
            if (!a.entries().empty()) {
                spr_confirm[i] = bmp_to_surface(a, a.find(conf[i].panel), false);
                if (i == 0) {   // YES/NO art is identical across the four
                    spr_btn_yes[0] = bmp_to_surface(a, a.find(conf[i].yes), false);
                    spr_btn_yes[1] = bmp_to_surface(a, a.find(conf[i].yes_hi), false);
                    spr_btn_no[0] = bmp_to_surface(a, a.find(conf[i].no), false);
                    spr_btn_no[1] = bmp_to_surface(a, a.find(conf[i].no_hi), false);
                }
                if (spr_confirm[i]) panels++;
            }
        }
        if (panels) log("ui: save/load/quit/title confirm panels loaded (" +
                        std::to_string(panels) + "/4)");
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
        // cell right after the last line. Blink: the UI ticker is
        // SetTimer(hwnd, 0, 30ms, NULL) (0x40234d, id [obj+0xd4]); the
        // WM_TIMER wait states count [obj+0xd5c] from 0 — reset at state
        // entry (0x40fa8a) and at each toggle — and flip the sprite at
        // >=10 ticks (CLICK, states 2/3 -> 0x40e97e -> 0x40fac0) or >10
        // ticks (paper, states 4/5 -> 0x40e9a8 -> 0x40fc20): 300/330 ms
        // phases, anchored to the wait start. Hidden together with the
        // text window by the toolbar x button (flag 0xd24).
        if (!waiting_click) blink_armed = false;
        if (waiting_click && !text_hidden && last_pen_x >= 0 &&
            (spr_click[0] || spr_click[1])) {
            if (!blink_armed || blink_page_end != wait_page_end) {
                blink_armed = true;
                blink_page_end = wait_page_end;
                blink_t0 = SDL_GetTicks();
            }
            int blink_ms = wait_page_end ? 330 : 300;
            bool blink_on = headless || (SDL_GetTicks() - blink_t0) / blink_ms % 2 == 0;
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
            if (sys_screen == 12) {
                // CD player buttons (paint 0x412070): the hit rects double
                // as draw rects (ctor stores the same LTRB at
                // [obj+0xc10..0xc5c]). sf-014 frames — button i blits
                // 36x36 from sheet y = i*72, +36 while [obj+0xce0+i] is
                // set (the mouse-down flag set by 0x4125db, cleared at
                // release 0x4128f5); sf-015 PLAY, pressed = the second
                // 59x51 frame (sy=0x33); the four CG-page buttons from
                // sf-016 blit 115x55 at column 115 for the current page
                // (radio flags [obj+0xcf4..0xd00], page flips at
                // mouse-down 0x412688), rows 0/55/110/165
                if (spr_om_btns) {
                    for (int i = 0; i < 4; i++) {
                        SDL_Rect src{0, i * 72 + (sys_pbtn == i ? 36 : 0),
                                     36, 36};
                        SDL_Rect dst{OM_BTNS[i][0], OM_BTNS[i][1], 36, 36};
                        SDL_BlitSurface(spr_om_btns, &src, frame, &dst);
                    }
                }
                if (spr_om_play) {
                    SDL_Rect src{0, sys_pbtn == 4 ? 51 : 0, 59, 51};
                    SDL_Rect dst{OM_BTNS[4][0], OM_BTNS[4][1], 59, 51};
                    SDL_BlitSurface(spr_om_play, &src, frame, &dst);
                }
                if (spr_om_cg) {
                    for (int i = 0; i < 4; i++) {
                        SDL_Rect src{cg_page == i ? 115 : 0, i * 55, 115, 55};
                        SDL_Rect dst{OM_BTNS[5 + i][0], OM_BTNS[5 + i][1],
                                     115, 55};
                        SDL_BlitSurface(spr_om_cg, &src, frame, &dst);
                    }
                }
                // CD player: the current track's title — the original draws
                // titles[[obj+0x56c]] via the window's text layer at (360,
                // 426) (0x4122b0), and y there is a BASELINE exactly like
                // our draw_text: on the PC reference capture the game
                // client area sits at image (4,29) — a 29px window title
                // bar above, 4px side borders — and the white ink lands
                // at y 411..427, x from ~357; pure white, no visible
                // shadow (the layer's 0x808080/+2,+2 shadow never shows
                // on the dark strip). An earlier pass aligned the capture
                // including the title bar and moved us to 451; re-measured
                // against the strip art and the button sprites (diff 0.0
                // at the ctor rects) the baseline is back at 426
                uint32_t white =
                    SDL_MapRGBA(frame->format, 255, 255, 255, 255);
                draw_text(font_small, 360, 426,
                          utf8_to_utf32(OM_TITLES[cd_idx]), white);
            }
            if (sys_screen == 13) {
                // config screen live values — our own status line (the
                // sf-017 selection markers are not reversed yet); keys:
                // F fullscreen, 1-4 message speed, M SE, B BGM
                const char* speed[4] = {"遅い", "標準", "速い", "ウェイト無し"};
                std::u32string line =
                    utf8_to_utf32("画面: ") +
                    (cfg_fullscreen ? U"フルスクリーン" : U"ウィンドウ") +
                    U"  [F]   速度: " + utf8_to_utf32(speed[cfg_speed]) +
                    U"  [1-4]   効果音: " + (cfg_sound ? U"ON" : U"OFF") +
                    U"  [M]   BGM: " + (cfg_bgm ? U"ON" : U"OFF") + U"  [B]";
                uint32_t white = SDL_MapRGBA(frame->format, 255, 255, 255, 255);
                draw_text_outlined(40, 440, line, white);
            }
            if (sys_screen == 14) draw_load_slots();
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
        apply_wm_fade();   // WM window fade: whole-frame post-process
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

    // slot rows inside a cascade panel at (px,py): the baked ファイル N
    // labels come with the panel bitmap (window x=2..312 of the sheet);
    // only the data column is drawn — name+date or the no-data marker.
    // The hovered row (hover >= 0) draws its data WHITE — the highlight
    // effect, measured on the PC save-cascade capture (the
    // hovered row's label matches the base sheet exactly; only the data
    // column flips to white)
    void draw_slot_rows(int px, int py, int hover = -1) {
        // like the original's owner-draw items: solid near-black mincho
        // text straight on the marble (no outline); white on the hovered
        // row
        uint32_t ink = SDL_MapRGBA(frame->format, 0, 0, 0, 255);
        uint32_t white = SDL_MapRGBA(frame->format, 255, 255, 255, 255);
        for (int i = 0; i < SLOT_N; i++) {
            int baseline = py + i * SLOT_ROW_H + SLOT_BASELINE;
            const SlotInfo& s = slot_cache[i];
            draw_text(font_slot, px + SLOT_DATA_X, baseline,
                      s.exists ? s.line : U"－－データがありません－－",
                      i == hover ? white : ink);
        }
    }

    // fullscreen load list (window type 14, sf-020 background): row text
    // over the baked capsules + the green sphere sprite over the baked
    // red one on occupied slots (measured on the PC capture)
    void draw_load_slots() {
        uint32_t white = SDL_MapRGBA(frame->format, 255, 255, 255, 255);
        for (int i = 0; i < SLOT_N; i++) {
            int col = i / 5, row = i % 5;   // FILE01-05 left, 06-10 right
            int px = SLOT_COL_X[col], py = SLOT_ROW0_Y + row * SLOT_ROW_PITCH;
            const SlotInfo& s = slot_cache[i];
            if (s.exists && spr_sphere) {
                // sf-021 cell 0 (30x30 with the green orb centered at
                // ~(13,14)) blitted over the baked red sphere so its
                // center lands on (40,118) — the PC capture's green
                // orb fully covers the red one
                SDL_Rect src{0, 0, 30, 30};
                SDL_Rect dst{px - 20, py - 1, 30, 30};
                SDL_BlitSurface(spr_sphere, &src, frame, &dst);
            }
            char file[8];
            std::snprintf(file, sizeof file, "FILE%02d", i + 1);
            draw_text(font_slot_big, px + SLOT_TXT_LABEL_X,
                      py + SLOT_TXT_BASE, utf8_to_utf32(file), white);
            const std::u32string& data =
                s.exists ? s.line : U"－データがありません－";
            // port fix per the user's request: the original's fixed
            // columns let the time run past the capsule's rounded end
            // (raw tm_year on a 2026 machine makes it worse); we draw
            // the data at 13px so name+date+time fits inside the flat
            // interior edge (249) instead of overflowing like the PC
            int max_w = SLOT_COL_W - SLOT_TXT_DATA_X - 15;
            int cx = px + SLOT_TXT_DATA_X;
            for (char32_t c : data) {
                if (cx - (px + SLOT_TXT_DATA_X) >= max_w) break;
                const Font::Glyph* g = font_slot_s.glyph(c);
                if (g)
                    blit_glyph(font_slot_s, *g, cx, py + SLOT_TXT_BASE, white);
                cx += font_slot_s.char_advance(c);
            }
        }
    }

    // ---------------- save-system overlays (right-click menu) ---------------
    void draw_overlay() {
        if (overlay == Ov::None) return;
        fill_rect_alpha({0, 0, W, H}, 0xA0000000);   // scene behind dialogs
        if (overlay == Ov::Ctx && spr_ctx_menu) {
            // one 100x160 column of the sf-022 sheet at the click point;
            // the selected row comes from the red-purple col1
            SDL_Rect src{0, 0, CTX_W, CTX_H};
            SDL_Rect d{ctx_x, ctx_y, CTX_W, CTX_H};
            SDL_BlitSurface(spr_ctx_menu, &src, frame, &d);
            int lit = (sub_sel >= 0) ? ctx_open : ov_sel;   // Win32: the
            if (lit >= 0) {                                 // parent row stays
                SDL_Rect hsrc{CTX_W, lit * CTX_ROW_H, CTX_W, CTX_ROW_H}; // lit while
                SDL_Rect hdst{ctx_x, ctx_y + lit * CTX_ROW_H, CTX_W,    // hovering
                              CTX_ROW_H};                              // the panel
                SDL_BlitSurface(spr_ctx_menu, &hsrc, frame, &hdst);
            }
            // hover cascades, the original's Win32 submenus: settings rows
            // open their option panel (sf-023 band in a 2px white frame,
            // col2 = current value with the check, col1 = hovered option);
            // セーブ/ロード rows cascade the 10-slot list — the sheet
            // window x=2..312 (310x200, natural 20px row tiling; skips the
            // sheet's own white col0-1, keeps the baked ファイル 1..10
            // labels — they ARE the row labels, their strokes map 1:1 onto
            // the PC capture; the FILE01.. table 0x420fd8 + the "%s ..."
            // formats 0x421074/0x421090 belong to the fullscreen list)
            if (ctx_open >= 4) {
                // base panel: セーブ -> sf-026 (white baked labels),
                // ロード -> sf-025 (dark labels) — the command-table
                // handlers pick the sheet (0x9cac セーブ / 0x9d14 ロード);
                // confirmed by ink counts on both captures.
                // The hovered row highlights via WHITE data text only
                // (its baked label stays as-is:
                // the save-cascade capture's hovered row matches sf-026
                // exactly, 165/83 ink px; only the data column flips)
                SDL_Surface* p =
                    spr_slots[ov_slot_mode == 1 ? 1 : 0];
                if (p) {
                    SDL_Rect box = ctx_sub_rect();
                    SDL_Rect src{2, 0, 310, 200};
                    SDL_Rect d{box.x, box.y, 310, 200};
                    SDL_BlitSurface(p, &src, frame, &d);
                    // frame: pure-white 1px rect on all four sides (the
                    // PC capture shows 255,255,255 — not the bitmap's
                    // gray top row, which stays visible right under it)
                    fill_rect_alpha({box.x - 1, box.y - 1, 312, 1},
                                    0xFFFFFFFF);
                    fill_rect_alpha({box.x - 1, box.y, 1, 200}, 0xFFFFFFFF);
                    fill_rect_alpha({box.x + 310, box.y, 1, 200}, 0xFFFFFFFF);
                    fill_rect_alpha({box.x - 1, box.y + 200, 312, 1},
                                    0xFFFFFFFF);
                    draw_slot_rows(box.x, box.y, sub_sel);
                }
            } else if (ctx_open >= 0 && spr_opts &&
                       spr_opts->w == 3 * OPT_W) {
                const OptSec& s = CTX_SEC[ctx_open];
                SDL_Rect box = ctx_sub_rect();
                fill_rect_alpha(box, 0xFFFFFFFF);
                SDL_Rect bsrc{0, s.y0, OPT_W, s.n * CTX_ROW_H};
                SDL_Rect bdst{box.x + OPT_FRAME, box.y + OPT_FRAME, OPT_W,
                              s.n * CTX_ROW_H};
                SDL_BlitSurface(spr_opts, &bsrc, frame, &bdst);
                int cur = ctx_opt_cur(ctx_open);
                if (cur >= 0) {
                    SDL_Rect csrc{2 * OPT_W, s.y0 + cur * CTX_ROW_H, OPT_W,
                                  CTX_ROW_H};
                    SDL_Rect cdst{box.x + OPT_FRAME,
                                  box.y + OPT_FRAME + cur * CTX_ROW_H, OPT_W,
                                  CTX_ROW_H};
                    SDL_BlitSurface(spr_opts, &csrc, frame, &cdst);
                }
                if (sub_sel >= 0) {
                    SDL_Rect hsrc{OPT_W, s.y0 + sub_sel * CTX_ROW_H, OPT_W,
                                  CTX_ROW_H};
                    SDL_Rect hdst{box.x + OPT_FRAME,
                                  box.y + OPT_FRAME + sub_sel * CTX_ROW_H,
                                  OPT_W, CTX_ROW_H};
                    SDL_BlitSurface(spr_opts, &hsrc, frame, &hdst);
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

    // one event while an overlay is up; may perform the pending action.
    void handle_overlay_event(const SDL_Event& e) {
        // a system screen is up (types 12..15): its input runs through the
        // shared handler — the flowtest injects events here, the selector
        // loop calls it directly
        if (sys_screen && overlay == Ov::None) {
            handle_sys_event(e);
            return;
        }
        auto ctx_row = [&](int x, int y) -> int {
            if (x < ctx_x || x >= ctx_x + CTX_W || y < ctx_y ||
                y >= ctx_y + CTX_H)
                return -1;
            return (y - ctx_y) / CTX_ROW_H;
        };
        if (overlay == Ov::Ctx) {
            auto open_cascade = [&](int item) {
                // rows 0-3: option panel; 4-5: the slot list cascade
                // (Win32 submenu — hovering the row is enough, like the
                // original's TrackPopupMenu submenus)
                if (ctx_open == item) return;
                ctx_open = item;
                if (item >= 4) {
                    ov_slot_mode = item - 3;   // 4 -> save, 5 -> load
                    refresh_slot_cache();
                    sub_sel = -1;
                }
            };
            if (e.type == SDL_MOUSEMOTION) {
                ov_sel = ctx_row(e.motion.x, e.motion.y);
                sub_sel = ctx_sub_row(e.motion.x, e.motion.y);
                if (sub_sel >= 0) {
                    ov_sel = ctx_open;   // hovering the panel: keep the
                } else if (ov_sel >= 0) { // parent row lit, panel open
                    if (ov_sel <= 5) open_cascade(ov_sel);
                    else ctx_open = -1;
                } else {
                    ctx_open = -1;       // left both: cascade closes
                }
            }
            if (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == 1) {
                int x = e.button.x, y = e.button.y;
                // TrackPopupMenu behavior: a left click outside the menu
                // and its open panel dismisses everything and is consumed
                // (the PC reference closes on LMB, not only on RMB)
                bool in_menu = x >= ctx_x && x < ctx_x + CTX_W &&
                               y >= ctx_y && y < ctx_y + CTX_H;
                bool in_panel = false;
                if (ctx_open >= 0) {
                    SDL_Rect r = ctx_sub_rect();
                    in_panel = x >= r.x && x < r.x + r.w && y >= r.y &&
                               y < r.y + r.h;
                }
                if (!in_menu && !in_panel) {
                    overlay = Ov::None;
                    ctx_open = sub_sel = ov_sel = -1;
                    return;
                }
                ov_sel = ctx_row(x, y);
                sub_sel = ctx_sub_row(x, y);
                if (sub_sel >= 0) ov_sel = ctx_open;
            }
            if (e.type == SDL_MOUSEBUTTONUP && e.button.button == 1) {
                int srow = ctx_sub_row(e.button.x, e.button.y);
                if (srow >= 0 && srow == sub_sel) {
                    if (ctx_open >= 4) {        // slot picked in the cascade
                        confirm_kind = ov_slot_mode - 1;   // 0 save / 1 load
                        confirm_slot = srow + 1;
                        confirm_on_yes = false;
                        overlay = Ov::Confirm;
                        ctx_open = sub_sel = -1;
                    } else {
                        ctx_apply_option(ctx_open, srow);  // keep the menu
                    }
                    return;
                }
                int item = ctx_row(e.button.x, e.button.y);
                if (item >= 0 && item == ov_sel) {
                    if (item <= 5) {      // submenu rows: the panel is the UI
                        open_cascade(item);
                        return;
                    }
                    overlay = Ov::None;
                    ctx_open = sub_sel = -1;
                    switch (item) {
                    case 6: {            // ヘルプ: WinHelp("SM.HLP") in the
                        // original — an external Windows help file. Try the
                        // system viewer on the game's own SM.HLP; without
                        // it fall back to the in-engine help screen
                        // (sf-029, the title menu's 補足説明).
                        // SDL_OpenURL (SDL >= 2.0.14): the OS handles
                        // launching — xdg-open/ gio via SDL on Linux,
                        // ShellExecute on Windows — with the quoting done
                        // for us (the old system("xdg-open 'path'") broke
                        // on "'" in game_dir and forked a shell).
                        bool opened = false;
                        for (const char* rel :
                             {"/SM.HLP", "/16Bit/SM.HLP", "/8Bit/SM.HLP"}) {
                            std::string p = game_dir + rel;
                            if (file_exists(p)) {
                                std::string url = "file://" + p;
#ifdef SDL_OpenURL
                                opened = SDL_OpenURL(url.c_str()) == 0;
#else
                                std::string cmd = "xdg-open '" + p + "' &";
                                opened = std::system(cmd.c_str()) == 0;
#endif
                                if (opened) {
                                    log("help: launched " + p);
                                    break;
                                }
                            }
                        }
                        if (!opened) {
                            sys_screen = 15;
                            sel.active = true;
                            sel.title.clear();
                            wm_fade_run(WmFade::In);   // WM 15 ctor fade-in
                            run_selector();
                            wm_fade_run(WmFade::Out);
                            sys_screen = 0;
                            sel.active = false;
                        }
                        break;
                    }
                    case 7:            // 終了 -> «Return "Main Title"?» (tf-001)
                        confirm_kind = 3;
                        confirm_slot = 0;
                        confirm_on_yes = false;
                        overlay = Ov::Confirm;
                        break;
                    }
                }
            }
            if (e.type == SDL_KEYDOWN) {
                SDL_Keysym k = e.key.keysym;
                if (k.sym == SDLK_UP || k.sym == SDLK_DOWN) {
                    int d = (k.sym == SDLK_UP) ? -1 : 1;
                    if (ctx_open >= 4 && sub_sel >= 0) {
                        // focus inside the slot cascade: move between the
                        // FILE rows (Win32 submenu item navigation)
                        sub_sel = (sub_sel + d + SLOT_N) % SLOT_N;
                    } else {
                        // parent rows: 0..7; rows 4/5 just reveal their
                        // cascade, arrows keep moving (like Win32)
                        ov_sel = ov_sel < 0 ? (d > 0 ? 0 : CTX_N - 1)
                                            : (ov_sel + d + CTX_N) % CTX_N;
                        if (ov_sel <= 5) open_cascade(ov_sel);
                        else ctx_open = -1;
                        sub_sel = -1;
                    }
                }
                if ((k.sym == SDLK_RETURN || k.sym == SDLK_KP_ENTER ||
                     k.sym == SDLK_SPACE)) {
                    if (ctx_open >= 4 && sub_sel >= 0) {
                        // pick the hovered slot row
                        SDL_Event fake;
                        std::memset(&fake, 0, sizeof fake);
                        fake.type = SDL_MOUSEBUTTONUP;
                        fake.button.button = 1;
                        SDL_Rect box = ctx_sub_rect();
                        fake.button.x = box.x + 180;
                        fake.button.y = box.y + sub_sel * SLOT_ROW_H +
                                        SLOT_ROW_H / 2;
                        handle_overlay_event(fake);
                    } else if (ov_sel >= 4 && ov_sel <= 5) {
                        // ENTER on セーブ/ロード: enter the cascade (Win32
                        // opens the submenu on the item and focuses it)
                        open_cascade(ov_sel);
                        sub_sel = 0;
                    } else if (ov_sel >= 0) {
                        // synthesise a click at the row's center so the
                        // mouse-path handling above runs verbatim
                        SDL_Event fake;
                        std::memset(&fake, 0, sizeof fake);
                        fake.type = SDL_MOUSEBUTTONUP;
                        fake.button.button = 1;
                        fake.button.x = ctx_x + CTX_W / 2;
                        fake.button.y =
                            ctx_y + ov_sel * CTX_ROW_H + CTX_ROW_H / 2;
                        handle_overlay_event(fake);
                    }
                }
                if (k.sym == SDLK_ESCAPE) {
                    if (ctx_open >= 4 && sub_sel >= 0)
                        sub_sel = -1;   // leave the cascade, menu stays
                    else {
                        overlay = Ov::None;
                        ctx_open = sub_sel = -1;
                    }
                }
            }
            if (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == 3) {
                overlay = Ov::None;   // right click closes
                ctx_open = sub_sel = -1;
            }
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
                        else if (confirm_kind == 3) to_title = true;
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
                        else if (confirm_kind == 3) to_title = true;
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
        apply_wm_fade();  // mid-fade shots capture the faded frame
        char path[512];
        std::snprintf(path, sizeof path, "%s/%03d_%s.bmp",
                      shot_dir.c_str(), shots++, tag.c_str());
        SDL_SaveBMP(frame, path);
    }

    // screenshot of the frame EXACTLY as it is (no scene recompose) — for
    // movie playback, which bypasses the game scene entirely
    void screenshot_raw(const std::string& tag) {
        if (shot_dir.empty()) return;
        char path[512];
        std::snprintf(path, sizeof path, "%s/%03d_%s.bmp",
                      shot_dir.c_str(), shots++, tag.c_str());
        SDL_SaveBMP(frame, path);
    }

    // ---- omake (type 12) player + CG gallery (reversed from Fgos.exe) ----
    // Hit rects, LTRB, from the window ctor 0x411aba..0x411bfd: five CD
    // player buttons cascade at the bottom-left (0..4 = PREV/NEXT/STOP/
    // EXIT/PLAY), four CG-page buttons frame the 16-cell mosaic (5..8).
    static constexpr int OM_BTNS[9][4] = {
        {12, 378, 48, 414},    {33, 417, 69, 453},    {71, 440, 107, 476},
        {117, 442, 153, 478},  {89, 375, 148, 426},
        {14, 32, 129, 87},     {14, 273, 129, 328},
        {515, 32, 630, 87},    {515, 273, 630, 328},
    };
    // 16 track titles from .data 0x4212f4..0x4213f0: the ctor 0x4116de
    // copies them in reverse into [obj+0x574+idx*0x40], so index 0
    // ([obj+0x56c], physical track 2) = 綾－string－ ... index 15 = 断片
    static constexpr const char* OM_TITLES[16] = {
        "綾－string－",       "日常－a day－",    "楽観－walking－",
        "月光－plain－",      "愛染－family－",   "淫猥－pimp－",
        "獣欲－desires－",    "怖気－childish－", "惑乱－stray－",
        "黙思－silent－",     "危機－escape－",   "追憶－memory－",
        "不調－incomplete－", "憤怒－indignation－", "保留－hold－",
        "断片－piece－",
    };
    int omake_btn_at(int x, int y) const {
        for (int i = 0; i < 9; i++)
            if (x >= OM_BTNS[i][0] && x < OM_BTNS[i][2] &&
                y >= OM_BTNS[i][1] && y < OM_BTNS[i][3])
                return i;
        return -1;
    }
    // LBUTTONUP actions (0x4128d0, table 0x4129e4): PREV posts 0x41f
    // (0x411f8d: CDS, idx--, replay if playing), NEXT posts 0x41e
    // (0x411fc0: CDS, idx++), STOP 0x41294f, EXIT 0x41296d (CDS +
    // fade-close), PLAY 0x4129ac (CDP idx+2 loop, [obj+0x570]=1) — all
    // through the CDP/CDS script handlers 0x40a0d0/0x40a130 on the
    // global interpreter object, NOT a separate MCI path.
    int omake_btn_action(int b) {
        switch (b) {
        case 0:  // PREV
            audio.stop_bgm();
            if (cd_idx > 0) {
                cd_idx--;
                if (cd_playing) bgm_play(cd_idx + 2, true);
            }
            return 0;
        case 1:  // NEXT
            audio.stop_bgm();
            if (cd_idx < 15) {
                cd_idx++;
                if (cd_playing) bgm_play(cd_idx + 2, true);
            }
            return 0;
        case 2:  // STOP
            cd_playing = false;
            audio.stop_bgm();
            return 0;
        case 3:  // EXIT: CDS + fade-close
            cd_playing = false;
            audio.stop_bgm();
            return 1;
        case 4:  // PLAY: nothing when already playing ([obj+0x570])
            if (!cd_playing) {
                bgm_play(cd_idx + 2, true);
                cd_playing = true;
            }
            return 0;
        default:  // CG pages 1..4 (0-based): flipped at mouse-down already
                  // (0x412688); the release re-set is idempotent
            cg_page = b - 5;
            return 0;
        }
    }

    // ---------------- selector event loop (blocks until chosen) ------------
    // system-screen input (types 12..15), shared by run_selector and the
    // flowtest's direct event injection: 0 = keep waiting, 1 = close the
    // screen (戻る/ESC), 2 = a save was loaded from the type-14 list
    int handle_sys_event(const SDL_Event& e) {
        // the 戻る button closes (types 13..15); type 12 has no button
        if (e.type == SDL_MOUSEMOTION) {
            bool inside = e.motion.x >= SB_X && e.motion.x < SB_X + SB_W &&
                          e.motion.y >= SB_Y && e.motion.y < SB_Y + SB_H;
            sys_btn_on = menu_mouse_down && inside;
            // type-12 player: the pressed flag follows the cursor while
            // the button is held (0x412860: flag = mouse-down && PtInRect
            // per button, redraw each move) — dragging off the button
            // releases it visually; only the five player buttons participate
            if (sys_screen == 12 && sys_pbtn >= 0) {
                int b = omake_btn_at(e.motion.x, e.motion.y);
                sys_pbtn = (b >= 0 && b < 5) ? b : -1;
            }
        }
        if (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == 1) {
            menu_mouse_down = true;
            sys_btn_on = e.button.x >= SB_X && e.button.x < SB_X + SB_W &&
                         e.button.y >= SB_Y && e.button.y < SB_Y + SB_H;
            // type-14: remember the pill under the press (click = press +
            // release over the same slot)
            sys_slot = (sys_screen == 14)
                           ? load_slot_at(e.button.x, e.button.y)
                           : -1;
            // type-12: remember the player/page button under the press
            // (activation on release, like the original 0x4128d0); the CG
            // page flips immediately at mouse-down (0x412688: radio flags
            // [obj+0xcf4..0xd00] + mosaic offset [obj+0x978] = page*16)
            sys_pbtn = (sys_screen == 12)
                           ? omake_btn_at(e.button.x, e.button.y)
                           : -1;
            if (sys_pbtn >= 5) cg_page = sys_pbtn - 5;
        }
        if (e.type == SDL_MOUSEBUTTONUP && e.button.button == 1) {
            bool was_on = sys_btn_on;
            menu_mouse_down = false;
            sys_btn_on = false;
            if (was_on) return 1;
            // type-14 list: releasing over a held occupied pill raises the
            // lf-001 confirm (original: 0x40c1a0 'load' -> YES = 0x408220);
            // empty pills stay inert like the original's greyed items
            if (sys_screen == 14 && sys_slot >= 0 &&
                load_slot_at(e.button.x, e.button.y) == sys_slot &&
                slot_cache[sys_slot].exists) {
                confirm_kind = 1;       // lf-001 «load?»
                confirm_slot = sys_slot + 1;
                confirm_on_yes = false;
                overlay = Ov::Confirm;
            }
            // type-12 player: activate when released over the held
            // button (press-drag-release, original 0x4128d0; the flag is
            // consumed either way so the pressed frame never sticks)
            if (sys_screen == 12 && sys_pbtn >= 0) {
                int held = sys_pbtn;
                sys_pbtn = -1;
                if (omake_btn_at(e.button.x, e.button.y) == held)
                    return omake_btn_action(held);
            }
            sys_slot = -1;
        }
        if (e.type == SDL_KEYDOWN) {
            // system screens: ESC closes; the config screen also takes the
            // settings keys (see draw_selector)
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
                    // 効果音 (SE) only — BGM has its own toggle
                    cfg_sound = !cfg_sound;
                } else if (k.sym == SDLK_b) {
                    cfg_bgm = !cfg_bgm;
                    if (cfg_bgm) {
                        if (cur_cd_track > 1) bgm_play(cur_cd_track, true);
                    } else {
                        audio.stop_bgm();
                    }
                } else if (k.sym >= SDLK_1 && k.sym <= SDLK_4) {
                    cfg_speed = k.sym - SDLK_1;
                }
            }
        }
        return 0;
    }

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
                // the type-14 load list raises the lf-001 confirm dialog
                // (0x40c1a0 'load' -> 0x408220 load, like the cascade);
                // once YES has loaded, leave for the restored position
                if (overlay != Ov::None) {
                    handle_overlay_event(e);
                    if (overlay == Ov::None && just_loaded) {
                        just_loaded = false;
                        return 2;
                    }
                    continue;
                }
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
                // ---- system screens: shared handler (see handle_sys_event)
                if (sys_screen) {
                    int r = handle_sys_event(e);
                    if (r) return r;
                    if (e.type == SDL_KEYDOWN) continue;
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

static bool find_font(const std::string& arg, std::string& out);

// Canonical absolute path (realpath/_fullpath) for dir dedup; on failure
// the raw string is returned as-is.
static std::string real_path(const std::string& p) {
    char buf[4096];
#ifdef _WIN32
    if (_fullpath(buf, p.c_str(), sizeof buf)) return buf;
#else
    if (::realpath(p.c_str(), buf)) return buf;
#endif
    return p;
}

// Existing asset dirs that carry bundled fonts (exe dir first — cmake puts
// the binary in build/ while assets stay in engine/assets/ — then the CWD
// variants), deduped by canonical path, only ones that exist. Order
// matters: the first dir wins, mirroring the candidate order in
// find_font below.
static std::vector<std::string> asset_font_dirs() {
    const std::string exed = exe_dir();
    const std::string raw[] = {
        exed + "assets/",
        exed + "../engine/assets/",
        exed + "../assets/",
        "assets/",
        "engine/assets/",
    };
    std::vector<std::string> out, canon;
    for (const auto& d : raw) {
        if (d.empty() || !file_exists(d)) continue;
        std::string c = real_path(d);
        bool dup = false;
        for (const auto& o : canon)
            if (o == c) { dup = true; break; }
        if (dup) continue;
        canon.push_back(c);
        out.push_back(c);
    }
    return out;
}

static bool is_font_ext(const std::string& name) {
    return ends_with_ci(name, ".ttf") || ends_with_ci(name, ".otf") ||
           ends_with_ci(name, ".ttc");
}

static long file_size_bytes(const std::string& path) {
    struct stat st;
    if (::stat(path.c_str(), &st) != 0) return -1;
    return (long)st.st_size;
}

// Resolve a bare font name — "NotoSansJP-SemiBold", "ipam",
// "notosansjp-medium.ttf" — against the bundled asset dirs
// (case-insensitive, extension optional). Anything that looks like a path
// (contains '/' or '\') is rejected: paths are handled by find_font itself.
static bool find_font_by_name(const std::string& arg, std::string& out) {
    std::string key = to_lower(arg);
    if (key.empty() || key.find('/') != std::string::npos ||
        key.find('\\') != std::string::npos)
        return false;
    static const char* exts[] = {".ttf", ".otf", ".ttc"};
    for (const auto& dir : asset_font_dirs()) {
        DirIndex idx;
        idx.scan(dir);
        std::string hit = idx.find(key);
        if (hit.empty() && key.rfind('.') == std::string::npos) {
            for (const char* e : exts) {
                hit = idx.find(key + e);
                if (!hit.empty()) break;
            }
        }
        if (!hit.empty()) { out = hit; return true; }
    }
    return false;
}

// --font-list: every font bundled in the asset dirs (first match wins —
// a name shadowed in an earlier dir is hidden), plus FGOS_FONT if set.
static void print_font_list() {
    auto dirs = asset_font_dirs();
    std::printf("fgos: font search dirs (first match wins):\n");
    for (const auto& d : dirs) std::printf("  %s\n", d.c_str());
    if (dirs.empty())
        std::printf("  (no assets/ dir found next to the binary or in the CWD)\n");
    std::printf("fgos: bundled fonts:\n");
    bool any = false;
    std::vector<std::string> seen;   // lowercased basenames, dedup across dirs
    for (const auto& d : dirs) {
        DirIndex idx;
        idx.scan(d);
        for (const auto& kv : idx.entries()) {
            if (!is_font_ext(kv.first)) continue;
            std::string base = kv.second.substr(kv.second.rfind('/') + 1);
            std::string low = to_lower(base);
            bool dup = false;
            for (const auto& s : seen)
                if (s == low) { dup = true; break; }
            if (dup) continue;
            seen.push_back(low);
            long n = file_size_bytes(kv.second);
            std::printf("  %-28s %8ld KB   %s\n", base.c_str(),
                        n < 0 ? 0 : n / 1024, kv.second.c_str());
            any = true;
        }
    }
    if (!any) std::printf("  (none — pass --font PATH to use any system TTF/OTF/TTC)\n");
    const char* env = std::getenv("FGOS_FONT");
    if (env && *env) std::printf("fgos: FGOS_FONT=%s (overrides the default pick)\n", env);
    std::printf("fgos: use --font NAME (e.g. --font NotoSansJP-SemiBold) or --font PATH\n");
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
        exed + "../engine/assets/ipam.ttf",         // exe in build/ (cmake)
        exed + "../assets/ipam.ttf",                 // exe in a sibling dir
        "assets/ipam.ttf",                           // CWD = engine/
        "engine/assets/ipam.ttf",                    // CWD = repo root
        // Noto Sans JP static cuts (translated-build default): the JP
        // mincho stays first for the untranslated game; Cyrillic needs
        // a face that has it — ipam has none. Medium/SemiBold for a
        // denser look than the VF's default instance (wght=100!). Pass
        // --font / FGOS_FONT to pick explicitly.
        exed + "assets/NotoSansJP-Medium.ttf",
        exed + "../engine/assets/NotoSansJP-Medium.ttf",
        "assets/NotoSansJP-Medium.ttf",
        "engine/assets/NotoSansJP-Medium.ttf",
        exed + "assets/NotoSansJP-SemiBold.ttf",
        "../engine/assets/NotoSansJP-SemiBold.ttf",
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
    // --font accepts a real path OR a bare name of a bundled asset font
    // (find_font_by_name: "NotoSansJP-SemiBold" == "notosansjp-medium.ttf").
    // FGOS_FONT env goes through the same resolution.
    if (!arg.empty()) {
        if (file_exists(arg)) { out = arg; return true; }
        if (find_font_by_name(arg, out)) return true;
        std::fprintf(stderr,
                     "fgos: font '%s' not found (use --font-list to see the "
                     "bundled fonts); trying the default search\n",
                     arg.c_str());
    }
    const char* env = std::getenv("FGOS_FONT");
    if (env && *env) {
        if (file_exists(env)) { out = env; return true; }
        if (find_font_by_name(env, out)) return true;
    }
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
    int load_slot = 0, font_px = 24, save_slot = 0;
    bool savetest = false, flowtest = false, font_bold = false;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
        if (a == "--gamedir") game_dir = next();
        else if (a == "--font") font_arg = next();
        else if (a == "--font-size")   // NVL font px, 16..27 (13 lines ×
            font_px = std::max(16,     // 5/4 pitch must stay above the 456px
                std::min(27, std::atoi(next().c_str())));   // toolbar)
        else if (a == "--font-bold") font_bold = true;
        else if (a == "--font-list") {
            print_font_list();
            return 0;
        }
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
        else if (a == "--save-slot") save_slot = std::atoi(next().c_str());
        else if (a == "--savetest") savetest = true;
        else if (a == "--flowtest") flowtest = true;
        else if (a == "--help") {
            std::printf("fgos [--gamedir DIR] [--entry NAME] [--dialect auto|fgos|cc] "
                        "[--encoding auto|cp932|cp1251] [--font TTF|NAME] [--font-size 16-27] "
                        "[--font-bold] [--font-list] [--headless N] "
                        "[--scale N] [--screenshot-dir DIR] [--surname X] [--given Y] [--delay ms] "
                        "[--menu-choice 1-6] [--load-slot N] [--savetest] [--flowtest]\n"
                        "  --font: TTF/OTF/TTC path, or a bare name of a font bundled in"
                        " engine/assets (case-insensitive, extension optional)\n"
                        "  --font-list: list the bundled fonts with their paths and exit\n"
                        "  --font-size: NVL text px (default 24; pitch = px*5/4, the original's "
                        "24px/30px)\n"
                        "  --font-bold: faux-bold NVL glyphs (3px dilate, antialiasing kept)\n"
                        "  --menu-choice: headless only — first main-menu pick\n"
                        "  (2=load 3=omake 4=config 5=help) to smoke-test screens\n"
                        "  --load-slot N: load ./System/GAMEn.sav right after boot\n"
                        "  --save-slot N: headless only — run to the first wait and\n"
                        "  save slot N (deterministic file for format checks)\n"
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
    if (!host.shot_dir.empty()) mkpath(host.shot_dir);   // syscalls, no shell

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
    // text window uses (choice lines measured at a 30px pitch). The
    // pitch follows --font-size at the same 5/4 ratio (24→30 like the
    // original); the toolbar at y=456 caps the usable range at 27px.
    // --font-bold = RENDER_AA_BOLD (faux-bold dilate, antialiased edges —
    // RENDER_BOLD's bitmap snap would look rough at NVL sizes).
    if (!host.font.load(font_path, (float)font_px, font_px * 5 / 4,
                        font_bold ? Font::RENDER_AA_BOLD : Font::RENDER_AA)) {
        std::fprintf(stderr, "fgos: cannot load font %s\n", font_path.c_str());
        return 2;
    }
    std::printf("fgos: font %s @ %.0fpx (line %d%s)\n",
                font_path.c_str(), host.font.size(), host.font.line_height(),
                font_bold ? ", bold" : "");

    // SDL init
    if (host.headless) SDL_SetHint(SDL_HINT_VIDEODRIVER, "dummy");
    // Upscale smoothing: the default sampler is nearest-neighbour, so a
    // fullscreen stretch of the 640x480 framebuffer shows hard pixel
    // blocks on text. Linear is the readable default; FGOS_SCALE_QUALITY
    // = 0|nearest|1|linear|2|best overrides (0 = the old crunchy look).
    // Set before any renderer/texture exists — the hint binds at texture
    // creation time.
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "1");
    if (const char* q = std::getenv("FGOS_SCALE_QUALITY"))
        SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, q);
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
    // save/load/quit/title confirm archives (svf-/lf-/qf-/tf- sprites)
    {
        struct { FGFArchive* arc; const char* name; } conf_arch[4] = {
            {&host.save_fgf, "save"}, {&host.load_fgf, "load"},
            {&host.quit_fgf, "quit"}, {&host.title_fgf, "title"}};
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
    host.root_dir.scan(game_dir);         // opening.avi / MVP "<name>.avi"
    std::printf("fgos: event.fgf: %zu entries, sound: %zu files, cdda: %zu tracks, cc-se: %zu\n",
                host.event_fgf.entries().size(), host.sound_dir.entries().size(),
                host.cdda_dir.entries().size(), host.se_dir.entries().size());
    host.audio.init();

    // Boot opening — the FGOS WinMain plays "opening.avi" right after
    // creating the main window, before anything else (@0x40957d: class
    // "MOVIE" child 320x240 at (160,120), blocking pump; LMB skips). CC
    // boots differently (cc.exe) and its movies come via MVP, so this
    // is FGOS-only. FGOS_NO_MOVIE=1 skips it (port convenience — the
    // original has no opt-out).
    if (!cc_mode && getenv("FGOS_NO_MOVIE") == nullptr) {
        std::string opening = host.root_dir.find("opening.avi");
        if (!opening.empty()) host.play_movie(opening, false, false);
        if (host.quit_requested) return 0;
    }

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
        // save-slot data: mincho ~14px like the original's GDI menu text
        // (MS Mincho is the game's only font, FORMATS §3.2.2); the type-14
        // list uses ~16px labels + 13px data (the data must fit the pill —
        // the user's requested fix; the PC's own time overflows)
        host.font_slot.load(font_path, 14.0f, 16, Font::RENDER_AA);
        host.font_slot_big.load(font_path, 16.0f, 18, Font::RENDER_AA);
        host.font_slot_s.load(font_path, 13.0f, 15, Font::RENDER_AA);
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

    // ---- headless: deterministic save for external format checks (QA) ----
    if (save_slot > 0 && host.headless) {
        StepResult r = StepResult::Continue;
        while (r == StepResult::Continue) r = interp.step();
        host.save_game(save_slot);
        std::printf("SAVESLOT %d: saved %s node %d, %zu page lines\n",
                    save_slot, interp.current_file().c_str(),
                    interp.node_index(), host.nvl.size());
        return 0;
    }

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
        // + a page the CP932 records cannot carry: Cyrillic punctuation
        // (—/…/«» have no CP932 codepoints) and lines over 83 CP932 bytes
        // truncate mid-word — the UTF-8 extension block must restore all
        // of it verbatim (a real save showed «...не стоит. Пер» cut at
        // exactly 83 bytes and «?» for «—»/«…»)
        const std::u32string hard[] = {
            utf8_to_utf32("—Эмаль… «ёЁ» — самая синяя в мире, не так ли?!"),
            utf8_to_utf32("Сироки, я считаю, что торопиться не стоит: перед "
                          "завершив базовые исследования, слишком опасно "
                          "рисковать — мы не получим полезных данных."),
        };
        host.nvl.clear();
        for (const auto& t : hard) host.nvl.push_back({t, false});
        host.save_game(99);
        host.nvl.clear();
        ok = ok && host.load_game(99) && host.nvl.size() == 2 &&
             host.nvl[0].text == hard[0] && host.nvl[1].text == hard[1];
        std::remove(host.sav_path("GAME99.sav").c_str());
        std::printf("SAVTEST %s: %s node %d, %zu page lines, %s\n",
                    ok ? "PASS" : "FAIL", script.c_str(), node, lines,
                    ok ? "lossy-page roundtrip ok" : "LOSSY PAGE LOST TEXT");
        return ok ? 0 : 1;
    }

    // ---- headless: context-menu flow test (real event chains) ----
    // The overlay screenshots set overlay states directly; this drives the
    // actual handle_overlay_event paths — hover, click, confirm — that the
    // windowed build uses, and verifies each chain end to end.
    if (flowtest && host.headless) {
        StepResult r = StepResult::Continue;
        while (r == StepResult::Continue) r = interp.step();
        int fails = 0, cases = 0;
        auto check = [&](const char* name, bool ok) {
            cases++;
            if (!ok) {
                fails++;
                std::printf("  FAIL: %s\n", name);
            }
        };
        auto send = [&](Uint32 type, int x, int y, uint8_t btn = 1) {
            SDL_Event e;
            std::memset(&e, 0, sizeof e);
            e.type = type;
            if (type == SDL_MOUSEMOTION) {
                e.motion.x = x;
                e.motion.y = y;
            } else {
                e.button.button = btn;
                e.button.x = x;
                e.button.y = y;
            }
            host.handle_overlay_event(e);
        };
        auto click = [&](int x, int y) {
            send(SDL_MOUSEMOTION, x, y);
            send(SDL_MOUSEBUTTONDOWN, x, y);
            send(SDL_MOUSEBUTTONUP, x, y);
        };
        // reference state at the first reading wait
        std::string ref_script = interp.current_file();
        int ref_node = interp.node_index();
        size_t ref_lines = host.nvl.size();

        // ---- T1: セーブ slot 3 through the full cascade chain ----
        // menu at (100,100): the 360-wide cascade fits flush right
        host.open_ctx_menu(100, 100);
        send(SDL_MOUSEMOTION, 150, 100 + 4 * 20 + 10);   // hover セーブ
        check("hover セーブ opens slot cascade",
              host.ctx_open == 4 && host.ov_slot_mode == 1 &&
                  host.overlay == GameHost::Ov::Ctx);
        // cascade marble: {200, 180, 310, 200}; slot row 2 = ファイル 3
        int sx = 200 + 180, sy = 180 + 2 * 20 + 10;
        click(sx, sy);
        check("click slot 3 -> Confirm",
              host.overlay == GameHost::Ov::Confirm && host.confirm_kind == 0 &&
              host.confirm_slot == 3);
        click(200 + 10 + 50, 292 + 12);             // YES center
        check("YES -> saved, menu closed",
              host.overlay == GameHost::Ov::None);
        host.nvl.clear();
        check("GAME3.sav content restores state",
              host.load_game(3) && host.nvl.size() == ref_lines &&
              interp.current_file() == ref_script &&
              interp.node_index() == ref_node);

        // ---- T2: ロード slot 3 through the cascade ----
        host.open_ctx_menu(100, 100);
        send(SDL_MOUSEMOTION, 150, 100 + 5 * 20 + 10);   // hover ロード
        check("hover ロード opens slot cascade",
              host.ctx_open == 5 && host.ov_slot_mode == 2);
        click(sx, 200 + 2 * 20 + 10);   // row 2, load cascade top=200
        check("click slot 3 -> Confirm(load)",
              host.overlay == GameHost::Ov::Confirm && host.confirm_kind == 1);
        host.just_loaded = false;
        click(200 + 10 + 50, 292 + 12);
        check("YES -> loaded",
              host.overlay == GameHost::Ov::None && host.just_loaded &&
              host.nvl.size() == ref_lines);
        std::remove(host.sav_path("GAME3.sav").c_str());

        // ---- T3: ヘルプ (selector runs headless, state must reset) ----
        host.open_ctx_menu(300, 200);
        click(350, 200 + 6 * 20 + 10);
        check("click ヘルプ -> back to scene",
              host.overlay == GameHost::Ov::None && host.sys_screen == 0);

        // ---- T4: 終了 -> tf-001 confirm -> YES returns to title ----
        host.open_ctx_menu(300, 200);
        click(350, 200 + 7 * 20 + 10);
        check("click 終了 -> Confirm(title)",
              host.overlay == GameHost::Ov::Confirm && host.confirm_kind == 3);
        host.to_title = false;
        click(200 + 10 + 50, 292 + 12);
        check("YES -> to title requested",
              host.overlay == GameHost::Ov::None && host.to_title &&
                  !host.quit_requested);
        host.to_title = false;

        // ---- T5: NO button cancels the title return ----
        host.open_ctx_menu(300, 200);
        click(350, 200 + 7 * 20 + 10);
        click(200 + 130 + 50, 292 + 12);            // NO center
        check("NO -> cancel", host.overlay == GameHost::Ov::None &&
                                  !host.to_title && !host.quit_requested);

        // ---- T5b: window-close quit (qf-001) -> YES quits ----
        host.confirm_kind = 2;                      // the X-button path
        host.confirm_slot = 0;
        host.confirm_on_yes = false;
        host.overlay = GameHost::Ov::Confirm;
        click(200 + 10 + 50, 292 + 12);
        check("quit confirm YES -> quit requested",
              host.overlay == GameHost::Ov::None && host.quit_requested &&
                  !host.to_title);
        host.quit_requested = false;

        // ---- T6: cascade options still apply through events ----
        host.open_ctx_menu(300, 200);
        send(SDL_MOUSEMOTION, 350, 200 + 3 * 20 + 10);   // hover BGM
        check("hover BGM opens panel", host.ctx_open == 3);
        click(460, 200 + 3 * 20 + 2 + 20 + 10);     // OFF row of the panel
        check("BGM OFF applies, menu stays",
              !host.cfg_bgm && host.overlay == GameHost::Ov::Ctx);
        click(460, 200 + 3 * 20 + 2 + 10);          // ON row
        check("BGM ON applies", host.cfg_bgm);

        // ---- T7: right-click closes the menu ----
        send(SDL_MOUSEBUTTONDOWN, 350, 290, 3);
        check("right-click closes", host.overlay == GameHost::Ov::None);

        // ---- T8: fullscreen load list (window type 14, the main menu's
        // つづきから): pills render text + the green sphere, a click on an
        // occupied pill raises lf-001 and YES loads ----
        {
            // open the screen the way the script does (show_menu 14);
            // headless run_selector returns at once, so drive the state
            // directly like the overlay tests do. T2 removed GAME3.sav —
            // save it fresh so the occupied-pill path has data
            host.save_game(3);
            host.sys_screen = 14;
            host.refresh_slot_cache();
            check("T8 slot cache: GAME3.sav exists after a fresh save",
                  host.slot_cache[2].exists);
            // occupied pill (FILE03): green sphere branch + text drawn
            // without crashing — verify via the hit test geometry
            check("T8 pill hit test",
                  host.load_slot_at(47 + 100, 105 + 2 * 50 + 10) == 2 &&
                  host.load_slot_at(343 + 100, 105 + 10) == 5 &&
                  host.load_slot_at(47 + 100, 105 + 10) == 0 &&
                  host.load_slot_at(10, 10) == -1);
            // click FILE03: press + release over the pill -> lf-001
            send(SDL_MOUSEBUTTONDOWN, 47 + 100, 105 + 2 * 50 + 10);
            send(SDL_MOUSEBUTTONUP, 47 + 100, 105 + 2 * 50 + 10);
            check("T8 occupied pill -> Confirm(load)",
                  host.overlay == GameHost::Ov::Confirm &&
                  host.confirm_kind == 1 && host.confirm_slot == 3);
            host.just_loaded = false;
            click(200 + 10 + 50, 292 + 12);         // YES
            check("T8 YES -> loaded from the list",
                  host.overlay == GameHost::Ov::None && host.just_loaded &&
                  host.nvl.size() == ref_lines);
            host.just_loaded = false;
            // empty pill: inert, no confirm
            send(SDL_MOUSEBUTTONDOWN, 47 + 100, 105 + 3 * 50 + 10);
            send(SDL_MOUSEBUTTONUP, 47 + 100, 105 + 3 * 50 + 10);
            check("T8 empty pill stays inert",
                  host.overlay == GameHost::Ov::None &&
                  !host.slot_cache[3].exists);
            host.sys_screen = 0;
            std::remove(host.sav_path("GAME3.sav").c_str());
        }

        // ---- T9: cascade placement + hover highlight + LMB dismiss ----
        {
            // menu opened low (the text-window area, the common case):
            // the slot cascade slides up just enough to fit — panel top
            // at H-201 = 279, not the old full flip to item_top-201
            host.open_ctx_menu(300, 320);   // clamps to (300,320)
            send(SDL_MOUSEMOTION, 350, 320 + 5 * 20 + 10);  // hover ロード
            SDL_Rect cb = host.ctx_sub_rect();
            check("T9 low menu: cascade slides to the screen bottom",
                  cb.y == 480 - 201 && host.ctx_open == 5);
            // hover slot row 2 inside it: the white-label strip state
            send(SDL_MOUSEMOTION, cb.x + 180, cb.y + 2 * 20 + 10);
            check("T9 hover slot row sets sub_sel",
                  host.sub_sel == 2 && host.ov_sel == 5);
            // LMB outside the menu and panel: dismisses (TrackPopupMenu)
            send(SDL_MOUSEBUTTONDOWN, 60, 60);
            send(SDL_MOUSEBUTTONUP, 60, 60);
            check("T9 LMB outside closes the menu",
                  host.overlay == GameHost::Ov::None &&
                  host.ctx_open == -1 && host.sub_sel == -1);
            // LMB on a menu row still works: reopen, press ヘルプ row
            host.open_ctx_menu(300, 200);
            send(SDL_MOUSEBUTTONDOWN, 350, 200 + 6 * 20 + 10);
            send(SDL_MOUSEBUTTONUP, 350, 200 + 6 * 20 + 10);
            check("T9 LMB inside still routes rows",
                  host.overlay == GameHost::Ov::None && host.sys_screen == 0);
        }

        // ---- T10: WM window fade math ----
        {
            // known fill, then the ±0x10 tick math directly: fade-in
            // shows min(v, (v&0xf) + 16*t), fade-out max(v - 16*t, 0)
            host.wm_fade = GameHost::WmFade::None;
            host.compose_frame();
            SDL_FillRect(host.frame, nullptr,
                         SDL_MapRGBA(host.frame->format, 200, 100, 50, 255));
            auto px = [&]() {
                return ((Uint32*)host.frame->pixels)
                    [100 * host.frame->w + 320];
            };
            Uint32 full = px();
            check("T10 fill setup", ((full >> 16) & 0xFF) == 200 &&
                                       ((full >> 8) & 0xFF) == 100 &&
                                       (full & 0xFF) == 50);
            // fade-in, tick 0 -> channels (8, 4, 2) = target&15
            host.wm_fade = GameHost::WmFade::In;
            host.wm_fade_start = SDL_GetTicks();
            host.apply_wm_fade();
            Uint32 p = px();
            check("T10 fade-in tick 0 = target&15",
                  host.wm_fade == GameHost::WmFade::In &&
                      ((p >> 16) & 0xFF) == 8 && ((p >> 8) & 0xFF) == 4 &&
                      (p & 0xFF) == 2);
            // tick 5 -> (88, 84, 50): 200->min(200,88), 100->min(100,84),
            // 50 -> min(50,82) clamps at the target
            SDL_FillRect(host.frame, nullptr, full);
            host.wm_fade_start =
                SDL_GetTicks() - 5 * GameHost::FADE_TICK_MS - 25;
            host.apply_wm_fade();
            p = px();
            check("T10 fade-in tick 5 lift",
                  ((p >> 16) & 0xFF) == 88 && ((p >> 8) & 0xFF) == 84 &&
                      (p & 0xFF) == 50);
            // past tick 15 the fade clears itself and the frame is intact
            SDL_FillRect(host.frame, nullptr, full);
            host.wm_fade_start =
                SDL_GetTicks() - 16 * GameHost::FADE_TICK_MS;
            host.apply_wm_fade();
            p = px();
            check("T10 fade ends after 15 ticks",
                  host.wm_fade == GameHost::WmFade::None && p == full);
            // fade-out, tick 5 -> (120, 20, 0)
            host.wm_fade = GameHost::WmFade::Out;
            host.wm_fade_start =
                SDL_GetTicks() - 5 * GameHost::FADE_TICK_MS - 25;
            host.apply_wm_fade();
            p = px();
            check("T10 fade-out tick 5 crush",
                  ((p >> 16) & 0xFF) == 120 && ((p >> 8) & 0xFF) == 20 &&
                      (p & 0xFF) == 0);
            host.wm_fade = GameHost::WmFade::None;
            // headless wm_fade_run is a no-op — tests stay deterministic
            host.wm_fade_run(GameHost::WmFade::In);
            check("T10 headless fade run skipped",
                  host.wm_fade == GameHost::WmFade::None);
        }

        // ---- T11: omake CD player (type 12) — the real button chain ----
        // Selector loops are headless no-ops, so drive the screen state
        // directly; the clicks go through the real press-drag-release
        // path (handle_sys_event -> omake_btn_at/action). Rect centers
        // from the window ctor 0x411aba.
        {
            host.sys_screen = 12;   // entry reset = ctor 0x4116d8
            host.cd_idx = 0;
            host.cd_playing = false;
            check("T11 title row matches track",
                  host.omake_btn_at(100, 390) == 4 &&
                      std::strcmp(GameHost::OM_TITLES[host.cd_idx],
                                  "綾－string－") == 0);
            click(100, 390);   // PLAY (89..148, 375..426)
            check("T11 PLAY -> track 2, playing",
                  host.cd_playing && host.cur_cd_track == 2);
            click(45, 430);    // NEXT (33..69, 417..453)
            check("T11 NEXT -> track 3", host.cur_cd_track == 3);
            click(25, 396);    // PREV (12..48, 378..414)
            check("T11 PREV -> track 2, still playing",
                  host.cur_cd_track == 2 && host.cd_playing);
            click(89, 458);    // STOP (71..107, 440..476)
            check("T11 STOP", !host.cd_playing);
            click(135, 460);   // EXIT (117..153, 442..478)
            check("T11 EXIT keeps music stopped",
                  !host.cd_playing && host.cur_cd_track == 2);
            // stray release outside the held button must not fire
            send(SDL_MOUSEBUTTONDOWN, 100, 390);
            send(SDL_MOUSEBUTTONUP, 300, 300);
            check("T11 drag-off does not activate",
                  !host.cd_playing && host.cur_cd_track == 2);
            host.sys_screen = 0;
            host.sys_pbtn = -1;
        }

        std::printf("FLOWTEST %s: %d/%d cases\n",
                    fails ? "FAIL" : "PASS", cases - fails, cases);
        return fails ? 1 : 0;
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
                    // exercise the open-at-click path: a low-right click
                    // point, clamped against the screen edge
                    host.open_ctx_menu(660, 380);   // clamps to (540, 320)
                    host.ov_sel = 4;             // hover セーブ
                    host.screenshot("ov_menu");
                    host.overlay = GameHost::Ov::None;
                    host.open_ctx_menu(480, 120);   // free-floating position
                    host.screenshot("ov_menu_pos");
                    // hover cascades: settings items open option panels
                    // (sf-023) flush right of the menu at the hovered row
                    host.open_ctx_menu(200, 100);
                    host.ov_sel = 3;             // BGM -> ON/OFF panel
                    host.ctx_open = 3;
                    host.screenshot("ov_sub_bgm");
                    host.ov_sel = 1;             // メッセージ -> 4 speeds
                    host.ctx_open = 1;
                    host.screenshot("ov_sub_msg");
                    host.ov_sel = 0;             // スクリーン -> fullscreen/window
                    host.ctx_open = 0;
                    host.screenshot("ov_sub_scr");
                    host.ov_sel = 3;             // hover OFF inside the BGM
                    host.ctx_open = 3;           // panel: col1 tint over the
                    host.sub_sel = 1;            // dim base, ON keeps the check
                    host.screenshot("ov_sub_hover");
                    host.sub_sel = -1;
                    host.overlay = GameHost::Ov::None;
                    // slot cascades: hovering セーブ/ロード opens the
                    // 10-slot list (the 310x200 marble strip panel)
                    host.open_ctx_menu(60, 100);
                    host.ov_sel = 4;             // セーブ -> save slots
                    host.ctx_open = 4;
                    host.ov_slot_mode = 1;
                    host.refresh_slot_cache();
                    host.sub_sel = 0;            // hover ファイル 1
                    host.screenshot("ov_slots_save");
                    // load cascade replicating the PC reference capture:
                    // menu at (288,277) -> panel slides to the right
                    // screen edge (x=329); with the menu this low the
                    // panel slides up just enough to fit (top = 279)
                    host.open_ctx_menu(288, 277);
                    host.ov_sel = 5;             // ロード -> load slots
                    host.ctx_open = 5;
                    host.ov_slot_mode = 2;
                    host.refresh_slot_cache();
                    host.sub_sel = 2;            // hover ファイル 3
                    host.screenshot("ov_slots_load");
                    // the PC hover capture: menu at the bottom of the
                    // screen, cascade low, ファイル 1 hovered — its label
                    // strip comes from sf-026 (white) and the data text
                    // draws white
                    host.open_ctx_menu(300, 320);
                    host.ov_sel = 5;
                    host.ctx_open = 5;
                    host.ov_slot_mode = 2;
                    host.sub_sel = 0;            // hover ファイル 1
                    host.screenshot("ov_slots_hover");
                    host.ctx_open = host.sub_sel = -1;
                    host.overlay = GameHost::Ov::None;
                    host.confirm_kind = 0;
                    host.confirm_slot = 1;
                    host.overlay = GameHost::Ov::Confirm;
                    host.screenshot("ov_confirm");
                    host.confirm_kind = 3;       // «Return "Main Title"?»
                    host.overlay = GameHost::Ov::Confirm;
                    host.screenshot("ov_confirm_title");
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

    // ---- game session — re-entered when the player returns to the title
    // (終了 -> tf-001 «Return "Main Title"?» YES): a fresh interpreter run
    // of the entry script, whose :HEAD shows the main menu again
    for (bool again = false;; again = true) {
    if (again) {
        host.to_title = false;
        host.overlay = GameHost::Ov::None;
        host.nvl.clear();
        host.text_hidden = false;
        host.auto_mode = false;
        host.just_loaded = false;
        host.sys_screen = 0;
        host.quit_requested = false;
        if (!interp.boot(game_dir, entry_arg, dialect, enc)) {
            std::fprintf(stderr, "fgos: cannot reload entry script '%s'\n",
                         entry_arg.c_str());
            return 1;
        }
        host.show_toolbar = interp.dialect() != Dialect::CC;
    }
    StepResult r = StepResult::Continue;
    for (;;) {
        if (r == StepResult::Ended) break;
        if (host.to_title) break;   // tf-001 YES: back to the title screen
        // a QUIT swallowed inside movie playback (play_movie consumes the
        // event loop while blocking) — honor it here instead of waiting
        // for the next input event
        if (host.quit_requested) {
            host.persist_system_sav();
            return 0;
        }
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
            if (e.type == SDL_QUIT) {
                // the original asks on window close: qf-001
                // «サディスティックメディスンを終了しますか？ Quit
                // "SADISTIC MEDICINE" ?» — plain exit outside menu-able
                // states (mid-fade etc.)
                if (host.overlay == GameHost::Ov::None && host.ctx_allowed) {
                    host.confirm_kind = 2;
                    host.confirm_slot = 0;
                    host.confirm_on_yes = false;
                    host.overlay = GameHost::Ov::Confirm;
                    continue;
                }
                host.persist_system_sav();
                return 0;
            }
            // ---- save-system overlays own all input while open ----
            if (host.overlay != GameHost::Ov::None) {
                host.handle_overlay_event(e);
                if (host.quit_requested) {
                    host.persist_system_sav();
                    return 0;
                }
                continue;
            }
            if (e.type == SDL_MOUSEMOTION) {
                host.mouse_x = e.motion.x;
                host.mouse_y = e.motion.y;
            }
            if (e.type == SDL_KEYDOWN) {
                SDL_Keysym k = e.key.keysym;
                if (k.sym == SDLK_ESCAPE) {
                    if (host.ctx_allowed) {
                        // ESC at a reading wait: open the right-click menu
                        // at the last mouse position (centered if none)
                        host.open_ctx_menu(
                            host.mouse_x >= 0 ? host.mouse_x : 320,
                            host.mouse_y >= 0 ? host.mouse_y : 240);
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
                // right click while reading: the menu opens AT the click
                // point, like the PC reference (any screen position)
                host.open_ctx_menu(e.button.x, e.button.y);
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
    if (host.to_title) continue;   // restart the session at the title
    host.present();
    std::printf("fgos: script chain ended (%s), %d steps\n",
                interp.current_file().c_str(), interp.steps_done);
    host.persist_system_sav();
    return 0;
    }
}
