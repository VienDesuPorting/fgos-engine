// fgos-engine: FGOS script interpreter (FGOS + Cross Channel dialects).
//
// FGOS dialect (Sadistic Medicine, 1998) — mirrors Fgos.exe:
//  - lines starting with '/' are comments, ':' defines a label
//  - a line whose first byte is a CP932 lead byte (or '&') is narrative text
//  - otherwise the first word is matched against the 25-token command table
//  - unknown commands are silently skipped (TTL/RL/CO/... are dead commands)
//
// CC dialect (Cross Channel, 2003 — engine descends from FGOS, FORMATS.md
// §10) — mirrors the cc.exe dispatch at 0x417a60:
//  - ':' label, '$var' assignment; unknown first word => narrative TEXT
//    (the engine's own fallback: handler slot 59 == TEXT handler 0x415490)
//  - commands per the handler map recovered from the interpreter
//    constructor (0x417d40); semantics in FORMATS.md §10.2
//  - numeric variables ($B = choice result, same convention as FGOS CS)
#pragma once
#include "psf.h"
#include "cp932.h"
#include "util.h"
#include <map>
#include <string>
#include <vector>
#include <functional>

namespace fgos {

enum class StepResult {
    Continue,   // more to do immediately
    WaitClick,  // text shown, waiting for user click
    Ended,      // END reached / script chain finished
};

enum class Dialect {
    Auto,   // sniff: .dsf in the script dir => CC, else FGOS
    FGOS,   // Sadistic Medicine
    CC,     // Cross Channel
};

struct Host {
    virtual ~Host() = default;
    // presentation — NVL ("novel") window semantics, matching the PC original:
    // text lines ACCUMULATE in the window across TL commands; the window holds
    // at most 13 lines (G_TEXT0..G_TEXT12); TP waits for a click and clears.
    // append_text adds as many (wrapped) lines as fit and returns that count;
    // the interpreter turns the remainder into an implicit page break.
    virtual size_t append_text(const std::vector<std::u32string>& lines, bool centered) = 0;
    virtual void clear_text() = 0;
    virtual void load_cg(int number) = 0;
    virtual void clear_cg() = 0;
    // GI mode: show the just-loaded CG. mode 1 = fade-in transition
    // (Fgos.exe: 0x410770 -> 0x402560 -> 0x401f90, state 6, 15 WM_TIMER
    // ticks, +16/channel clamped at target, ~50ms/tick). 0x410770 RETURNS
    // AT ONCE — the executor does not pause on GI: it keeps running into
    // the first text wait while the fade plays (PC reference: S1 line 1
    // is already on screen while CG 200 is still developing). The host
    // must block input for the transition duration (the original disables
    // the window at state 6 and re-enables it at the state-9 finish).
    // mode 0 = instant. Returns true when a transition started.
    virtual bool show_cg(int mode) { (void)mode; return false; }
    // audio
    virtual void bgm_play(int n, bool loop) = 0;   // CDP n loop: CD-DA track n (0/1 = stop)
    virtual void bgm_stop() = 0;
    virtual void se_play(int n) = 0;
    virtual void se_stop() = 0;
    // interaction: return a 1-based selection; implementation may block on UI
    virtual int show_menu(const std::u32string& title, int type) = 0;   // WM
    virtual int show_choice(const std::u32string& q,
                            const std::vector<std::u32string>& opts) = 0; // CS / CSQ -> $B
    virtual void log(const std::string& msg) = 0;

    // ---- Cross Channel extras (default no-ops; the FGOS host ignores them) ----
    // WVP slot file f1 f2 f3: slot 0=voice 1=BGM 2/3=SE (voice.pd/bgm.pd/se.pd,
    // '.ogg' appended when the name has no extension)
    virtual void audio_play(int slot, const std::string& file, int f1, int f2, int f3) {}
    virtual void audio_stop_slot(int slot) {}              // WVS slot
    virtual void system_se(int n, int mode) {}             // SEF n mode (mode<=2)
    virtual void movie_play(const std::string& name, int flag) {}  // MVP name flag
    virtual void movie_stop() {}                           // MVS
    virtual void load_cg_file(int layer, const std::string& name) {} // GL layer file(.png)
    virtual void layer_op(char cmd, int layer, int flag) {} // GO/GI/GS layer flag
    virtual void layer_pos(int layer, int x, int y) {}       // GP layer x y
    virtual void box_clear(int r, int g, int b) {}          // BC r g b
    virtual void font_color(int r, int g, int b) {}         // FCO r g b
    virtual void font_size(int px) {}                       // FSZ px
    virtual void wait_ms(int ms, int flag) {}               // WT ms flag
    virtual void window_open(int id, const std::string& mode,
                             int x, int y, int w, int h) {} // WOPEN id MODE x y w h
    virtual void window_close(int id) {}                    // WCLOSE id
    // rarely-used / not shipped in scripts: TWS/TWP/TS/TC/TN/AL/SCL/SCM/
    // CIN/CR/CSI/CSO/CSC/CP/GEF/DST/SYSTEMSET — surfaced for observability
    virtual void cc_misc(const std::string& cmd, const std::string& args) {}
};

class Interpreter {
public:
    Interpreter(Host& host) : host_(host) {}

    // game_dir = directory containing script/ (and for CC: *.def).
    // entry: "start" resolves to start.psf (FGOS) or start.dsf (CC).
    bool boot(const std::string& game_dir, const std::string& entry_script = "start",
              Dialect dialect = Dialect::Auto, Enc enc = Enc::Auto);

    StepResult step();   // run until a wait point

    // script file resolution (case-insensitive; .psf/.dsf appended if needed)
    bool jump_file(const std::string& name);

    // variables ($X) — keys stored lowercased, values as strings
    std::string var_get(const std::string& name, const std::string& def = "0");
    void var_set(const std::string& name, const std::string& value);
    int var_get_int(const std::string& name, int def = 0);

    // player name (&姓& / &名& substitution)
    std::u32string surname = U"？？？", given_name = U"？？？";

    Dialect dialect() const { return dialect_; }
    const std::string& current_file() const { return cur_.file_name; }
    int pc() const { return pc_; }
    // kind of the current WaitClick, mirroring the original script window
    // states (0x40fa40/0x40fbc0): false = TL wait (states 2/3, sf-001
    // "CLICK" after the line), true = TP wait or page overflow (states 4/5,
    // sf-002 "paper sheet" — the click turns the page)
    bool wait_page_end() const { return wait_page_end_; }

    // ---- save system (CFgosData G_SCRIPT/G_STEP, Fgos.exe 0x408ae0) ----
    // The original parses a script into a node list: one node per
    // significant line (comments '/', blanks and ':' label definitions
    // skipped). G_STEP stored in GAME saves = index of the last EXECUTED
    // node (a text line and its terminating TL are separate nodes; the
    // reference save at S1's first wait holds G_STEP=6 = the TL node —
    // nodes CDS,CDP,GO,GL,GI,text,TL are 0..6). node_index() reports the
    // same value for our line-based pc_; resume() seeks to it (execution
    // continues with the node AFTER it, so the restored NVL page is not
    // re-appended) and resets the NVL flip-flop state the way a fresh
    // TL wait leaves it.
    int node_index() const;
    bool resume(const std::string& script_file, int node);

    // stats for debugging / headless runs
    int steps_done = 0;
    std::vector<std::string> trace_files;

private:
    Host& host_;
    DirIndex script_dir_;
    PSF cur_;
    std::string cur_path_;   // fs path of cur_ (CALL/RET restore)
    int pc_ = 0;
    Dialect dialect_ = Dialect::FGOS;
    Enc enc_override_ = Enc::Auto;   // per-file override
    std::map<std::string, int> labels_;    // current file: label -> line index
    std::map<std::string, std::string> vars_;
    std::vector<std::u32string> pending_;  // accumulated text block (raw lines)
    bool pending_centered_ = false;
    bool end_requested_ = false;
    bool seen_tc_ = false;
    // CC CALL stack (engine caps depth at 7: cc.exe 0x415b29 "cmpl $0x7")
    struct CallFrame { std::string path; int pc; };
    std::vector<CallFrame> call_stack_;
    std::map<std::string, int> cc_cmd_hits_;  // first-seen log bookkeeping

    // NVL page state (see script.cpp step() for the flip-flop details)
    bool page_wait_ = false;
    bool flush_wait_ = true;
    bool tp_clear_ = false;
    bool wait_page_end_ = false;

    void index_labels();
    bool jump_label(const std::string& name);
    bool flush_text();   // append pending block to the NVL window; true if all fit
    std::u32string substitute_names(const std::u32string& s) const;
    std::u32string decode_line(const std::string& raw) const {
        return decode_text(raw, cur_.enc);
    }
    // parse "IF $X = 1 :label" style condition (FGOS)
    bool eval_if(const std::string& line, std::string& target_label);
    void exec_assign(const std::string& line); // "$X = value" (FGOS)
    std::vector<std::u32string> parse_cs(const std::string& line, std::u32string& question);

    // ---- CC dialect helpers ----
    bool is_cc_token(const std::string& w) const;
    bool eval_if_cc(const std::string& line);   // IF $var OP val JMP label|$var = val
    void exec_assign_cc(const std::string& line); // $var OP value (OP: = + - * / %)
    bool exec_switch_cc(const std::string& rest);  // SWITCH $var N + case lines
    StepResult exec_csq(const std::string& rest);  // choice: ・/- lines -> $B
    void load_def_vars();                        // NUM $var default from *.def
};

} // namespace fgos
