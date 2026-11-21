#include "script.h"
#include "util.h"
#include <cctype>
#include <algorithm>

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

bool Interpreter::boot(const std::string& game_dir, const std::string& entry) {
    script_dir_.scan(game_dir + "/script");
    if (script_dir_.empty()) return false;
    return jump_file(entry);
}

bool Interpreter::jump_file(const std::string& name) {
    std::string path = script_dir_.find(name, ".psf");
    if (path.empty()) {
        host_.log("jump_file: not found: " + name);
        return false;
    }
    if (!cur_.load(path)) return false;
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
    std::u32string all = cp932_to_utf32(line);
    std::vector<std::u32string> opts;
    size_t pos = 0;
    while (true) {
        size_t a = all.find(U'《', pos);
        if (a == std::u32string::npos) break;
        size_t b = all.find(U'》', a);
        if (b == std::u32string::npos) break;
        std::u32string o = all.substr(a + 1, b - a - 1);
        while (!o.empty() && (o.back() == U'　' || o.back() == U' ')) o.pop_back();
        opts.push_back(o);
        pos = b + 1;
    }
    size_t first = all.find(U'《');
    question = all.substr(0, first == std::u32string::npos ? all.size() : first);
    while (!question.empty() &&
           (question.back() == U'　' || question.back() == U' ' || question.back() == U'\t'))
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

StepResult Interpreter::step() {
    if (end_requested_) return StepResult::Ended;
    if (page_wait_) {
        // a click arrived for a page break: clear the window, then continue
        // with any overflow remainder (or just proceed, for TP)
        host_.clear_text();
        page_wait_ = false;
        if (!pending_.empty()) {
            flush_text();
            if (!pending_.empty()) { page_wait_ = true; return StepResult::WaitClick; }
            if (tp_clear_) { tp_clear_ = false; page_wait_ = true; return StepResult::WaitClick; }
            return flush_wait_ ? StepResult::WaitClick : StepResult::Continue;
        }
        if (tp_clear_) { tp_clear_ = false; return StepResult::Continue; }
    }
    if (pc_ >= (int)cur_.lines.size()) {
        host_.log("script fell off the end of " + cur_.file_name);
        return StepResult::Ended;
    }
    steps_done++;

    const std::string line = strip(cur_.lines[pc_]);
    pc_++;

    if (line.empty() || line[0] == '/') return StepResult::Continue; // comment
    if (line[0] == ':') return StepResult::Continue;                 // label def

    // narrative text: CP932 lead byte / halfwidth kana / '&' (name marker)
    unsigned char b0 = (unsigned char)line[0];
    if (cp932_is_lead(b0) || (b0 >= 0xA1 && b0 <= 0xDF) || b0 == '&') {
        pending_.push_back(cp932_to_utf32(line));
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
        for (char32_t c : cp932_to_utf32(parts[idx])) {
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
        if (!flush_text()) { page_wait_ = true; return StepResult::WaitClick; }
        return flush_wait_ ? StepResult::WaitClick : StepResult::Continue;
    }
    if (up == "TP") {
        flush_wait_ = true;
        flush_text();
        page_wait_ = true;
        tp_clear_ = true;
        return StepResult::WaitClick;
    }
    // ---- graphics ---------------------------------------------------------
    if (up == "GL") { host_.load_cg(arg_int(0, -1)); return StepResult::Continue; }
    if (up == "GO") { host_.clear_cg(); return StepResult::Continue; }
    if (up == "GI") { return StepResult::Continue; } // display/layer mode: approximated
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
        std::u32string title = cp932_to_utf32(rest);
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
    if (up == "#G") return StepResult::Continue; // marks persistent var: no-op in skeleton
    // ---- no-ops (incl. dead commands skipped by the original engine) ------
    if (up == "AW" || up == "RM" || up == "TO" || up == "FC" || up == "WPS" ||
        up == "RL" || up == "CO" || up == "TTL" || up == "FLOG" ||
        up == "ENDING_FLOG" || up == "CAL") {
        return StepResult::Continue;
    }
    if (up == "MVP") {
        host_.log("MVP (movie): " + rest + " — playback not implemented in skeleton");
        return StepResult::Continue;
    }

    host_.log("unknown command '" + word + "' in " + cur_.file_name + " (skipped)");
    return StepResult::Continue;
}

} // namespace fgos
