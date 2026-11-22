// fgos-engine: .SAV container reader/writer (format doc in sav.h).
#include "sav.h"
#include <cstdio>
#include <cstring>

namespace fgos {

static const size_t REC_SIZE = 120;
static const size_t NAME_OFF = 4;     // after the type dword
static const size_t NAME_MAX = 32;    // NUL-padded field
static const size_t VAL_OFF = 36;
static const size_t VAL_MAX = 84;     // incl. NUL

SavFile SavFile::create(const char* header, int slots) {
    SavFile f;
    f.header_ = header;
    f.vars_.assign((size_t)slots, SavVar{});
    return f;
}

bool SavFile::load(const std::string& path) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    std::vector<uint8_t> d;
    char buf[4096];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) d.insert(d.end(), buf, buf + n);
    std::fclose(f);

    size_t z = 0;
    while (z < d.size() && d[z] != 0) z++;
    if (z + 4 >= d.size() || z == 0) return false;
    header_.assign((const char*)d.data(), z);
    uint32_t count;
    std::memcpy(&count, d.data() + z + 1, 4);
    size_t off = z + 5;
    if (count > 4096 || off + (size_t)count * REC_SIZE > d.size()) return false;

    vars_.assign((size_t)count, SavVar{});
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t* r = d.data() + off + (size_t)i * REC_SIZE;
        SavVar& v = vars_[i];
        std::memcpy(&v.type, r, 4);
        size_t nz = NAME_OFF;
        while (nz < VAL_OFF && r[nz] != 0) nz++;
        v.name.assign((const char*)r + NAME_OFF, nz - NAME_OFF);
        if (v.type == 1) {
            std::memcpy(&v.int_val, r + VAL_OFF, 4);
        } else if (v.type == 2) {
            size_t vz = VAL_OFF;
            while (vz < REC_SIZE && r[vz] != 0) vz++;
            v.str_val.assign((const char*)r + VAL_OFF, vz - VAL_OFF);
        } else {
            v.type = 0;   // anything odd reads back as an unused slot
        }
    }
    return true;
}

bool SavFile::save(const std::string& path) const {
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    std::fwrite(header_.data(), 1, header_.size() + 1, f);   // incl. NUL
    uint32_t count = (uint32_t)vars_.size();
    std::fwrite(&count, 4, 1, f);

    std::vector<uint8_t> rec(REC_SIZE, 0);
    for (const SavVar& v : vars_) {
        std::fill(rec.begin(), rec.end(), 0);
        uint32_t t = (uint32_t)v.type;
        std::memcpy(rec.data(), &t, 4);
        size_t nm = v.name.size() < NAME_MAX - 1 ? v.name.size() : NAME_MAX - 1;
        std::memcpy(rec.data() + NAME_OFF, v.name.data(), nm);
        if (v.type == 1) {
            std::memcpy(rec.data() + VAL_OFF, &v.int_val, 4);
        } else if (v.type == 2) {
            size_t vs = v.str_val.size() < VAL_MAX - 1 ? v.str_val.size() : VAL_MAX - 1;
            std::memcpy(rec.data() + VAL_OFF, v.str_val.data(), vs);
        }
        std::fwrite(rec.data(), REC_SIZE, 1, f);
    }
    std::fclose(f);
    return true;
}

const SavVar* SavFile::find(const std::string& name) const {
    for (const SavVar& v : vars_)
        if (v.name == name) return &v;
    return nullptr;
}

int32_t SavFile::get_int(const std::string& name, int32_t def) const {
    const SavVar* v = find(name);
    return (v && v->type == 1) ? v->int_val : def;
}

std::string SavFile::get_str(const std::string& name, const std::string& def) const {
    const SavVar* v = find(name);
    return (v && v->type == 2) ? v->str_val : def;
}

static SavVar* find_or_fill(std::vector<SavVar>& vars, const std::string& name) {
    for (SavVar& v : vars)
        if (v.name == name) return &v;
    for (SavVar& v : vars) {
        if (v.type == 0 && v.name.empty()) {
            v.name = name;
            return &v;
        }
    }
    return nullptr;   // table full
}

void SavFile::set_int(const std::string& name, int32_t val) {
    if (SavVar* v = find_or_fill(vars_, name)) {
        v->type = 1;
        v->int_val = val;
        v->str_val.clear();
    }
}

void SavFile::set_str(const std::string& name, const std::string& cp932_bytes) {
    if (SavVar* v = find_or_fill(vars_, name)) {
        v->type = 2;
        v->str_val = cp932_bytes;
        v->int_val = 0;
    }
}

} // namespace fgos
