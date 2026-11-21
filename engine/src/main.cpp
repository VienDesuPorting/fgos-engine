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
            // Main menu. The original draws this from system.fgf bitmaps with
            // fixed regions; the skeleton uses a plain vertical menu
            // (labels are placeholders, semantics per start.psf: $I = 1..6).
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

    int name_entry() {
        if (headless) return 1;  // keep default name (？？？)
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

    // ---------------- rendering ----------------
    void compose_frame() {
        SDL_FillRect(frame, nullptr, SDL_MapRGBA(frame->format, 0, 0, 0, 255));
        if (bg) {
            SDL_Rect dst{0, 0, W, H};
            SDL_BlitScaled(bg, nullptr, frame, &dst);
        }
        if (!nvl.empty()) draw_nvl();
        if (sel.active) draw_selector();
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
        if (spr_click[0]) log("ui: sf-001/sf-002 click indicator loaded");
    }

    void blit_glyph(const Font::Glyph& g, int px, int py, uint32_t color) {
        const uint8_t* atlas = font.atlas_data();
        uint32_t* dst = (uint32_t*)frame->pixels;
        int fw = frame->pitch / 4;
        for (int y = 0; y < g.h; y++) {
            int dy = py + g.y0 + y;
            if (dy < 0 || dy >= H) continue;
            for (int x = 0; x < g.w; x++) {
                int dx = px + g.x0 + x;
                if (dx < 0 || dx >= W) continue;
                uint8_t a = atlas[(size_t)(g.ay + y) * font.atlas_w() + g.ax + x];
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

    void draw_text(int x, int y, const std::u32string& s, uint32_t color) {
        int cx = x;
        for (char32_t c : s) {
            const Font::Glyph* g = font.glyph(c);
            if (g) blit_glyph(*g, cx, y, color);
            cx += font.char_advance(c);
        }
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
        }
        // "click to continue" — sf-001/sf-002 banner (original 1998 release
        // UI sprites), blinking at the bottom center
        if (spr_click[0] || spr_click[1]) {
            SDL_Surface* s = spr_click[(SDL_GetTicks() / 400) % 2];
            if (s) {
                SDL_Rect dst{(W - s->w) / 2, H - s->h - 10, s->w, s->h};
                SDL_BlitSurface(s, nullptr, frame, &dst);
            }
        }
    }

    void draw_selector() {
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
        if (headless) return sel.sel + 1;
        for (;;) {
            present();
            SDL_Event e;
            while (SDL_PollEvent(&e)) {
                if (e.type == SDL_QUIT) return sel.sel + 1;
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

int main(int argc, char** argv) {
    std::string game_dir = "SadisticMedicine", font_arg, shot_dir, surname_arg, given_arg;
    std::string entry_arg = "start", dialect_arg = "auto", enc_arg = "auto";
    int headless_clicks = 0, scale = 1, delay_ms = 0;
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
        else if (a == "--dialect") dialect_arg = next();   // auto|fgos|cc
        else if (a == "--encoding") enc_arg = next();      // auto|cp932|cp1251
        else if (a == "--help") {
            std::printf("fgos [--gamedir DIR] [--entry NAME] [--dialect auto|fgos|cc] "
                        "[--encoding auto|cp932|cp1251] [--font TTF] [--headless N] "
                        "[--scale N] [--screenshot-dir DIR] [--surname X] [--given Y] [--delay ms]\n");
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

    // ---- main loop ----
    if (host.headless) {
        host.sel.active = false;
        int clicks = 0;
        StepResult r = StepResult::Continue;
        while (clicks < headless_clicks && interp.steps_done < headless_clicks * 40) {
            r = interp.step();
            if (r == StepResult::Ended) break;
            if (r == StepResult::WaitClick) {
                if (clicks == 0) host.screenshot("first_text");
                else if (clicks < 12) host.screenshot("wait");  // NVL accumulation sequence
                clicks++;
                if (host.autoplay_delay_ms) SDL_Delay(host.autoplay_delay_ms);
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
            r = interp.step();
            continue;
        }
        // WaitClick: render and pump until click
        host.present();
        bool advanced = false;
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_QUIT) { return 0; }
            if (e.type == SDL_KEYDOWN) {
                SDL_Keysym k = e.key.keysym;
                if (k.sym == SDLK_ESCAPE) return 0;
                if (k.sym == SDLK_RETURN || k.sym == SDLK_SPACE || k.sym == SDLK_KP_ENTER)
                    advanced = true;
            }
            if (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == 1) advanced = true;
        }
        if (advanced) {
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
