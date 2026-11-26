#include "script.h"
#include "util.h"
#include <cctype>
#include <cstdlib>
#include <algorithm>
#include <set>

namespace fgos {

static std::string strip(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (unsigned char)s[a] <= ' ') a++;
    while (b > a && (unsigned char)s[b - 1] <= ' ') b--;
    return s.substr(a, b - a);
}

static std::string first_word(const std::string& s) {
    size_t i = 0;
    while (i < s.size() && (unsigned char)s[i] > ' ') i++;
    return s.substr(0, i);
}

// split a command tail into whitespace-separated words (ASCII space/tab;
// fullwidth space U+3000 survives as part of text arguments)
static std::vector<std::string> split_words(const std::string& s) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : s) {
        if (c == ' ' || c == '\t') {
            if (!cur.empty()) { out.push_back(cur); cur.clear(); }
        } else cur += c;
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

static bool parse_int(const std::string& s, int& out) {
    if (s.empty()) return false;
    const char* p = s.c_str();
    char* end = nullptr;
    long v = std::strtol(p, &end, 10);
    if (end == p) return false;
    out = (int)v;
    return true;
}

bool Interpreter::boot(const std::string& game_dir, const std::string& entry,
                       Dialect dialect, Enc enc) {
    script_dir_.scan(game_dir + "/script");
    if (script_dir_.empty()) return false;
    enc_override_ = enc;
    if (dialect == Dialect::Auto) {
        dialect_ = Dialect::FGOS;
        for (auto& kv : script_dir_.entries())
            if (ends_with_ci(kv.first, ".dsf")) { dialect_ = Dialect::CC; break; }
    } else {
        dialect_ = dialect;
    }
    if (dialect_ == Dialect::CC) load_def_vars();
    return jump_file(entry);
}

// CC *.def files: "NUM $var default" declarations (global/system/player/omake)
void Interpreter::load_def_vars() {
    static const char* defs[] = {"global.def", "system.def", "player.def",
                                 "omake.def"};
    for (const char* name : defs) {
        std::string path = script_dir_.find(name);
        if (path.empty()) continue;
        PSF def;
        if (!def.load(path, enc_override_)) continue;
        for (auto& l : def.lines) {
            std::string s = strip(l);
            if (s.compare(0, 4, "NUM ") != 0) continue;   // // comments, blanks
            std::vector<std::string> w = split_words(s.substr(4));
            if (w.size() >= 2 && !w[0].empty() && w[0][0] == '$') {
                std::string key = w[0].substr(1);
                if (vars_.find(key) == vars_.end()) var_set(key, w[1]);
            }
        }
    }
}

bool Interpreter::jump_file(const std::string& name) {
    std::string path = script_dir_.find(name, ".psf");
    if (path.empty()) path = script_dir_.find(name, ".dsf");
    if (path.empty()) {
        host_.log("jump_file: not found: " + name);
        return false;
    }
    if (!cur_.load(path, enc_override_)) return false;
    cur_path_ = path;
    pc_ = 0;
    pending_.clear();
    index_labels();
    trace_files.push_back(cur_.file_name);
    return true;
}

void Interpreter::index_labels() {
    labels_.clear();
    for (size_t i = 0; i < cur_.lines.size(); i++) {
        const std::string& l = cur_.lines[i];
        if (!l.empty() && l[0] == ':') {
            std::string name = strip(l.substr(1));
            for (auto& c : name)
                if (c >= 'A' && c <= 'Z') c += 32;
            labels_[name] = (int)i;
        }
    }
}

// ---- save system (see script.h; node semantics = original 0x408ae0) ----
// A "node" is one significant line: not a '/' comment, not blank, not a
// ':' label definition. Text lines and commands (including dead ones the
// executor skips) each count as one node.
static bool sav_is_node(const std::string& raw) {
    const std::string l = strip(raw);
    if (l.empty() || l[0] == '/' || l[0] == ':') return false;
    return true;
}

int Interpreter::node_index() const {
    // index of the last EXECUTED node: count significant lines among
    // lines[0..pc_-1] and subtract one (pc_ sits after the line that
    // produced the current wait). pc_ == 0 (nothing run) -> -1.
    int count = 0;
    for (int i = 0; i < pc_ && i < (int)cur_.lines.size(); i++)
        if (sav_is_node(cur_.lines[i])) count++;
    return count - 1;
}

bool Interpreter::resume(const std::string& script_file, int node) {
    if (!jump_file(script_file)) return false;
    // continue with the node AFTER `node`: walk significant lines, stop at
    // the (node+1)-th; pc_ lands on its raw line index.
    int seen = 0;
    int i = 0;
    for (; i < (int)cur_.lines.size(); i++) {
        if (!sav_is_node(cur_.lines[i])) continue;
        if (seen == node + 1) break;
        seen++;
    }
    pc_ = i;
    // NVL state as a fresh TL wait leaves it: the restored page is already
    // on screen (host side), the next text block appends normally.
    pending_.clear();
    pending_centered_ = false;
    page_wait_ = false;
    flush_wait_ = true;
    tp_clear_ = false;
    wait_page_end_ = false;
    call_stack_.clear();
    end_requested_ = false;
    return true;
}

bool Interpreter::jump_label(const std::string& name) {
    std::string key = name;
    if (!key.empty() && key[0] == ':') key = key.substr(1);
    key = strip(key);
    for (auto& c : key)
        if (c >= 'A' && c <= 'Z') c += 32;
    auto it = labels_.find(key);
    if (it == labels_.end()) {
        host_.log("jump_label: no label :" + key + " in " + cur_.file_name);
        return false;
    }
    pc_ = it->second;
    return true;
}

std::string Interpreter::var_get(const std::string& name, const std::string& def) {
    std::string k = name;
    for (auto& c : k)
        if (c >= 'A' && c <= 'Z') c += 32;
    auto it = vars_.find(k);
    return it == vars_.end() ? def : it->second;
}

void Interpreter::var_set(const std::string& name, const std::string& value) {
    std::string k = name;
    for (auto& c : k)
        if (c >= 'A' && c <= 'Z') c += 32;
    vars_[k] = value;
}

int Interpreter::var_get_int(const std::string& name, int def) {
    return std::atoi(var_get(name).c_str());
}

std::u32string Interpreter::substitute_names(const std::u32string& s) const {
    std::u32string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == U'&' && i + 2 < s.size() && s[i + 2] == U'&') {
            if (s[i + 1] == U'姓') { out += surname; i += 2; continue; }
            if (s[i + 1] == U'名') { out += given_name; i += 2; continue; }
        }
        out.push_back(s[i]);
    }
    return out;
}

bool Interpreter::eval_if(const std::string& line, std::string& target) {
    // "IF $X = VALUE :label"  (VALUE may be $Y or a literal)
    if (line.size() < 4) return false;
    size_t p = 2; // after "IF"
    while (p < line.size() && line[p] <= ' ') p++;
    if (p >= line.size() || line[p] != '$') return false;
    size_t eq = line.find('=', p);
    if (eq == std::string::npos) return false;
    size_t colon = line.find(':', eq);
    if (colon == std::string::npos) return false;
    std::string lhs = strip(line.substr(p + 1, eq - p - 1));
    std::string rhs = strip(line.substr(eq + 1, colon - eq - 1));
    target = strip(line.substr(colon + 1));
    std::string lv = var_get(lhs);
    std::string rv = rhs;
    if (!rhs.empty() && rhs[0] == '$') rv = var_get(rhs.substr(1));
    return lv == rv;
}

void Interpreter::exec_assign(const std::string& line) {
    // "$X = VALUE" (VALUE may be $Y)
    size_t eq = line.find('=');
    if (eq == std::string::npos) return;
    std::string name = strip(line.substr(1, eq - 1));
    std::string val = strip(line.substr(eq + 1));
    if (!val.empty() && val[0] == '$') val = var_get(val.substr(1));
    var_set(name, val);
}

std::vector<std::u32string> Interpreter::parse_cs(const std::string& line, std::u32string& question) {
    // Reverse of Fgos.exe: the CS handler (stub 0x40895d -> 0x405860 ->
    // parse 0x4058e0) splits the line with the format '%s %s %s %s'
    // (string @0x420618) into: token, question, option1, option2. The
    // split is on half-width spaces only, so each option token keeps its
    // leading fullwidth space plus the 《…》 brackets and the author's
    // padding spaces inside (O0.psf: '…？ 　《あんな…。　　　　　　　》 　《…》')
    // — the padding is what makes the closing brackets align in a column
    // on screen (measured on the PC reference: option ink spans exactly
    // 22 cells = 528px). The strings are copied verbatim into the text
    // window buffer (0x40fd20 -> lines 0/1/2 at +0x510/+0x54c/+0x588).
    std::u32string all = decode_text(line, cur_.enc);
    std::vector<std::u32string> opts;
    size_t pos = 0;
    while (true) {
        size_t a = all.find(U'《', pos);
        if (a == std::u32string::npos) break;
        size_t b = all.find(U'》', a);
        if (b == std::u32string::npos) break;
        size_t s = a;
        while (s > 0 && all[s - 1] == U'　') s--;   // token keeps its 　
        opts.push_back(all.substr(s, b - s + 1));
        pos = b + 1;
    }
    size_t first = all.find(U'《');
    question = all.substr(0, first == std::u32string::npos ? all.size() : first);
    while (!question.empty() &&
           (question.back() == U' ' || question.back() == U'\t'))
        question.pop_back();
    return opts;
}

bool Interpreter::flush_text() {
    // NVL append: put as many wrapped lines into the window as fit (13 max).
    // Returns true when pending_ was fully flushed; on false the caller must
    // return WaitClick and set page_wait_ so the remainder lands on a fresh
    // page after the click.
    if (!pending_.empty()) {
        std::vector<std::u32string> shown;
        shown.reserve(pending_.size());
        for (auto& raw : pending_) shown.push_back(substitute_names(raw));
        size_t n = host_.append_text(shown, pending_centered_);
        if (n > pending_.size()) n = pending_.size();   // defensive clamp
        pending_.erase(pending_.begin(), pending_.begin() + (std::ptrdiff_t)n);
        pending_centered_ = false;
        return pending_.empty();
    }
    pending_centered_ = false;
    return true;
}

// ---------------------------------------------------------------------------
// CC dialect command set — the 48 named tokens from the cc.exe table
// (0x9f0f0) plus the .def-only NUM/SYSTEMSET/DEFAULT.
// ---------------------------------------------------------------------------
static const std::set<std::string>& cc_tokens() {
    static const std::set<std::string> tokens = {
        "TEXT", "CSQ", "TH", "TL", "TP", "TC", "TN", "TWS", "TWP", "TS",
        "FSZ", "FCO", "SCL", "SCM", "BC", "GL", "GI", "GO", "GP", "GD",
        "GS", "CIN", "CR", "CSI", "CSO", "CSC", "SEF", "CP", "AL", "WVP",
        "WVS", "MVP", "MVS", "SWITCH", "IF", "ELSE", "RD", "JMP", "JF",
        "CALL", "RET", "WT", "WOPEN", "WCLOSE", "DST", "GEF",
        "NUM", "SYSTEMSET", "DEFAULT",
    };
    return tokens;
}

bool Interpreter::is_cc_token(const std::string& w) const {
    return cc_tokens().count(w) != 0;
}

// CC assignment: "$var OP value", OP in {= + - * / %}, value int or $var.
// (cc.exe 0x415f90: sscanf "$%s %s $%s" / "$%s %s %d", single-char ops)
void Interpreter::exec_assign_cc(const std::string& line) {
    std::vector<std::string> w = split_words(line);
    if (w.size() < 3 || w[0][0] != '$') return;
    std::string name = w[0].substr(1);
    const std::string& op = w[1];
    int value = 0;
    if (!w[2].empty() && w[2][0] == '$') value = var_get_int(w[2].substr(1));
    else if (!parse_int(w[2], value)) return;
    int cur = var_get_int(name);
    int nv = value;
    if (op == "=") nv = value;
    else if (op == "+") nv = cur + value;
    else if (op == "-") nv = cur - value;
    else if (op == "*") nv = cur * value;
    else if (op == "/") nv = value ? cur / value : 0;
    else if (op == "%") nv = value ? cur % value : 0;
    else return;
    var_set(name, std::to_string(nv));
}

// CC condition: "IF $var OP value ACTION" where OP in {== != < >} and
// ACTION is "JMP label" or an assignment ("$B = 1").
bool Interpreter::eval_if_cc(const std::string& line) {
    std::vector<std::string> w = split_words(line);
    if (w.size() < 5 || w[0] != "IF" || w[1].empty() || w[1][0] != '$')
        return true;   // unparseable: don't block the story
    int lhs = var_get_int(w[1].substr(1));
    int rhs = 0;
    if (!w[3].empty() && w[3][0] == '$') rhs = var_get_int(w[3].substr(1));
    else if (!parse_int(w[3], rhs)) return true;
    bool cond = false;
    if (w[2] == "==") cond = lhs == rhs;
    else if (w[2] == "!=") cond = lhs != rhs;
    else if (w[2] == "<") cond = lhs < rhs;
    else if (w[2] == ">") cond = lhs > rhs;
    else return true;
    if (!cond) return false;
    if (w[4] == "JMP" && w.size() >= 6) {
        jump_label(w[5]);
    } else {
        // join the remaining words back into "$var OP value"
        std::string act;
        for (size_t i = 4; i < w.size(); i++) {
            if (!act.empty()) act += ' ';
            act += w[i];
        }
        exec_assign_cc(act);
    }
    return false;
}

// CC SWITCH: "SWITCH $var N" then N case lines "K label"; on match jump to
// the label, else scan ahead for a DEFAULT/ELSE line (dead in shipped
// scripts — cc.exe 0x4165d0 scans the raw buffer the same way).
bool Interpreter::exec_switch_cc(const std::string& rest) {
    std::vector<std::string> w = split_words(rest);
    if (w.size() < 2 || w[0].empty() || w[0][0] != '$') return false;
    int val = var_get_int(w[0].substr(1));
    int n = 0;
    if (!parse_int(w[1], n)) return false;
    for (int i = 0; i < n && pc_ < (int)cur_.lines.size(); i++) {
        std::string cline = strip(cur_.lines[pc_++]);
        std::vector<std::string> cw = split_words(cline);
        int k = 0;
        if (cw.size() >= 2 && parse_int(cw[0], k) && k == val) {
            jump_label(cw[1]);
            return true;
        }
    }
    // no matching case: find DEFAULT/ELSE at a line start (scan to EOF)
    for (int j = pc_; j < (int)cur_.lines.size(); j++) {
        std::string s = strip(cur_.lines[j]);
        if (s.compare(0, 7, "DEFAULT") == 0 || s.compare(0, 4, "ELSE") == 0) {
            pc_ = j + 1;
            return true;
        }
    }
    return true;
}

// option line of a CC choice block: fullwidth '・' (CP932 0x8145, optionally
// after a fullwidth space 0x8140) — or '-' for the russian patch texts
static std::string cc_option_text(const std::string& raw, bool& is_option) {
    size_t i = 0;
    // skip leading ASCII whitespace and fullwidth spaces
    while (i < raw.size()) {
        if (raw[i] == ' ' || raw[i] == '\t') { i++; continue; }
        if ((unsigned char)raw[i] == 0x81 && i + 1 < raw.size() &&
            (unsigned char)raw[i + 1] == 0x40) { i += 2; continue; }
        break;
    }
    is_option = false;
    if (i + 1 < raw.size() && (unsigned char)raw[i] == 0x81 &&
        (unsigned char)raw[i + 1] == 0x45) {
        is_option = true;
        i += 2;                       // past '・'
    } else if (i < raw.size() && raw[i] == '-') {
        is_option = true;
        i += 1;
    }
    if (!is_option) return std::string();
    // trim one separator space after the marker
    if (i < raw.size() && raw[i] == ' ') i++;
    return raw.substr(i);
}

// CC choice: "CSQ 0 f1..fN" (flags per option, all 1s in shipped scripts),
// options = following ・/- lines, selection -> $B (1-based; same convention
// as FGOS CS -> $B; confirmed by "CALL cca0004 / IF $B == 1 JMP ..." usage)
StepResult Interpreter::exec_csq(const std::string& rest) {
    std::vector<std::string> w = split_words(rest);
    (void)w;   // flags: every shipped flag is 1 (enabled); TODO surface them
    std::vector<std::u32string> opts;
    while (pc_ < (int)cur_.lines.size()) {
        bool is_opt = false;
        std::string text = cc_option_text(cur_.lines[pc_], is_opt);
        if (!is_opt) break;
        opts.push_back(decode_line(text));
        pc_++;
    }
    int sel = opts.empty() ? 1 : host_.show_choice(U"", opts);
    var_set("B", std::to_string(sel));
    return StepResult::Continue;
}

StepResult Interpreter::step() {
    if (end_requested_) return StepResult::Ended;
    if (page_wait_) {
        // a click arrived for a page break: clear the window, then continue
        // with any overflow remainder (or just proceed, for TP)
        host_.clear_text();
        page_wait_ = false;
        if (!pending_.empty()) {
            flush_text();
            if (!pending_.empty()) { page_wait_ = true; wait_page_end_ = true; return StepResult::WaitClick; }
            if (tp_clear_) { tp_clear_ = false; page_wait_ = true; wait_page_end_ = true; return StepResult::WaitClick; }
            wait_page_end_ = false;
            return flush_wait_ ? StepResult::WaitClick : StepResult::Continue;
        }
        if (tp_clear_) { tp_clear_ = false; return StepResult::Continue; }
    }
    if (pc_ >= (int)cur_.lines.size()) {
        // CC: falling off the end of a CALLed file behaves like RET
        if (dialect_ == Dialect::CC && !call_stack_.empty()) {
            CallFrame f = call_stack_.back();
            call_stack_.pop_back();
            if (cur_path_ != f.path) {
                cur_.load(f.path, enc_override_);
                cur_path_ = f.path;
                index_labels();
                trace_files.push_back(cur_.file_name);
            }
            pc_ = f.pc;
            return StepResult::Continue;
        }
        host_.log("script fell off the end of " + cur_.file_name);
        return StepResult::Ended;
    }
    steps_done++;

    const std::string line = strip(cur_.lines[pc_]);
    pc_++;

    if (line.empty() || line[0] == '/') return StepResult::Continue; // comment
    if (line[0] == ':') return StepResult::Continue;                 // label def

    if (dialect_ == Dialect::CC) {
        // ---- CC: '$' assignment, digit case lines, token dispatch,
        //      everything else is narrative TEXT (engine fallback) ----
        if (line[0] == '$') { exec_assign_cc(line); return StepResult::Continue; }
        if (std::isdigit((unsigned char)line[0])) return StepResult::Continue; // SWITCH case line

        std::string word = first_word(line);
        std::string rest = line.size() > word.size() ? strip(line.substr(word.size())) : "";

        if (!is_cc_token(word)) {
            // narrative text (CP932 lead bytes / CP1251 Cyrillic / "Misato:" etc.)
            pending_.push_back(decode_line(line));
            return StepResult::Continue;
        }

        std::vector<std::string> w = split_words(rest);
        auto arg_int = [&](size_t idx, int def) -> int {
            int v = 0;
            if (idx < w.size() && parse_int(w[idx], v)) return v;
            return def;
        };
        auto arg_str = [&](size_t idx, const char* def) -> std::string {
            return idx < w.size() ? w[idx] : std::string(def);
        };

        // ---- text output (same NVL machinery as FGOS) ----
        if (word == "TP") {
            flush_wait_ = true;
            flush_text();
            page_wait_ = true;
            tp_clear_ = true;
            wait_page_end_ = true;
            return StepResult::WaitClick;
        }
        if (word == "TL" || word == "TH") {
            flush_wait_ = (word == "TL");
            if (!flush_text()) { page_wait_ = true; wait_page_end_ = true; return StepResult::WaitClick; }
            wait_page_end_ = false;
            return flush_wait_ ? StepResult::WaitClick : StepResult::Continue;
        }
        // ---- interaction ----
        if (word == "CSQ") return exec_csq(rest);
        // ---- flow ----
        if (word == "JMP") { jump_label(rest); return StepResult::Continue; }
        if (word == "JF") {
            if (rest.empty()) return StepResult::Continue;
            if (!jump_file(strip(rest))) return StepResult::Ended;
            return StepResult::Continue;
        }
        if (word == "CALL") {
            if (call_stack_.size() >= 7) {   // engine cap (cc.exe 0x415b29)
                host_.log("CALL " + rest + " ignored: call stack full (7)");
                return StepResult::Continue;
            }
            CallFrame f{cur_path_, pc_};
            if (!jump_file(strip(rest))) return StepResult::Continue; // not found: skip
            call_stack_.push_back(f);
            return StepResult::Continue;
        }
        if (word == "RET") {
            if (call_stack_.empty()) return StepResult::Continue;
            CallFrame f = call_stack_.back();
            call_stack_.pop_back();
            if (cur_path_ != f.path) {
                cur_.load(f.path, enc_override_);
                cur_path_ = f.path;
                index_labels();
                trace_files.push_back(cur_.file_name);
            }
            pc_ = f.pc;
            return StepResult::Continue;
        }
        if (word == "IF") { eval_if_cc(line); return StepResult::Continue; }
        if (word == "SWITCH") { exec_switch_cc(rest); return StepResult::Continue; }
        if (word == "ELSE" || word == "RD" || word == "DEFAULT")
            return StepResult::Continue;   // SWITCH-structure no-ops
        // ---- graphics ----
        if (word == "GL") {
            std::string file = arg_str(1, "");
            if (!file.empty() && file.find('.') == std::string::npos) file += ".png";
            host_.load_cg_file(arg_int(0, 0), file);
            // viewed-CG flag: GL 0 evcc0013a -> $CGevcc0013a = 1 (omake.def
            // declares exactly these; engine tracks them for the gallery)
            if (file.size() >= 3 && file.compare(0, 2, "ev") == 0)
                var_set("CG" + file.substr(0, file.find_last_of('.')), "1");
            return StepResult::Continue;
        }
        if (word == "GI" || word == "GO" || word == "GS") {
            host_.layer_op(word[1], arg_int(0, 0), arg_int(1, 0));
            return StepResult::Continue;
        }
        if (word == "GP") { host_.layer_pos(arg_int(0, 0), arg_int(1, 0), arg_int(2, 0)); return StepResult::Continue; }
        if (word == "BC") { host_.box_clear(arg_int(0, 0), arg_int(1, 0), arg_int(2, 0)); return StepResult::Continue; }
        if (word == "FCO") { host_.font_color(arg_int(0, 255), arg_int(1, 255), arg_int(2, 255)); return StepResult::Continue; }
        if (word == "FSZ") { host_.font_size(arg_int(0, 23)); return StepResult::Continue; }
        // ---- audio / video ----
        if (word == "WVP") {
            std::string file = arg_str(1, "");
            if (!file.empty() && file.find('.') == std::string::npos) file += ".ogg";
            host_.audio_play(arg_int(0, 0), file, arg_int(2, 0), arg_int(3, 0), arg_int(4, 0));
            return StepResult::Continue;
        }
        if (word == "WVS") { host_.audio_stop_slot(arg_int(0, 0)); return StepResult::Continue; }
        if (word == "SEF") { host_.system_se(arg_int(0, 0), arg_int(1, 0)); return StepResult::Continue; }
        if (word == "MVP") { host_.movie_play(arg_str(0, ""), arg_int(1, 0)); return StepResult::Continue; }
        if (word == "MVS") { host_.movie_stop(); return StepResult::Continue; }
        // ---- timing / windows ----
        if (word == "WT") { host_.wait_ms(arg_int(0, 0), arg_int(1, 0)); return StepResult::Continue; }
        if (word == "WOPEN") {
            // WOPEN id MODE x y w h — mode is a word (NOVEL/DEMO/TITLE/MOVIE/
            // SINARIO/SKIP/AUTO/COM); the coords may be absent in practice
            std::string mode = arg_str(1, "NOVEL");
            host_.window_open(arg_int(0, 0), mode, arg_int(2, 0), arg_int(3, 0),
                              arg_int(4, 640), arg_int(5, 480));
            return StepResult::Continue;
        }
        if (word == "WCLOSE") { host_.window_close(arg_int(0, 0)); return StepResult::Continue; }
        // ---- rare/dead-in-corpus commands: surfaced for observability ----
        host_.cc_misc(word, rest);
        return StepResult::Continue;
    }

    // ---- FGOS dialect (Sadistic Medicine) — unchanged ----------------------
    // narrative text: CP932 lead byte / halfwidth kana / '&' (name marker).
    // In a UTF-8 script (psf_translate.py rebuild --enc utf8) the same
    // byte test works for CJK (E2/E3 lead) and Cyrillic (D0/D1 lead);
    // pure-Latin lines would fall through to the command matcher, so a
    // Latin translation must keep the fullwidth indent (the extractor
    // copies it from the original; psf_translate.py warns if it is lost)
    unsigned char b0 = (unsigned char)line[0];
    if (cp932_is_lead(b0) || (b0 >= 0xA1 && b0 <= 0xDF) || b0 == '&') {
        pending_.push_back(decode_text(line, cur_.enc));
        return StepResult::Continue;
    }

    std::string word = first_word(line);
    std::string rest = line.size() > word.size() ? strip(line.substr(word.size())) : "";
    std::string up;
    for (char c : word) up += (char)std::toupper((unsigned char)c);

    auto arg_int = [&](int idx, int def) -> int {
        std::vector<std::string> parts;
        std::string cur;
        for (char c : rest) {
            if (c == ' ' || c == '\t') { if (!cur.empty()) { parts.push_back(cur); cur.clear(); } }
            else cur += c;
        }
        if (!cur.empty()) parts.push_back(cur);
        if (idx >= (int)parts.size()) return def;
        // tolerate fullwidth digits (a shipped script has "GI １")
        long v = 0; bool any = false;
        for (char32_t c : decode_text(parts[idx], cur_.enc)) {
            if (c >= U'０' && c <= U'９') { v = v * 10 + (c - U'０'); any = true; }
            else if (c >= '0' && c <= '9') { v = v * 10 + (c - '0'); any = true; }
        }
        return any ? (int)v : def;
    };

    // ---- text output (NVL window) ------------------------------------------
    // TL — append the block to the window, then wait for a click
    // TH — append without a click wait (lines flow together)
    // TC — the following block is rendered centered
    // TP — page end: wait for a click, then clear the window
    if (up == "TL" || up == "TH" || up == "TC") {
        if (up == "TC") pending_centered_ = true;
        flush_wait_ = (up != "TH");
        if (!flush_text()) { page_wait_ = true; wait_page_end_ = true; return StepResult::WaitClick; }
        wait_page_end_ = false;
        return flush_wait_ ? StepResult::WaitClick : StepResult::Continue;
    }
    if (up == "TP") {
        flush_wait_ = true;
        flush_text();
        page_wait_ = true;
        tp_clear_ = true;
        wait_page_end_ = true;
        return StepResult::WaitClick;
    }
    // ---- graphics ---------------------------------------------------------
    if (up == "GL") { host_.load_cg(arg_int(0, -1)); return StepResult::Continue; }
    if (up == "GO") { host_.clear_cg(); return StepResult::Continue; }
    // GI mode — show the CG. Reverse of Fgos.exe: the run stub (vtable
    // 0x41e088 slot0 @0x405a10) calls 0x410770(gfx, mode), which returns
    // at once (eax=1, no executor suspension) — the script keeps running
    // into the first text wait while the fade plays; the PC reference
    // shows S1 line 1 over the still-developing CG 200. mode 1 ->
    // 0x402560 case 1 -> 0x401f90 = fade-in (state 6, SetTimer 3ms —
    // effective ~50ms on Win9x, 15 ticks, every channel +16 clamped at
    // the target, start = target&15; window input-disabled for the
    // duration, EnableWindow again at the state-9 finish — the click
    // wait only becomes interactive after the fade). mode 0/2 also blit
    // 640x456 layer0 -> screen at once. Scripts: 954x "GI 1", 280x "GI 0".
    if (up == "GI") {
        host_.show_cg(arg_int(0, 1));
        return StepResult::Continue;
    }
    // ---- audio ------------------------------------------------------------
    // CDP n f — play CD-DA track n (physical track number; the original
    // issues MCI_PLAY cdaudio with TMSF dwFrom = track). f = loop flag.
    // CDS — stop. WVP/WVS — PCM WAV from Sound/ (SE).
    if (up == "CDP") { host_.bgm_play(arg_int(0, -1), arg_int(1, 1) != 0); return StepResult::Continue; }
    if (up == "CDS") { host_.bgm_stop(); return StepResult::Continue; }
    if (up == "WVP") { host_.se_play(arg_int(0, -1)); return StepResult::Continue; }
    if (up == "WVS") { host_.se_stop(); return StepResult::Continue; }
    // ---- flow -------------------------------------------------------------
    if (up == "JF") {
        if (rest.empty()) return StepResult::Continue;
        if (!jump_file(strip(rest))) return StepResult::Ended;
        return StepResult::Continue;
    }
    if (up == "JP") { jump_label(rest); return StepResult::Continue; }
    if (up == "IF") {
        std::string target;
        if (eval_if(line, target)) jump_label(target);
        return StepResult::Continue;
    }
    if (up == "END") { end_requested_ = true; return StepResult::Ended; }
    // ---- interaction ------------------------------------------------------
    if (up == "CS") {
        std::u32string q;
        std::vector<std::u32string> opts = parse_cs(rest, q);
        int sel = host_.show_choice(substitute_names(q), opts);
        var_set("B", std::to_string(sel));
        return StepResult::Continue;
    }
    if (up == "WM") {
        // "WM <title> <type>": type 10 = main menu -> $I, 6 = name entry,
        // other selectors -> $A. Title may contain fullwidth spaces/tabs.
        std::u32string title = decode_text(rest, cur_.enc);
        int type = 0;
        size_t i = title.size();
        while (i > 0) {
            char32_t c = title[i - 1];
            if (c == U' ' || c == U'　' || c == U'\t' ||
                (c >= U'０' && c <= U'９') || (c >= '0' && c <= '9')) { i--; continue; }
            break;
        }
        if (i < title.size()) {
            int v = 0, mul = 1;
            for (size_t k = title.size(); k > i; k--) {
                char32_t d = title[k - 1];
                if (d >= U'０' && d <= U'９') { v += (int)(d - U'０') * mul; mul *= 10; }
                else if (d >= '0' && d <= '9') { v += (int)(d - '0') * mul; mul *= 10; }
            }
            type = v;
            title = title.substr(0, i);
            while (!title.empty() && (title.back() == U'　' || title.back() == U' ' ||
                                      title.back() == U'\t'))
                title.pop_back();
        }
        int sel = host_.show_menu(title, type);
        if (type == 10) var_set("I", std::to_string(sel));
        else var_set("A", std::to_string(sel));
        return StepResult::Continue;
    }
    // ---- variables --------------------------------------------------------
    if (!up.empty() && up[0] == '$') { exec_assign(line); return StepResult::Continue; }
    if (up == "#G") return StepResult::Continue; // marks persistent var: no-op (no .SAV system yet)
    // ---- no-ops (incl. dead commands skipped by the original engine) ------
    if (up == "AW" || up == "RM" || up == "TO" || up == "FC" || up == "WPS" ||
        up == "RL" || up == "CO" || up == "TTL" || up == "FLOG" ||
        up == "ENDING_FLOG" || up == "CAL") {
        return StepResult::Continue;
    }
    if (up == "MVP") {
        // MVP <name> — play <name>.avi (opcode 24; Fgos.exe @0x410840:
        // sprintf("%s.avi") into the fullscreen MOVIE2 window). The name
        // is the first token of the rest ("MVP ending" -> ending.avi).
        std::string name = rest;
        size_t sp = name.find_first_of(" \t");
        if (sp != std::string::npos) name.resize(sp);
        host_.movie_play(name, 0);
        return StepResult::Continue;
    }

    host_.log("unknown command '" + word + "' in " + cur_.file_name + " (skipped)");
    return StepResult::Continue;
}

} // namespace fgos
