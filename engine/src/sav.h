// fgos-engine: FGOS .SAV files (reverse of Fgos.exe CFgosData, 0x407600..).
//
// All four save files share one container format (observed from the PC
// reference's own saves; write layout byte-identical):
//
//   "FGOS <KIND> DATA FILE V1.0" 0x00            (header, ASCII)
//   DWORD count                                  (record slots)
//   count * 120 bytes:  record
//
//   record = DWORD type          0 = slot unused, 1 = int, 2 = CP932 string
//          + char  name[32]     NUL-padded ("G_SCRIPT", "A", "CG_17"...)
//          + value  at +36      int: DWORD; string: CP932, NUL-padded,
//                               max 84 bytes incl. terminator
//
// Kinds (CFgosData keeps one table per kind; two live variable tables —
// this+0x00 system 26 slots, this+0x20 game 256 slots — Fgos.exe 0x4076b0
// / 0x407960):
//   SYSTEM.SAV   26  slots "A".."Z"    script variables, persistent across
//                 sessions (written at app exit — 0x4096b3 case 2; loaded
//                 /created at boot). 'C'/'D' carry the player surname /
//                 given name (the name entry commits there: options
//                 0x420c20/0x420c1c; mirrored to G_NAME1/G_NAME2 in game
//                 saves for the slot list).
//   GAME%d.sav  256  slots G_* etc.    engine resume state, written on
//                 save (CFgosData::SaveGameVariable, orchestrator
//                 0x407e80; %s%d.sav with "./SYSTEM/GAME"), d = 1..10 on
//                 the save screen (FILE01..FILE10), d = 0 = quick slot
//                 used by the toolbar << quickload.
//   CLEAR.SAV    26  slots "CA".."CZ"  ending / route clear flags.
//   CG.SAV      100  slots "CG_00"..   CG gallery viewed flags.
//
// GAME records the original writes (0x407e80, verified against a live
// PC-reference save): G_SCRIPT (script name), G_STEP (index of the last
// executed script node — the parser keeps one node per significant line,
// comments/blanks skipped; seek-on-load is 0x408ae0), G_FGFNAME,
// G_GRPINDEX / G_GRPNAME + G_GRPLASTLOAD (CG to re-show: index path when
// G_GRPLASTLOAD=1 — the loader hardcodes event.fgf, 0x408402 sprintf
// "%s.fgf","event"), G_CDTRACK, G_TIME (unix time), G_NAME1/G_NAME2,
// G_TEXT0..G_TEXT12 (the 13 NVL page lines), G_TEXTFIGUR, G_TEXTLINE,
// G_FIG, G_LIN, TOOL, NOVEL.
#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace fgos {

struct SavVar {
    int type = 0;            // 0 unused, 1 int, 2 string
    std::string name;
    int32_t int_val = 0;
    std::string str_val;     // CP932 bytes (string type)
};

class SavFile {
public:
    // Slot table with the given header and fixed slot count.
    static SavFile create(const char* header, int slots);

    bool load(const std::string& path);          // false: missing/bad
    bool save(const std::string& path) const;    // byte-layout compatible

    const SavVar* find(const std::string& name) const;
    // find + value helpers (missing record -> def)
    int32_t get_int(const std::string& name, int32_t def = 0) const;
    std::string get_str(const std::string& name, const std::string& def = "") const;

    void set_int(const std::string& name, int32_t v);
    void set_str(const std::string& name, const std::string& cp932_bytes);

    // ---- UTF-8 extension block ----
    // The standard records carry strings as CP932 in an 84-byte field
    // (VAL_MAX): translated text does not survive that — CP932 has no
    // codepoints for —/…/«», lines over 83 bytes truncate mid-word, and
    // Cyrillic only round-trips through this engine's private table.
    // set_str_utf8 additionally stores the exact UTF-8 bytes in a
    // trailing section appended AFTER the count*120 records ("FGOSTXT1"
    // magic). The original engine reads exactly count*120 after the
    // header, so it never sees the section; ours prefers it on load.
    // Register only records whose CP932 copy is lossy — JP saves stay
    // byte-identical to the original's own writes. set_str (the CP932
    // record) stays the caller's job so both are always written.
    void set_str_utf8(const std::string& name, const std::string& utf8_bytes);
    // false: no extension entry for this name (use the CP932 record)
    bool get_str_utf8(const std::string& name, std::string& out) const;

    // string record value field: bytes incl. NUL (83 usable)
    static constexpr size_t VAL_MAX = 84;

    const std::vector<SavVar>& slots() const { return vars_; }
    std::vector<SavVar>& slots() { return vars_; }

private:
    std::string header_;
    std::vector<SavVar> vars_;
    std::map<std::string, std::string> ext_;   // name -> exact UTF-8 bytes
};

} // namespace fgos
