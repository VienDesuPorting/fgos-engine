#include "fgf.h"
#include <cstring>

namespace fgos {

static uint32_t rd_u32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

bool FGFArchive::open(const std::string& path) {
    close();
    f_ = std::fopen(path.c_str(), "rb");
    if (!f_) return false;
    uint8_t hdr[0x20];
    if (std::fread(hdr, 1, sizeof hdr, f_) != sizeof hdr) { close(); return false; }
    uint32_t count = rd_u32(hdr);
    if (count == 0 || count > 100000) { close(); return false; }

    // sizes at 0x4B4
    std::vector<uint8_t> sizes(4ull * count);
    if (std::fseek(f_, 0x4B4, SEEK_SET) != 0 ||
        std::fread(sizes.data(), 1, sizes.size(), f_) != sizes.size()) { close(); return false; }

    // names at 0x960, stride 0x104 (DWORD + name[0x100])
    entries_.clear();
    entries_.reserve(count);
    std::vector<char> namebuf(0x100);
    long data_off = 0x13A14;
    for (uint32_t i = 0; i < count; i++) {
        FGFEntry e;
        e.size = rd_u32(&sizes[4 * i]);
        e.offset = (uint32_t)data_off;
        data_off += e.size;
        if (std::fseek(f_, 0x960 + (long)i * 0x104 + 4, SEEK_SET) != 0) { close(); return false; }
        if (std::fread(namebuf.data(), 1, namebuf.size(), f_) != namebuf.size()) { close(); return false; }
        namebuf.back() = '\0';
        e.name = std::string(namebuf.data());
        entries_.push_back(std::move(e));
    }
    return true;
}

void FGFArchive::close() {
    if (f_) std::fclose(f_);
    f_ = nullptr;
    entries_.clear();
}

const FGFEntry* FGFArchive::find(const std::string& name) const {
    std::string key;
    key.reserve(name.size());
    for (char c : name) key += (c >= 'A' && c <= 'Z') ? char(c + 32) : c;
    for (const auto& e : entries_) {
        if (e.name.size() == key.size()) {
            bool eq = true;
            for (size_t i = 0; i < key.size(); i++) {
                char c = e.name[i];
                if (c >= 'A' && c <= 'Z') c = char(c + 32);
                if (c != key[i]) { eq = false; break; }
            }
            if (eq) return &e;
        }
    }
    return nullptr;
}

std::vector<uint8_t> FGFArchive::read(const FGFEntry& e) const {
    std::vector<uint8_t> buf(e.size);
    if (!f_) return buf;
    if (std::fseek(f_, e.offset, SEEK_SET) != 0) return {};
    if (e.size && std::fread(buf.data(), 1, e.size, f_) != e.size) return {};
    return buf;
}

} // namespace fgos
