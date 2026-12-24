// fgos-engine: CC/FGOS script text decode check (tools/cc/text_check.cpp).
//
// Loads a script file with the engine loader (XOR sniff + encoding detect)
// and prints the first lines as UTF-8. Used to verify CP1251 (russcr) and
// CP932 (original) decode paths without the SDL front-end.
//
//   g++ -std=c++17 -Iengine/src -o /tmp/text_check tools/cc/text_check.cpp \
//       engine/src/cp932.cpp engine/src/psf.cpp
//   /tmp/text_check path/to/cca0003.dsf | head
#include "psf.h"
#include "cp932.h"
#include <cstdio>
#include <string>

int main(int argc, char** argv) {
    if (argc < 2) { std::fprintf(stderr, "usage: text_check <file>\n"); return 2; }
    fgos::PSF psf;
    if (!psf.load(argv[1])) { std::fprintf(stderr, "load failed\n"); return 1; }
    std::printf("file=%s enc=%s xor=%d\n", psf.file_name.c_str(),
                psf.enc == fgos::Enc::CP1251 ? "cp1251" : "cp932",
                psf.xor_padded ? 1 : 0);
    int shown = 0;
    for (auto& l : psf.lines) {
        std::string s = fgos::utf32_to_utf8(fgos::decode_text(l, psf.enc));
        if (s.empty()) continue;
        std::printf("| %s\n", s.c_str());
        if (++shown >= 10) break;
    }
    return 0;
}
