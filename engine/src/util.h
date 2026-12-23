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
#include <sys/types.h>
#ifndef _WIN32
#include <dirent.h>
#else
#include <windows.h>
#include <direct.h>
#endif
#include <cerrno>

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

// "mkdir -p" via syscalls only — no shell fork, no quoting/injection issues
// with paths that contain quotes/dollars/spaces (the old system("mkdir -p '")
// broke on "'" and forked a shell for a one-argument call). Returns false only
// if the dir cannot exist (a component is a file, no permission, ...).
inline bool mkpath(const std::string& dir) {
    if (dir.empty() || dir == "/" || dir == ".") return true;
    std::string cur;
    size_t i = 0;
    while (i < dir.size()) {
        size_t j = dir.find('/', i);
        if (j == std::string::npos) j = dir.size();
        cur = dir.substr(0, j);
        if (!cur.empty() && cur != "." && !file_exists(cur)) {
#ifdef _WIN32
            if (::_mkdir(cur.c_str()) != 0 && errno != EEXIST) return false;
#else
            if (::mkdir(cur.c_str(), 0755) != 0 && errno != EEXIST) return false;
#endif
        }
        i = j + 1;
    }
    return file_exists(dir);
}

// Case-insensitive index of one directory: lowercased name -> real path.
// Scanning is done with opendir/readdir — a native directory read, no
// popen("ls") shell-out: that forked a process per scan, broke on names
// containing quotes ("dir "$(...)" — command substitution in double quotes
// would even EXECUTE), and does not exist on bare-bones Android NDK.
class DirIndex {
public:
    void scan(const std::string& dir) {
        dir_ = dir;
        while (dir_.size() > 1 && dir_.back() == '/') dir_.pop_back();
        entries_.clear();
#ifdef _WIN32
        std::string pat = dir_ + "/*";
        WIN32_FIND_DATAA fd;
        HANDLE h = ::FindFirstFileA(pat.c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) return;
        do {
            std::string name(fd.cFileName);
            if (name != "." && name != "..")
                entries_[to_lower(name)] = dir_ + "/" + name;
        } while (::FindNextFileA(h, &fd));
        ::FindClose(h);
#else
        DIR* d = ::opendir(dir_.c_str());
        if (!d) return;
        while (struct dirent* e = ::readdir(d)) {
            const char* dn = e->d_name;
            if (dn[0] == '.' && (dn[1] == 0 || (dn[1] == '.' && dn[2] == 0))) continue;
            entries_[to_lower(dn)] = dir_ + "/" + dn;
        }
        ::closedir(d);
#endif
        // entries_ is a std::map — iteration is name-sorted regardless of
        // readdir order (the old `ls -1` happened to sort; keep that stable).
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
