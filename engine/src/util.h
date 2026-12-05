// fgos-engine: misc utilities — file IO, case-insensitive directory index.
// FGOS was born on Windows (case-insensitive FS): script JF targets use arbitrary
// case ("s1a" vs file "S1A.psf"), so on Linux/Android we must resolve names
// case-insensitively. Directory scans are cached once at startup.
#pragma once
#include <string>
#include <vector>
#include <map>
#include <cstdio>
#include <cstdint>
#include <sys/stat.h>

namespace fgos {

inline std::vector<uint8_t> slurp_file(const std::string& path) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return {};
    std::fseek(f, 0, SEEK_END);
    long n = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    std::vector<uint8_t> buf(n);
    size_t rd = n ? std::fread(buf.data(), 1, n, f) : 0;
    std::fclose(f);
    buf.resize(rd);
    return buf;
}

inline bool file_exists(const std::string& path) {
    struct stat st;
    return ::stat(path.c_str(), &st) == 0;
}

inline std::string to_lower(std::string s) {
    for (auto& c : s)
        if (c >= 'A' && c <= 'Z') c += 32;
    return s;
}

inline bool ends_with_ci(const std::string& s, const std::string& suf) {
    if (s.size() < suf.size()) return false;
    return to_lower(s.substr(s.size() - suf.size())) == to_lower(suf);
}

// Case-insensitive index of one directory: lowercased name -> real path.
class DirIndex {
public:
    void scan(const std::string& dir) {
        dir_ = dir;
        while (dir_.size() > 1 && dir_.back() == '/') dir_.pop_back();
        entries_.clear();
        std::string cmd = "ls -1 \"" + dir_ + "\" 2>/dev/null";
        std::FILE* p = ::popen(cmd.c_str(), "r");
        if (!p) return;
        char line[1024];
        while (std::fgets(line, sizeof line, p)) {
            std::string name(line);
            while (!name.empty() && (name.back() == '\n' || name.back() == '\r'))
                name.pop_back();
            if (name.empty() || name == "." || name == "..") continue;
            entries_[to_lower(name)] = dir_ + "/" + name;
        }
        ::pclose(p);
    }
    // Find by name (any case). If suffix given and the name has no extension,
    // try name+suffix too ("s1a" -> "S1A.psf").
    std::string find(const std::string& name, const std::string& suffix = "") const {
        std::string key = to_lower(name);
        auto it = entries_.find(key);
        if (it != entries_.end()) return it->second;
        if (!suffix.empty() && key.find('.') == std::string::npos) {
            it = entries_.find(key + to_lower(suffix));
            if (it != entries_.end()) return it->second;
        }
        return {};
    }
    bool empty() const { return entries_.empty(); }
    const std::map<std::string, std::string>& entries() const { return entries_; }

private:
    std::string dir_;
    std::map<std::string, std::string> entries_;
};

} // namespace fgos
