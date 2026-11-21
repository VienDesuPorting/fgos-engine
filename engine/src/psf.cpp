#include "psf.h"
#include <cstdint>

namespace fgos {

bool PSF::load(const std::string& path) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    std::fseek(f, 0, SEEK_END);
    long n = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    std::string raw(n, '\0');
    size_t rd = n ? std::fread(&raw[0], 1, n, f) : 0;
    std::fclose(f);
    raw.resize(rd);

    // undo the XOR-0xFF obfuscation
    for (auto& c : raw) c = (char)(uint8_t)c ^ 0xFF;

    // split: CRLF / lone CR / lone LF / 0xFF all act as separators
    lines.clear();
    std::string cur;
    for (size_t i = 0; i < raw.size(); i++) {
        char c = raw[i];
        if (c == '\r') {
            lines.push_back(cur); cur.clear();
            if (i + 1 < raw.size() && raw[i + 1] == '\n') i++;
        } else if (c == '\n' || c == '\x0F' /* 0xFF after XOR */) {
            lines.push_back(cur); cur.clear();
        } else {
            cur += c;
        }
    }
    lines.push_back(cur);

    // base name
    size_t slash = path.find_last_of("/\\");
    std::string base = slash == std::string::npos ? path : path.substr(slash + 1);
    size_t dot = base.find_last_of('.');
    file_name = dot == std::string::npos ? base : base.substr(0, dot);
    for (auto& c : file_name)
        if (c >= 'A' && c <= 'Z') c += 32;
    return true;
}

} // namespace fgos
