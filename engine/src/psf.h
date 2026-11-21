// fgos-engine: PSF script loader.
#pragma once
#include <string>
#include <vector>

namespace fgos {

// A .psf file is plain CP932 text with every byte XOR 0xFF (Fgos.exe@0x406AC8
// runs `not dl` over the buffer). The engine treats CRLF and byte 0xFF as line
// separators; we mirror that.
struct PSF {
    std::vector<std::string> lines; // raw CP932 lines
    std::string file_name;          // lowercased, no extension (used for jumps)

    bool load(const std::string& path);
};

} // namespace fgos
