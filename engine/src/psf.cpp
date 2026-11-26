#include "psf.h"
#include <cstdint>
#include <cstdio>

namespace fgos {

bool PSF::load(const std::string& path, Enc enc) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    std::fseek(f, 0, SEEK_END);
    long n = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    std::string raw(n, '\0');
    size_t rd = n ? std::fread(&raw[0], 1, n, f) : 0;
    std::fclose(f);
    raw.resize(rd);

    // XOR-0xFF obfuscation sniff: packed scripts carry 0xF2 0xF5 where plain
    // text has CRLF (0x0D 0x0A ^ 0xFF). Whichever occurs more wins; a pure
    // ASCII file without either stays "plain" (XOR would be a no-op
    // visually only for commands, and SM .psf always has XOR'd CRLFs).
    size_t xor_crlf = 0, plain_crlf = 0;
    for (size_t i = 0; i + 1 < raw.size(); i++) {
        if ((uint8_t)raw[i] == 0xF2 && (uint8_t)raw[i + 1] == 0xF5) xor_crlf++;
        else if (raw[i] == '\r' && raw[i + 1] == '\n') plain_crlf++;
    }
    xor_padded = xor_crlf > plain_crlf;
    if (xor_padded) {
        for (auto& c : raw) c = (char)(uint8_t)c ^ 0xFF;
    }

    // split: CRLF / lone CR / lone LF / 0xFF all act as separators
    // (0xFF appears in XOR'd SM files as a separator byte; after the XOR
    // undo above it reads back as 0x0F)
    lines.clear();
    std::string cur;
    size_t start = 0;
    // strip a UTF-8 BOM (psf_translate.py rebuild --enc utf8 marks the
    // file with one; detect_encoding keys off it). The BOM is plain text
    // after de-obfuscation, so it sits at offset 0 before any separator.
    if (raw.size() >= 3 && (uint8_t)raw[0] == 0xEF &&
        (uint8_t)raw[1] == 0xBB && (uint8_t)raw[2] == 0xBF)
        start = 3;
    for (size_t i = start; i < raw.size(); i++) {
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

    // encoding: forced, or sniffed over the de-obfuscated bytes
    this->enc = enc == Enc::Auto ? detect_encoding(raw) : enc;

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
