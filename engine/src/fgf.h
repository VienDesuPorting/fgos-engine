// fgos-engine: FGF archive reader (16Bit/*.fgf, 8Bit/*.fgf).
#pragma once
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace fgos {

struct FGFEntry {
    std::string name;    // e.g. "153.bmp", "sf-001.BMP"
    uint32_t offset = 0; // absolute offset in file
    uint32_t size = 0;
};

class FGFArchive {
public:
    // Header layout (fixed 0x13A14 bytes):
    //   0x0000 DWORD count; 0x04B4 DWORD sizes[count];
    //   0x0960 names[count][0x104] (DWORD 0 + NUL-padded name[0x100]);
    //   0x13A14 data (BMP files back to back).
    bool open(const std::string& path);
    void close();
    ~FGFArchive() { close(); }

    const std::vector<FGFEntry>& entries() const { return entries_; }
    const FGFEntry* find(const std::string& name) const;  // case-insensitive
    std::vector<uint8_t> read(const FGFEntry& e) const;

private:
    std::FILE* f_ = nullptr;
    std::vector<FGFEntry> entries_;
};

} // namespace fgos
