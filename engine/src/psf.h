// fgos-engine: script loader (.psf FGOS / .dsf Cross Channel).
//
// Both dialects store scripts as plain text with every byte XOR 0xFF *when
// packed* (FGOS .psf always; CC .dsf inside script.pd — same obfuscation,
// inherited from the FGOS pipeline, FORMATS.md §10). The CC russian patch
// ships plain un-obfuscated text files, so the loader sniffs: XOR'd text
// carries 0xF2 0xF5 where plain text has CRLF.
//
// Encoding: CP932 (Japanese originals) or CP1251 (russian patch), per file —
// auto-detected (see cp932.h), overridable per Interpreter.
#pragma once
#include <string>
#include <vector>
#include "cp932.h"

namespace fgos {

struct PSF {
    std::vector<std::string> lines; // raw bytes (CP932 or CP1251), no EOL
    std::string file_name;          // lowercased, no extension (used for jumps)
    Enc enc = Enc::CP932;           // detected/forced encoding of `lines`
    bool xor_padded = true;         // file was XOR-0xFF obfuscated

    bool load(const std::string& path, Enc enc = Enc::Auto);
};

} // namespace fgos
