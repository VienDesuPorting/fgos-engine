// fgos-engine: Ogg Vorbis batch decode check (tools/cc/ogg_check.cpp).
//
// Decodes every .ogg in a directory with the engine decoder (stb_vorbis)
// and prints sample rate / channels / duration stats. Validates the
// se.pd payload after unpacking (FORMATS.md §10.1) without the SDL
// front-end. Exit 1 if any file fails to decode.
//
//   g++ -std=c++17 -Iengine/src -Iengine/third_party -o /tmp/ogg_check \
//       tools/cc/ogg_check.cpp engine/src/ogg.cpp
//   /tmp/ogg_check work/cc/se_pd
#include "ogg.h"
#include "util.h"
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <algorithm>

int main(int argc, char** argv) {
    if (argc < 2) { std::fprintf(stderr, "usage: ogg_check <dir>\n"); return 2; }
    std::string cmd = "ls -1 \"" + std::string(argv[1]) + "\"";
    std::FILE* p = ::popen(cmd.c_str(), "r");
    if (!p) { std::fprintf(stderr, "popen failed\n"); return 2; }
    char line[512];
    std::vector<std::string> names;
    while (std::fgets(line, sizeof line, p)) {
        std::string s(line);
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
        if (s.size() > 4 && s.compare(s.size() - 4, 4, ".ogg") == 0)
            names.push_back(s);
    }
    ::pclose(p);
    std::sort(names.begin(), names.end());

    int ok = 0, fail = 0;
    double total_sec = 0;
    int rates = 0, stereo = 0;
    for (auto& n : names) {
        std::string path = std::string(argv[1]) + "/" + n;
        std::vector<uint8_t> raw = fgos::slurp_file(path);
        int rate = 0, ch = 0;
        std::vector<int16_t> pcm;
        if (!fgos::ogg_decode(raw, rate, ch, pcm)) {
            std::printf("FAIL %s\n", n.c_str());
            fail++;
            continue;
        }
        ok++;
        double sec = (double)(pcm.size() / ch) / rate;
        total_sec += sec;
        if (rate == 44100) rates++;
        if (ch == 2) stereo++;
        if (argc > 2)   // verbose: per-file stats
            std::printf("%-14s %5.2fs %d Hz %d ch %zu samples\n",
                        n.c_str(), sec, rate, ch, pcm.size());
    }
    std::printf("ogg_check: %d/%d декодировано, 44100 Гц: %d, стерео: %d, "
                "суммарно %.1f сек PCM\n",
                ok, (int)names.size(), rates, stereo, total_sec);
    return fail ? 1 : 0;
}
