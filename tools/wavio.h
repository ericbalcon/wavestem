#pragma once
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
static bool readWav(const char* p, std::vector<std::vector<float>>& ch, int& sr) {
    FILE* f = fopen(p, "rb"); if (!f) return false;
    std::vector<uint8_t> b; uint8_t tmp[65536]; size_t n;
    while ((n = fread(tmp, 1, sizeof tmp, f)) > 0) b.insert(b.end(), tmp, tmp + n);
    fclose(f);
    size_t o = 12; int fmt = 1, nc = 2, bits = 16;
    while (o + 8 <= b.size()) {
        uint32_t sz; memcpy(&sz, &b[o + 4], 4);
        if (!memcmp(&b[o], "fmt ", 4)) { uint16_t v; memcpy(&v, &b[o + 8], 2); fmt = v; memcpy(&v, &b[o + 10], 2); nc = v; uint32_t s; memcpy(&s, &b[o + 12], 4); sr = (int) s; memcpy(&v, &b[o + 22], 2); bits = v; if (fmt == 0xFFFE) fmt = bits == 32 ? 3 : 1; }
        if (!memcmp(&b[o], "data", 4)) {
            size_t bps = bits / 8, frames = sz / (bps * nc);
            ch.assign(nc, std::vector<float>(frames));
            for (size_t i = 0; i < frames; ++i) for (int c = 0; c < nc; ++c) {
                const uint8_t* q = &b[o + 8 + (i * nc + c) * bps];
                float v = 0;
                if (fmt == 3) memcpy(&v, q, 4);
                else if (bits == 16) { int16_t s; memcpy(&s, q, 2); v = s / 32768.f; }
                else if (bits == 24) { int32_t s = (q[0] << 8) | (q[1] << 16) | (q[2] << 24); v = s / 2147483648.f; }
                ch[c][i] = v;
            }
            return true;
        }
        o += 8 + sz + (sz & 1);
    }
    return false;
}
static void writeWav(const std::string& p, const std::vector<float>& l, const std::vector<float>& r, int sr) {
    FILE* f = fopen(p.c_str(), "wb"); uint32_t n = (uint32_t) l.size(), d = n * 8;
    auto w32 = [&](uint32_t v) { fwrite(&v, 4, 1, f); }; auto w16 = [&](uint16_t v) { fwrite(&v, 2, 1, f); };
    fwrite("RIFF", 1, 4, f); w32(36 + d); fwrite("WAVEfmt ", 1, 8, f); w32(16); w16(3); w16(2); w32(sr); w32(sr * 8); w16(8); w16(32);
    fwrite("data", 1, 4, f); w32(d);
    for (uint32_t i = 0; i < n; ++i) { fwrite(&l[i], 4, 1, f); fwrite(&r[i], 4, 1, f); }
    fclose(f);
}

