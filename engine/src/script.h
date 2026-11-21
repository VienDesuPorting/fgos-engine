// fgos-engine: FGOS script interpreter.
//
// Mirrors the original Fgos.exe behaviour:
//  - lines starting with '/' are comments, ':' defines a label
//  - a line whose first byte is a CP932 lead byte (or '&') is narrative text
//  - otherwise the first word is matched against the 25-token command table
//    (prefix match at position 0, case per original: uppercase)
//  - unknown commands are silently skipped (this is what the original does —
//    TTL/RL/CO/WPS/FLOG in the shipped scripts are dead commands)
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
    // audio
    virtual void bgm_play(int n, bool loop) = 0;   // CDP n loop: CD-DA track n (0/1 = stop)
    virtual void bgm_stop() = 0;
    virtual void se_play(int n) = 0;
    virtual void se_stop() = 0;
    // interaction: return a 1-based selection; implementation may block on UI
    virtual int show_menu(const std::u32string& title, int type) = 0;   // WM
    virtual int show_choice(const std::u32string& q,
                            const std::vector<std::u32string>& opts) = 0; // CS -> $B
    virtual void log(const std::string& msg) = 0;
};

class Interpreter {
public:
    Interpreter(Host& host) : host_(host) {}

    // game_dir = directory containing script/, 16Bit|8Bit/, Sound/
    bool boot(const std::string& game_dir, const std::string& entry_script = "start");

    StepResult step();   // run until a wait point

    // script file resolution (case-insensitive, .psf appended if needed)
    bool jump_file(const std::string& name);

    // variables ($X) — keys stored uppercased, values as strings
    std::string var_get(const std::string& name, const std::string& def = "0");
    void var_set(const std::string& name, const std::string& value);

    // player name (&姓& / &名& substitution)
    std::u32string surname = U"？？？", given_name = U"？？？";

    const std::string& current_file() const { return cur_.file_name; }
    int pc() const { return pc_; }

    // stats for debugging / headless runs
    int steps_done = 0;
    std::vector<std::string> trace_files;

private:
    Host& host_;
    DirIndex script_dir_;
    PSF cur_;
    int pc_ = 0;
    std::map<std::string, int> labels_;    // current file: label -> line index
    std::map<std::string, std::string> vars_;
    std::vector<std::u32string> pending_;  // accumulated text block (raw lines)
    bool pending_centered_ = false;
    bool end_requested_ = false;
    bool seen_tc_ = false;
    // NVL page state:
    //  page_wait_  — a WaitClick was returned for a page break; on the next
    //                step() the window is cleared first
    //  flush_wait_ — whether the flush sequence in progress ends with a click
    //                wait (TL/TP) or not (TH)
    //  tp_clear_   — the break came from TP: after the click (and any
    //                overflow remainder), continue without another wait
    bool page_wait_ = false;
    bool flush_wait_ = true;
    bool tp_clear_ = false;

    void index_labels();
    bool jump_label(const std::string& name);
    bool flush_text();   // append pending block to the NVL window; true if all fit
    std::u32string substitute_names(const std::u32string& s) const;
    // parse "IF $X = 1 :label" style condition
    bool eval_if(const std::string& line, std::string& target_label);
    void exec_assign(const std::string& line); // "$X = value"
    std::vector<std::u32string> parse_cs(const std::string& line, std::u32string& question);
};

} // namespace fgos
