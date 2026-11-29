// Audio tests (MIT): decoders (WAV PCM 8/16, MS ADPCM, IMA ADPCM, cue/smpl loops, MP3), soundscripts + soundscapes
// from a temp dir mounted with rf::mountDirectory, and offline mixer rendering (levels, pan, falloff, loop, pause,
// resampling, streaming). All audio here is synthesized by the test itself (sines / DC); no game data is used.
#include "audio/audio.h"
#include "audio/decode.h"
#include "audio/default_sounds.h"
#include "audio/mixer.h"
#include "audio/soundscripts.h"
#include "core/vfs.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace rf;
using namespace rf::audio;

static int g_fail = 0, g_checks = 0;
#define CHECK(c) do { ++g_checks; if (!(c)) { ++g_fail; std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECKF(c, ...) do { ++g_checks; if (!(c)) { ++g_fail; std::fprintf(stderr, "FAIL %s:%d: %s  ", __FILE__, __LINE__, #c); std::fprintf(stderr, __VA_ARGS__); std::fprintf(stderr, "\n"); } } while (0)

// ------------------------------------------------------------------ WAV writer (test-only)
static void put16(Bytes& b, int v) { b.push_back((uint8_t)(v & 255)); b.push_back((uint8_t)((v >> 8) & 255)); }
static void put32(Bytes& b, uint32_t v) { for (int i = 0; i < 4; i++) b.push_back((uint8_t)((v >> (8 * i)) & 255)); }
static void putTag(Bytes& b, const char* t) { b.insert(b.end(), t, t + 4); }
static void chunk(Bytes& out, const char* tag, const Bytes& body) {
    putTag(out, tag); put32(out, (uint32_t)body.size()); out.insert(out.end(), body.begin(), body.end());
    if (body.size() & 1) out.push_back(0);
}
struct WavSpec { int fmt = 1, ch = 1, rate = 22050, bits = 16, blockAlign = 0; Bytes fmtExtra; bool haveExtra = false; };
static Bytes makeWav(const WavSpec& s, const Bytes& data, const std::vector<std::pair<std::string, Bytes>>& extra = {}) {
    Bytes fmt;
    int ba = s.blockAlign ? s.blockAlign : s.ch * s.bits / 8;
    put16(fmt, s.fmt); put16(fmt, s.ch); put32(fmt, s.rate);
    put32(fmt, (uint32_t)(s.rate * ba)); put16(fmt, ba); put16(fmt, s.bits);
    if (s.haveExtra) { put16(fmt, (int)s.fmtExtra.size()); fmt.insert(fmt.end(), s.fmtExtra.begin(), s.fmtExtra.end()); }
    Bytes body; putTag(body, "WAVE");
    chunk(body, "fmt ", fmt);
    for (auto& [t, b] : extra) if (t != "data_after") chunk(body, t.c_str(), b);
    chunk(body, "data", data);
    for (auto& [t, b] : extra) if (t == "data_after") chunk(body, "smpl", b);
    Bytes out; putTag(out, "RIFF"); put32(out, (uint32_t)body.size()); out.insert(out.end(), body.begin(), body.end());
    return out;
}
static std::vector<int16_t> sine(int n, int rate, float hz, float amp, float phase = 0) {
    std::vector<int16_t> v(n);
    for (int i = 0; i < n; i++) v[i] = (int16_t)std::lround(amp * 32767.f * std::sin(phase + 2 * 3.14159265f * hz * i / rate));
    return v;
}
static Bytes pcm16(const std::vector<int16_t>& s) { Bytes b; for (int16_t x : s) put16(b, x); return b; }
static Bytes wav16(const std::vector<int16_t>& s, int ch, int rate, const std::vector<std::pair<std::string, Bytes>>& extra = {}) {
    WavSpec w; w.ch = ch; w.rate = rate; return makeWav(w, pcm16(s), extra);
}
static std::shared_ptr<const Bytes> share(Bytes b) { return std::make_shared<const Bytes>(std::move(b)); }

// ------------------------------------------------------------------ MS ADPCM encoder (test-only, from the format description)
static const int kCoef[7][2] = {{256, 0}, {512, -256}, {0, 0}, {192, 64}, {240, 0}, {460, -208}, {392, -232}};
static const int kAdapt[16] = {230, 230, 230, 230, 307, 409, 512, 614, 768, 614, 512, 409, 307, 230, 230, 230};
// Encodes interleaved `in` (ch channels); `recon` receives the exact decoder output the bitstream represents.
static Bytes msAdpcmEncode(const std::vector<int16_t>& in, int ch, int blockAlign, std::vector<int16_t>& recon, int& spb) {
    spb = (blockAlign - 7 * ch) * 2 / ch + 2;
    size_t frames = in.size() / ch;
    Bytes out; recon.clear();
    for (size_t f0 = 0, blk = 0; f0 < frames; f0 += spb, blk++) {
        size_t n = std::min<size_t>(spb, frames - f0);
        auto X = [&](size_t f, int c) -> int { return f0 + f < frames ? in[(f0 + f) * ch + c] : 0; };
        int pi = (int)(blk % 7);
        int delta[2], s1[2], s2[2];
        Bytes b;
        for (int c = 0; c < ch; c++) b.push_back((uint8_t)pi);
        for (int c = 0; c < ch; c++) { delta[c] = 32; put16(b, delta[c]); }
        for (int c = 0; c < ch; c++) { s1[c] = X(1, c); put16(b, s1[c]); }
        for (int c = 0; c < ch; c++) { s2[c] = X(0, c); put16(b, s2[c]); }
        std::vector<int16_t> rb((size_t)spb * ch, 0);
        for (int c = 0; c < ch; c++) { rb[c] = (int16_t)s2[c]; rb[ch + c] = (int16_t)s1[c]; }
        int nib = 0; bool hi = true; uint8_t cur = 0;
        for (int f = 2; f < spb; f++)
            for (int c = 0; c < ch; c++) {
                int pred = (s1[c] * kCoef[pi][0] + s2[c] * kCoef[pi][1]) >> 8;
                int e = X(f, c) - pred;
                int q = (int)std::lround((double)e / delta[c]);
                q = std::clamp(q, -8, 7);
                int v = std::clamp(pred + q * delta[c], -32768, 32767);
                s2[c] = s1[c]; s1[c] = v;
                nib = q & 15;
                delta[c] = std::max(16, (kAdapt[nib] * delta[c]) >> 8);
                rb[(size_t)f * ch + c] = (int16_t)v;
                if (hi) { cur = (uint8_t)(nib << 4); hi = false; } else { b.push_back(cur | (uint8_t)nib); hi = true; }
            }
        if (!hi) b.push_back(cur);
        b.resize(blockAlign, 0);
        out.insert(out.end(), b.begin(), b.end());
        recon.insert(recon.end(), rb.begin(), rb.begin() + n * ch);
    }
    return out;
}

// IMA ADPCM encoder (test-only), 4-bit, WAV block layout (8 samples per 4-byte group per channel).
static const int kImaStep[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107,
    118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963,
    1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894,
    6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767};
static const int kImaIdx[16] = {-1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8};
static Bytes imaEncodeMono(const std::vector<int16_t>& in, int blockAlign, std::vector<int16_t>& recon, int& spb) {
    spb = (blockAlign - 4) * 2 + 1;
    Bytes out; recon.clear();
    int idx = 0;
    for (size_t f0 = 0; f0 < in.size(); f0 += spb) {
        size_t n = std::min<size_t>(spb, in.size() - f0);
        int pred = in[f0];
        Bytes b; put16(b, pred); b.push_back((uint8_t)idx); b.push_back(0);
        recon.push_back((int16_t)pred);
        std::vector<uint8_t> nibs;
        for (int f = 1; f < spb; f++) {
            int x = f0 + f < in.size() ? in[f0 + f] : pred;
            int step = kImaStep[idx], d = x - pred, code = 0;
            if (d < 0) { code = 8; d = -d; }
            int diff = step >> 3;
            if (d >= step) { code |= 4; d -= step; diff += step; }
            if (d >= step >> 1) { code |= 2; d -= step >> 1; diff += step >> 1; }
            if (d >= step >> 2) { code |= 1; diff += step >> 2; }
            pred = std::clamp((code & 8) ? pred - diff : pred + diff, -32768, 32767);
            idx = std::clamp(idx + kImaIdx[code], 0, 88);
            nibs.push_back((uint8_t)code);
            if ((size_t)f < n) recon.push_back((int16_t)pred);
        }
        for (size_t i = 0; i + 1 < nibs.size() + 1; i += 2) b.push_back((uint8_t)(nibs[i] | ((i + 1 < nibs.size() ? nibs[i + 1] : 0) << 4)));
        b.resize(blockAlign, 0);
        out.insert(out.end(), b.begin(), b.end());
    }
    return out;
}

static std::vector<float> decodeAllF(const Bytes& file, StreamInfo& info) {
    std::string err;
    auto d = openDecoder(share(file), err);
    if (!d) { std::fprintf(stderr, "decode error: %s\n", err.c_str()); return {}; }
    info = d->info();
    std::vector<float> out, buf(1000 * info.channels);
    for (;;) { size_t n = d->read(buf.data(), 1000); if (!n) break; out.insert(out.end(), buf.begin(), buf.begin() + n * info.channels); }
    return out;
}

// Synthetic 0.25 s 1 kHz sine, 22050 Hz mono, MPEG-2 layer III 32 kbps (made with an MP3 encoder for this test).
static const uint8_t kTestMp3[] = {
    0xff, 0xf3, 0x40, 0xc4, 0x00, 0x14, 0x58, 0x8a, 0x90, 0x1f, 0x4f, 0x78, 0x00, 0x52, 0x49, 0x2d, 0xc1, 0xfb, 0xf7, 0xef, 0xdf, 0xbf, 0xbd, 0xef,
    0x4a, 0x3c, 0x78, 0xf1, 0xe4, 0x4a, 0x52, 0xef, 0xd5, 0xea, 0xf7, 0xf6, 0x60, 0x2f, 0x82, 0x68, 0x06, 0x70, 0x91, 0x8b, 0x99, 0x96, 0xce, 0xfe,
    0xe0, 0xf8, 0xc0, 0x40, 0x10, 0x76, 0x0f, 0x9f, 0xe7, 0x28, 0xf3, 0xfc, 0xa7, 0x9f, 0xe5, 0x3c, 0xff, 0x47, 0xbf, 0xa3, 0x82, 0x00, 0xf8, 0x7e,
    0x27, 0x02, 0x02, 0x0e, 0x90, 0x07, 0xcf, 0xe0, 0x40, 0xc7, 0x0f, 0xf4, 0x78, 0x3e, 0x0f, 0x83, 0xe0, 0xf8, 0x10, 0x10, 0x04, 0x03, 0x0a, 0x82,
    0x08, 0x00, 0x03, 0x0c, 0x30, 0xc2, 0x01, 0x40, 0xff, 0xf3, 0x42, 0xc4, 0x09, 0x16, 0xc1, 0xca, 0xb5, 0x97, 0x8d, 0x98, 0x02, 0x00, 0x12, 0x43,
    0x0d, 0xe1, 0xca, 0x1d, 0xbe, 0x23, 0x21, 0x15, 0xf3, 0x21, 0xca, 0x0d, 0x29, 0x44, 0x78, 0x4b, 0x73, 0x70, 0x6c, 0x80, 0xb8, 0x22, 0x78, 0xbc,
    0x0b, 0x00, 0xd6, 0x28, 0x54, 0xa3, 0x1a, 0x28, 0x11, 0x40, 0x90, 0xef, 0xf1, 0xce, 0x1c, 0xe2, 0x89, 0x15, 0x22, 0xbf, 0xf9, 0x91, 0x78, 0xbc,
    0x62, 0x5d, 0x2e, 0xa5, 0xff, 0xfa, 0x46, 0x4b, 0x45, 0x15, 0x24, 0x92, 0xff, 0xff, 0xf4, 0x4c, 0x54, 0x0d, 0x09, 0x42, 0x40, 0xd0, 0x97, 0xff,
    0xe1, 0x20, 0x68, 0x4a, 0x12, 0x0e, 0x95, 0xff, 0xfc, 0xb2, 0x28, 0x12, 0x75, 0x03, 0x70, 0xc0, 0xa0, 0xff, 0xf3, 0x40, 0xc4, 0x0a, 0x15, 0xb8,
    0x9e, 0x1c, 0x01, 0xd7, 0xe8, 0x00, 0x60, 0x14, 0x00, 0xbe, 0x06, 0x03, 0x20, 0x05, 0x20, 0x3c, 0x03, 0x60, 0x30, 0x3c, 0xc1, 0xfe, 0x03, 0x0a,
    0x7c, 0x2a, 0xe0, 0x31, 0x09, 0xce, 0x32, 0x03, 0x5e, 0x6c, 0x74, 0x13, 0x2e, 0x79, 0xb3, 0x8f, 0x51, 0x03, 0x27, 0x4d, 0x83, 0x3a, 0x49, 0x43,
    0x0c, 0xc1, 0x03, 0x01, 0x40, 0x13, 0x07, 0x81, 0x54, 0xb9, 0x4d, 0xe6, 0x83, 0x2a, 0x87, 0x9e, 0xcd, 0xce, 0xef, 0x9f, 0xae, 0x5f, 0x97, 0xfa,
    0x7f, 0xfd, 0xca, 0xff, 0xff, 0x67, 0xfd, 0x3f, 0xea, 0xd9, 0xd5, 0xfd, 0xfd, 0x5a, 0x88, 0xf1, 0x9c, 0x1f, 0xc5, 0x50, 0x59, 0x58, 0x01, 0x18,
    0x03, 0xff, 0xf3, 0x42, 0xc4, 0x0e, 0x14, 0x68, 0x9e, 0x1c, 0x00, 0xa7, 0xfa, 0xc0, 0x42, 0x34, 0xc0, 0x3e, 0x00, 0x80, 0xc0, 0x77, 0x01, 0x04,
    0xc1, 0x08, 0x02, 0x08, 0xc3, 0xd3, 0x0c, 0x3c, 0xde, 0xbb, 0x08, 0x98, 0xe3, 0xed, 0x8c, 0xc3, 0x15, 0x28, 0xc2, 0x41, 0xdc, 0xc0, 0xb0, 0xc8,
    0x08, 0x0a, 0x85, 0xc0, 0x44, 0xd1, 0x6e, 0x51, 0xf9, 0xf9, 0xdb, 0xfa, 0x6e, 0x67, 0x72, 0x05, 0x23, 0x25, 0x2f, 0xaa, 0x9a, 0x3f, 0xff, 0xd2,
    0xbf, 0xff, 0xdb, 0xec, 0xdc, 0xdb, 0x7f, 0xaf, 0x67, 0x62, 0x8d, 0x30, 0x02, 0xa7, 0x2f, 0x0f, 0xd2, 0xe7, 0xca, 0xbc, 0x62, 0x7e, 0x00, 0x47,
    0xb0, 0x21, 0x0d, 0x75, 0x30, 0x1e, 0x02, 0xe3, 0x04, 0x10, 0xff, 0xf3, 0x40, 0xc4, 0x18, 0x14, 0x70, 0x96, 0x2a, 0x14, 0x0e, 0x3c, 0x84, 0x63,
    0x30, 0x90, 0x10, 0x23, 0x1f, 0xdb, 0x71, 0x3f, 0x3f, 0x41, 0x43, 0x17, 0x81, 0x47, 0x32, 0x06, 0x07, 0x43, 0x04, 0x30, 0x1b, 0x01, 0x01, 0x02,
    0x03, 0xd8, 0x23, 0xbf, 0x0e, 0x46, 0xe9, 0xce, 0x5b, 0xb9, 0xbd, 0xe8, 0x6d, 0xf4, 0xf4, 0x6b, 0x45, 0x81, 0x3e, 0xb9, 0x8e, 0xeb, 0xa9, 0xff,
    0xff, 0xf6, 0x76, 0x8d, 0xf5, 0xf1, 0x5c, 0x87, 0xbe, 0xfd, 0xf9, 0xea, 0xdc, 0x21, 0xd6, 0x52, 0xa2, 0x11, 0x42, 0xca, 0x18, 0x35, 0x98, 0x01,
    0x80, 0x29, 0x18, 0x03, 0xe0, 0x54, 0x98, 0x07, 0x40, 0xdf, 0x18, 0x09, 0x2a, 0x83, 0x98, 0x5e, 0xc3, 0x70, 0xff, 0xf3, 0x42, 0xc4, 0x21, 0x14,
    0x60, 0x9a, 0x1c, 0x00, 0x0e, 0x7e, 0x84, 0x18, 0x23, 0x40, 0xa4, 0x18, 0x84, 0x40, 0x34, 0x98, 0x18, 0x20, 0x12, 0x18, 0x0a, 0x00, 0x05, 0x80,
    0x80, 0x46, 0x0c, 0x00, 0x65, 0x03, 0x96, 0xeb, 0xcf, 0x2b, 0x9a, 0x3b, 0xd1, 0xae, 0x89, 0x96, 0xdb, 0x77, 0x7f, 0xff, 0xfd, 0xb6, 0xd9, 0xff,
    0xd7, 0x5f, 0xab, 0xea, 0xff, 0x67, 0xd6, 0x9a, 0xad, 0xd4, 0x00, 0x2d, 0x2b, 0xac, 0x7e, 0xd5, 0x42, 0xb3, 0xca, 0xac, 0x69, 0xfe, 0x72, 0x58,
    0x72, 0x5e, 0x81, 0x40, 0x00, 0xc0, 0x38, 0x07, 0xcc, 0x11, 0x42, 0x20, 0xc5, 0x92, 0x0c, 0xcf, 0x27, 0x09, 0x50, 0xcf, 0xf9, 0x63, 0xd9, 0x23,
    0xcc, 0x9a, 0x2c, 0xff, 0xf3, 0x40, 0xc4, 0x2b, 0x12, 0x40, 0x92, 0x32, 0x34, 0x0f, 0xb8, 0x88, 0x30, 0xc0, 0x34, 0x0c, 0x06, 0x45, 0x16, 0x24,
    0xfc, 0xda, 0x05, 0x8e, 0xab, 0x42, 0x6a, 0xa6, 0x8f, 0x7f, 0xf7, 0xdd, 0xff, 0xdb, 0xbb, 0xff, 0xd5, 0xfa, 0xbe, 0xef, 0xff, 0xe9, 0xff, 0xea,
    0xd6, 0x50, 0x1d, 0x64, 0x70, 0xda, 0x0c, 0x10, 0x01, 0xcf, 0x03, 0xb1, 0x0c, 0x03, 0x30, 0x04, 0xcc, 0x06, 0x20, 0x0a, 0x8c, 0x0e, 0x30, 0x14,
    0x4c, 0x35, 0x60, 0x2d, 0x0d, 0xb0, 0x80, 0x5b, 0x4d, 0xeb, 0xc0, 0x0c, 0x84, 0x48, 0xcc, 0x2b, 0x19, 0x8c, 0x0a, 0x0a, 0xc0, 0xa0, 0x70, 0x58,
    0x01, 0x52, 0xa6, 0xe3, 0x1c, 0xb1, 0x3d, 0x7b, 0xdc, 0xdf, 0xeb, 0xff, 0xf3, 0x42, 0xc4, 0x3d, 0x12, 0x38, 0x9e, 0x20, 0x00, 0x9f, 0xfa, 0xc0,
    0x95, 0xff, 0xff, 0xfa, 0xf4, 0x2f, 0xff, 0xff, 0xff, 0xfe, 0xbf, 0xd9, 0x8d, 0xc0, 0x03, 0x25, 0x55, 0x8f, 0xec, 0x8f, 0x67, 0xd6, 0x60, 0x45,
    0xca, 0x84, 0x3c, 0x32, 0xe0, 0x04, 0x88, 0x1b, 0x71, 0x80, 0xc8, 0x12, 0x98, 0x1b, 0x02, 0x81, 0x84, 0x08, 0x6b, 0x98, 0xe8, 0x4c, 0xa1, 0xf0,
    0xa1, 0xb9, 0x9d, 0x36, 0x6c, 0x7a, 0xb3, 0x79, 0x8c, 0x03, 0x00, 0x20, 0x7a, 0x60, 0x35, 0xf7, 0xf2, 0x37, 0x18, 0xa4, 0x3f, 0xee, 0x67, 0xd7,
    0xd3, 0xd3, 0xd1, 0xfe, 0x8f, 0x5d, 0x5f, 0x5f, 0xfe, 0xcf, 0x4f, 0xff, 0xd5, 0xb7, 0x42, 0xff, 0xeb, 0xce, 0x13, 0x84, 0xff, 0xf3, 0x40, 0xc4,
    0x50, 0x12, 0xa8, 0x96, 0x2e, 0x14, 0x97, 0xb8, 0xc0, 0xd8, 0x59, 0x38, 0x03, 0x00, 0x20, 0x20, 0x80, 0x06, 0x80, 0x46, 0x06, 0x01, 0xb8, 0x05,
    0x60, 0x60, 0x0a, 0x80, 0x0e, 0x06, 0x02, 0x30, 0x24, 0x40, 0x61, 0x09, 0x05, 0x68, 0x06, 0x1e, 0xc2, 0x1d, 0xc0, 0x60, 0x42, 0x8d, 0x6e, 0x71,
    0xd2, 0x24, 0x78, 0x7a, 0x36, 0x69, 0xca, 0x8e, 0x66, 0xb8, 0x82, 0xdb, 0x18, 0x20, 0x15, 0x02, 0x83, 0x8c, 0x5d, 0xf8, 0xdf, 0xca, 0x38, 0xbf,
    0xfa, 0x3c, 0xef, 0x77, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xd7, 0x04, 0x3a, 0x54, 0xa5, 0x55, 0x00, 0x51, 0x2a, 0x55, 0x1b, 0x0d, 0x46,
    0xa2, 0xd0, 0x00, 0x03, 0xff, 0xf3, 0x42, 0xc4, 0x60, 0x13, 0xf8, 0xa2, 0x24, 0x01, 0x57, 0xe8, 0x00, 0xfc, 0xbc, 0x0a, 0x2b, 0x35, 0x0f, 0x72,
    0xc1, 0xe5, 0x22, 0x91, 0x66, 0x39, 0xdd, 0xb6, 0x1e, 0xf3, 0xb4, 0x90, 0x4a, 0xbf, 0x66, 0x01, 0x90, 0x8a, 0xc3, 0x28, 0x13, 0xb4, 0x4c, 0x8b,
    0x22, 0x8c, 0xf1, 0x27, 0x20, 0x04, 0x40, 0x63, 0x47, 0x09, 0x49, 0xd0, 0xb0, 0x0b, 0x30, 0x5e, 0xd0, 0x0e, 0x30, 0xba, 0x92, 0x38, 0x41, 0x62,
    0x4c, 0x9a, 0xf8, 0x01, 0xb8, 0x9b, 0x00, 0xb7, 0x85, 0x8c, 0x06, 0xf8, 0x3a, 0xc3, 0x22, 0x8a, 0xe8, 0xd1, 0x11, 0xd7, 0xf0, 0xc8, 0x82, 0xb5,
    0x0b, 0xab, 0x10, 0x94, 0x4e, 0x62, 0xe4, 0x15, 0x66, 0x44, 0xf1, 0xd4, 0x8c, 0xff, 0xf3, 0x40, 0xc4, 0x6c, 0x25, 0x5a, 0x2b, 0x1b, 0x1f, 0x98,
    0x90, 0x6f, 0x4b, 0xa6, 0x3f, 0xf1, 0x0a, 0x12, 0x02, 0xc8, 0x1f, 0xc5, 0xc6, 0x4a, 0x92, 0xe4, 0x10, 0x89, 0x31, 0x34, 0x91, 0xb1, 0x8d, 0x16,
    0x5f, 0xff, 0xc9, 0xc5, 0x95, 0x0c, 0xcd, 0xcc, 0xd2, 0x34, 0x48, 0xd1, 0x67, 0x8c, 0xd4, 0x51, 0x2e, 0x3f, 0x94, 0xaa, 0x6e, 0x39, 0x89, 0xd1,
    0x3a, 0x34, 0x99, 0x9b, 0x4e, 0x52, 0x72, 0xcc, 0xda, 0x86, 0x9a, 0x27, 0x4a, 0xb7, 0x5d, 0xb8, 0x9e, 0x89, 0xa9, 0x2d, 0x49, 0x05, 0xf0, 0x2a,
    0x89, 0x31, 0x75, 0x08, 0xe8, 0x1e, 0x4e, 0x20, 0x83, 0x50, 0x6a, 0x4d, 0x70, 0x94, 0x0d, 0x8f, 0x5a, 0x5c, 0xf4, 0xd7, 0xac, 0xff, 0xf3, 0x42,
    0xc4, 0x31, 0x14, 0x59, 0x0d, 0xd8, 0x01, 0xcf, 0x60, 0x00, 0xbb, 0x9a, 0x5c, 0xb9, 0xef, 0x65, 0x6a, 0xdf, 0x64, 0xc5, 0x6b, 0xb3, 0x65, 0xcb,
    0xba, 0xcb, 0xac, 0xf0, 0x57, 0xc4, 0xa5, 0x41, 0x53, 0xa2, 0x23, 0xc2, 0x20, 0xec, 0x35, 0xfe, 0x22, 0x83, 0x55, 0x4c, 0x41, 0x4d, 0x45, 0x33,
    0x2e, 0x31, 0x30, 0x30, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55,
    0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55,
    0x55, 0x55, 0x55, 0x55, 0x55, 0x55,
};

// ------------------------------------------------------------------ decoder tests
static void testPcm() {
    auto s = sine(2205, 22050, 441, 0.5f);
    StreamInfo in;
    auto f = decodeAllF(wav16(s, 1, 22050), in);
    CHECK(in.codec == Codec::Pcm && in.channels == 1 && in.rate == 22050 && in.bits == 16 && in.frames == 2205);
    CHECK(f.size() == 2205);
    float maxErr = 0;
    for (size_t i = 0; i < f.size() && i < s.size(); i++) maxErr = std::max(maxErr, std::fabs(f[i] - s[i] / 32768.f));
    CHECK(maxErr < 1e-6f);
    CHECK(in.loopStart < 0);

    // 8-bit stereo: L = sine, R = inverted sine, unsigned samples
    Bytes d8;
    auto s8 = sine(1000, 11025, 300, 0.8f);
    for (int16_t x : s8) { int v = x / 256; d8.push_back((uint8_t)(128 + v)); d8.push_back((uint8_t)(128 - v)); }
    WavSpec w; w.ch = 2; w.rate = 11025; w.bits = 8;
    auto f8 = decodeAllF(makeWav(w, d8), in);
    CHECK(in.channels == 2 && in.rate == 11025 && in.frames == 1000 && f8.size() == 2000);
    float e8 = 0;
    for (int i = 0; i < 1000; i++) { e8 = std::max(e8, std::fabs(f8[i * 2] - s8[i] / 32768.f)); e8 = std::max(e8, std::fabs(f8[i * 2] + f8[i * 2 + 1])); }
    CHECKF(e8 < 0.01f, "e8=%f", e8);

    // decodeAll -> int16 and seek
    std::vector<int16_t> pcm; std::string err;
    CHECK(decodeAll(share(wav16(s, 1, 22050)), pcm, in, err) && pcm.size() == 2205 && std::abs(pcm[100] - s[100]) <= 1);
    auto dec = openDecoder(share(wav16(s, 1, 22050)), err);
    float one = 0;
    CHECK(dec && dec->seek(500) && dec->read(&one, 1) == 1 && std::fabs(one - s[500] / 32768.f) < 1e-6f);

    // garbage / unsupported
    Bytes junk = {'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E'};
    CHECK(!openDecoder(share(junk), err));
    CHECK(!openDecoder(share(Bytes{1, 2, 3, 4, 5}), err));
    WavSpec w3; w3.ch = 3;
    CHECK(!openDecoder(share(makeWav(w3, Bytes(60, 0))), err));
}

static void testLoopPoints() {
    auto s = sine(4000, 22050, 200, 0.3f);
    // cue chunk: first cue point's sample offset = loop start
    Bytes cue; put32(cue, 1); put32(cue, 1); put32(cue, 0); putTag(cue, "data"); put32(cue, 0); put32(cue, 0); put32(cue, 1234);
    StreamInfo in;
    decodeAllF(wav16(s, 1, 22050, {{"cue ", cue}}), in);
    CHECK(in.loopStart == 1234 && in.loopEnd == 4000);
    // smpl chunk (after data): explicit loop start/end (end inclusive)
    Bytes smpl;
    for (int i = 0; i < 7; i++) put32(smpl, 0);
    put32(smpl, 1); put32(smpl, 0);                       // loop count, sampler data
    put32(smpl, 0); put32(smpl, 0); put32(smpl, 500); put32(smpl, 2999); put32(smpl, 0); put32(smpl, 0);
    decodeAllF(wav16(s, 1, 22050, {{"data_after", smpl}}), in);
    CHECK(in.loopStart == 500 && in.loopEnd == 3000);
}

static void testMsAdpcm() {
    for (int ch = 1; ch <= 2; ch++) {
        int frames = 3333;
        std::vector<int16_t> src;
        auto a = sine(frames, 22050, 330, 0.6f), b = sine(frames, 22050, 523, 0.4f, 1.f);
        for (int i = 0; i < frames; i++) { src.push_back(a[i]); if (ch == 2) src.push_back(b[i]); }
        int align = 256 * ch, spb = 0;
        std::vector<int16_t> recon;
        Bytes data = msAdpcmEncode(src, ch, align, recon, spb);
        WavSpec w; w.fmt = 2; w.ch = ch; w.rate = 22050; w.bits = 4; w.blockAlign = align; w.haveExtra = true;
        put16(w.fmtExtra, spb); put16(w.fmtExtra, 7);
        for (auto& c : kCoef) { put16(w.fmtExtra, c[0]); put16(w.fmtExtra, c[1]); }
        Bytes fact; put32(fact, (uint32_t)frames);
        StreamInfo in;
        auto f = decodeAllF(makeWav(w, data, {{"fact", fact}}), in);
        CHECK(in.codec == Codec::MsAdpcm && in.channels == ch && in.frames == frames);
        CHECK(f.size() == (size_t)frames * ch);
        int exact = 0; double se = 0;
        for (size_t i = 0; i < f.size() && i < recon.size(); i++) {
            if ((int)std::lround(f[i] * 32768.f) == recon[i]) exact++;
            double d = f[i] - src[i] / 32768.0; se += d * d;
        }
        float approx = (float)std::sqrt(se / std::max<size_t>(1, f.size()));   // RMS error vs the original
        CHECKF(exact == (int)recon.size(), "ch=%d exact %d/%zu", ch, exact, recon.size());
        CHECKF(approx < 0.05f, "ch=%d rms err %f", ch, approx);
        // no coefficient table in fmt: the standard 7 are assumed
        WavSpec w2 = w; w2.fmtExtra.clear(); put16(w2.fmtExtra, spb);
        auto f2 = decodeAllF(makeWav(w2, data, {{"fact", fact}}), in);
        CHECK(f2.size() == f.size() && std::equal(f.begin(), f.end(), f2.begin()));
    }
}

static void testImaAdpcm() {
    auto src = sine(2000, 16000, 250, 0.5f);
    int spb = 0; std::vector<int16_t> recon;
    Bytes data = imaEncodeMono(src, 256, recon, spb);
    WavSpec w; w.fmt = 0x11; w.ch = 1; w.rate = 16000; w.bits = 4; w.blockAlign = 256; w.haveExtra = true; put16(w.fmtExtra, spb);
    Bytes fact; put32(fact, 2000);
    StreamInfo in;
    auto f = decodeAllF(makeWav(w, data, {{"fact", fact}}), in);
    CHECK(in.codec == Codec::ImaAdpcm && in.frames == 2000 && f.size() == 2000);
    int exact = 0;
    for (size_t i = 0; i < f.size() && i < recon.size(); i++) if ((int)std::lround(f[i] * 32768.f) == recon[i]) exact++;
    CHECKF(exact == (int)recon.size(), "ima exact %d/%zu", exact, recon.size());
}

static void testMp3() {
    StreamInfo in;
    auto f = decodeAllF(Bytes(kTestMp3, kTestMp3 + sizeof kTestMp3), in);
    CHECK(in.codec == Codec::Mp3 && in.channels == 1 && in.rate == 22050);
    CHECKF(f.size() >= 5000 && f.size() <= 8000, "mp3 frames %zu", f.size());
    // ~1 kHz: count zero crossings in the steady middle part
    int zc = 0; size_t a = 1500, b = std::min<size_t>(f.size(), 4500);
    float peak = 0;
    for (size_t i = a + 1; i < b; i++) { if ((f[i - 1] < 0) != (f[i] < 0)) zc++; peak = std::max(peak, std::fabs(f[i])); }
    float hz = zc / 2.f / ((b - a) / 22050.f);
    CHECKF(hz > 900 && hz < 1100, "mp3 hz %f", hz);
    CHECKF(peak > 0.08f, "mp3 peak %f", peak);   // source sine amplitude 1/8
    std::string err;
    auto d = openDecoder(share(Bytes(kTestMp3, kTestMp3 + sizeof kTestMp3)), err);
    CHECK(d && d->frameCount() == (int64_t)f.size());
}

// ------------------------------------------------------------------ mixer tests (offline)
static std::shared_ptr<const Clip> dcClip(int frames, int rate, int16_t value, int ch = 1, bool stream = false,
                                          const std::vector<std::pair<std::string, Bytes>>& extra = {}) {
    std::vector<int16_t> s((size_t)frames * ch, value);
    std::string err;
    auto c = loadClip("test", share(wav16(s, ch, rate, extra)), stream, err);
    if (!c) std::fprintf(stderr, "loadClip: %s\n", err.c_str());
    return c;
}
struct Lv { float l = 0, r = 0; };
static Lv level(Mixer& m, int frames, std::vector<float>* keep = nullptr) {
    std::vector<float> buf((size_t)frames * 2);
    m.render(buf.data(), frames);
    Lv v; for (int i = frames / 2; i < frames; i++) { v.l = std::max(v.l, std::fabs(buf[i * 2])); v.r = std::max(v.r, std::fabs(buf[i * 2 + 1])); }
    if (keep) *keep = buf;
    return v;
}

static void testMixer() {
    auto dc = dcClip(48000, 48000, 16384);   // 1 s of 0.5
    {   // 2D levels, voice volume, channel + master volume
        Mixer m(48000);
        VoiceParams p; p.clip = dc;
        uint32_t h = m.play(p);
        CHECK(h != 0 && m.playing(h));
        Lv v = level(m, 512);
        CHECKF(std::fabs(v.l - 0.5f) < 0.01f && std::fabs(v.r - 0.5f) < 0.01f, "l=%f r=%f", v.l, v.r);
        m.setVolume(h, 0.5f); v = level(m, 512);
        CHECKF(std::fabs(v.l - 0.25f) < 0.01f, "l=%f", v.l);
        m.setChannelVolume(0, 0.5f); v = level(m, 512);
        CHECKF(std::fabs(v.l - 0.125f) < 0.01f, "l=%f", v.l);
        m.setMasterVolume(0.f); v = level(m, 512);
        CHECK(v.l < 1e-6f);
        m.setMasterVolume(1.f); m.setChannelVolume(0, 1.f);
        m.stop(h, 0.005f); level(m, 1024);
        CHECK(!m.playing(h) && m.voiceCount() == 0);
    }
    {   // 3D: pan from the listener frame (Source: +x forward, +y left, +z up), falloff with distance
        Mixer m(48000);
        m.setListener({0, 0, 0}, {1, 0, 0}, {0, 0, 1});
        VoiceParams p; p.clip = dc; p.positional = true; p.soundlevel = 75;
        p.pos = {0, -300, 0};   // to the right
        uint32_t h = m.play(p);
        Lv v = level(m, 512);
        CHECKF(v.r > v.l * 2 && v.r > 0.05f, "right l=%f r=%f", v.l, v.r);
        m.setPosition(h, {0, 300, 0});   // left
        v = level(m, 512);
        CHECKF(v.l > v.r * 2, "left l=%f r=%f", v.l, v.r);
        m.setPosition(h, {300, 0, 0});   // ahead: centred
        v = level(m, 512);
        CHECKF(std::fabs(v.l - v.r) < 0.01f, "front l=%f r=%f", v.l, v.r);
        float near = v.l;
        m.setPosition(h, {1500, 0, 0}); v = level(m, 512);
        CHECKF(v.l < near * 0.8f && v.l > 0, "far %f near %f", v.l, near);
        m.setPosition(h, {soundlevelMaxDistance(75) + 10, 0, 0}); v = level(m, 512);
        CHECK(v.l < 1e-6f);
        // turning the listener flips the side
        m.setPosition(h, {0, -300, 0});
        m.setListener({0, 0, 0}, {-1, 0, 0}, {0, 0, 1});
        v = level(m, 512);
        CHECKF(v.l > v.r * 2, "turned l=%f r=%f", v.l, v.r);
        // soundlevel 0 = everywhere at full volume
        VoiceParams q = p; q.soundlevel = 0; q.pos = {100000, 0, 0};
        m.stopAll(0); m.play(q); v = level(m, 512);
        CHECKF(std::fabs(v.l - 0.5f) < 0.01f, "sndlvl 0: %f", v.l);
    }
    {   // soundlevel helpers
        CHECK(distanceGain(75, 10) == 1.f);
        CHECK(distanceGain(75, 500) > distanceGain(75, 1000) && distanceGain(75, 1000) > distanceGain(60, 1000));
        CHECK(std::fabs(soundlevelMaxDistance(soundlevelForRadius(1250)) - 1250) < 1.f);
        CHECK(std::fabs(soundlevelFromAttenuation(0.8f) - 75.f) < 0.01f);
        CHECK(distanceGain(0, 1e6f) == 1.f);
    }
    {   // resampling + pitch: a 22050 Hz clip of 2205 frames lasts 0.1 s at 48 kHz (4800 frames), half that at pitch 2
        auto c = dcClip(2205, 22050, 8000);
        for (float pitch : {1.f, 2.f}) {
            Mixer m(48000);
            VoiceParams p; p.clip = c; p.pitch = pitch;
            m.play(p);
            int expect = (int)(4800 / pitch), done = 0;
            std::vector<float> buf(2 * 64);
            int lastNonZero = 0;
            for (int t = 0; t < 200 && m.voiceCount(); t++) {
                m.render(buf.data(), 64);
                for (int i = 0; i < 64; i++) if (buf[i * 2] != 0) lastNonZero = done + i;
                done += 64;
            }
            CHECKF(std::abs(lastNonZero - expect) < 70, "pitch %.0f: ended at %d, expected %d", pitch, lastNonZero, expect);
        }
    }
    {   // loops: smpl loop keeps playing past the clip length; p.loop loops a plain clip; non-looping clips end
        Bytes smpl;
        for (int i = 0; i < 7; i++) put32(smpl, 0);
        put32(smpl, 1); put32(smpl, 0); put32(smpl, 0); put32(smpl, 0); put32(smpl, 100); put32(smpl, 899); put32(smpl, 0); put32(smpl, 0);
        auto lc = dcClip(1000, 48000, 16384, 1, false, {{"data_after", smpl}});
        CHECK(lc && lc->loopStart == 100 && lc->loopEnd == 900);
        auto plain = dcClip(1000, 48000, 16384);
        Mixer m(48000);
        VoiceParams a; a.clip = lc; uint32_t ha = m.play(a);
        VoiceParams b; b.clip = plain; b.loop = true; uint32_t hb = m.play(b);
        VoiceParams c; c.clip = plain; uint32_t hc = m.play(c);
        Lv v = level(m, 4800);
        CHECK(m.playing(ha) && m.playing(hb) && !m.playing(hc));
        CHECKF(std::fabs(v.l - 1.0f) < 0.02f, "two loops summed: %f", v.l);
        // streamed clip with a loop point behaves the same
        auto ls = dcClip(1000, 48000, 16384, 1, true, {{"data_after", smpl}});
        CHECK(ls && ls->streamed);
        Mixer m2(48000);
        VoiceParams d; d.clip = ls; uint32_t hd = m2.play(d);
        v = level(m2, 4800);
        CHECK(m2.playing(hd) && std::fabs(v.l - 0.5f) < 0.01f);
    }
    {   // streaming == decoded: same samples through the mixer
        auto s = sine(30000, 44100, 523, 0.5f);
        std::string err;
        auto file = share(wav16(s, 1, 44100));
        auto c1 = loadClip("a", file, false, err), c2 = loadClip("b", file, true, err);
        CHECK(c1 && c2 && !c1->streamed && c2->streamed && c1->frames == c2->frames);
        Mixer m1(48000), m2(48000);
        VoiceParams p; p.clip = c1; m1.play(p); p.clip = c2; m2.play(p);
        float maxd = 0;
        for (int k = 0; k < 20; k++) {
            std::vector<float> b1(2 * 1500), b2(2 * 1500);
            m1.render(b1.data(), 1500); m2.render(b2.data(), 1500);
            for (size_t i = 0; i < b1.size(); i++) maxd = std::max(maxd, std::fabs(b1[i] - b2[i]));
        }
        CHECKF(maxd < 1e-4f, "stream vs decoded diff %f", maxd);
    }
    {   // pause: silent and frozen; UI channel keeps playing
        Mixer m(48000);
        VoiceParams p; p.clip = dc; uint32_t h = m.play(p);
        VoiceParams u; u.clip = dc; u.channel = kChannelUI; u.volume = 0.2f; m.play(u);
        level(m, 256);
        double before = 0; for (auto& v : m.voices()) if (v.handle == h) before = v.position;
        m.setPaused(true);
        Lv v = level(m, 2048);
        double after = 0; for (auto& vs : m.voices()) if (vs.handle == h) after = vs.position;
        CHECK(after == before);
        CHECKF(std::fabs(v.l - 0.1f) < 0.01f, "paused (UI only) %f", v.l);
        m.setPaused(false);
        v = level(m, 512);
        CHECKF(std::fabs(v.l - 0.6f) < 0.01f, "resumed %f", v.l);
    }
    {   // fade in / fadeTo + stop at end, stereo files, voice limit
        Mixer m(48000);
        VoiceParams p; p.clip = dc; p.fadeIn = 0.1f;
        uint32_t h = m.play(p);
        std::vector<float> buf;
        level(m, 4800, &buf);   // 0.1 s
        CHECK(std::fabs(buf[2]) < 0.05f && std::fabs(buf[4790 * 2]) > 0.45f);
        m.fadeTo(h, 0.f, 0.05f, true);
        level(m, 4800);
        CHECK(!m.playing(h));
        auto st = dcClip(4800, 48000, 16384, 2);
        VoiceParams s; s.clip = st; m.play(s);
        Lv v = level(m, 512);
        CHECKF(std::fabs(v.l - 0.5f) < 0.01f && std::fabs(v.r - 0.5f) < 0.01f, "stereo %f %f", v.l, v.r);
        m.stopAll(0);
        m.maxVoices = 8;
        for (int i = 0; i < 20; i++) m.play(p);
        CHECK(m.voiceCount() == 8);
    }
}

// ------------------------------------------------------------------ soundscripts / soundscapes / Audio (temp game dir)
static void writeFile(const fs::path& p, const std::string& s) { fs::create_directories(p.parent_path()); std::ofstream(p, std::ios::binary) << s; }
static void writeFile(const fs::path& p, const Bytes& b) { fs::create_directories(p.parent_path()); std::ofstream(p, std::ios::binary).write((const char*)b.data(), b.size()); }

static void testScripts(const fs::path& dir) {
    // sound chars + tokens
    SoundFlags f;
    CHECK(stripSoundChars(")*#test/a.wav", &f) == "test/a.wav" && f.spatialStereo && f.stream && f.dryMix && !f.omni);
    CHECK(stripSoundChars("^@Foo.Bar") == "Foo.Bar");
    CHECK(parseSoundlevelToken("SNDLVL_70dB") == 70 && parseSoundlevelToken("SNDLVL_NONE") == 0 && parseSoundlevelToken("sndlvl_norm") == 75);
    CHECK(parseVolumeToken("VOL_NORM") == 1 && parsePitchToken("PITCH_NORM") == 100 && parsePitchToken("110") == 110);
    float lo, hi;
    CHECK(parseRange("0.7, 0.3", lo, hi, parseVolumeToken) && lo == 0.3f && hi == 0.7f);

    writeFile(dir / "scripts/game_sounds_manifest.txt",
              "\"game_sounds_manifest\"\n{\n  \"precache_file\" \"scripts/game_sounds_rftest.txt\"\n"
              "  \"preload_file\" \"scripts/game_sounds_rfextra.txt\"\n  \"precache_file\" \"scripts/game_sounds_missing.txt\"\n}\n");
    writeFile(dir / "scripts/game_sounds_rftest.txt",
              "// synthetic test soundscript\n"
              "\"RfTest.Tone\"\n{\n  \"channel\" \"CHAN_ITEM\"\n  \"volume\" \"VOL_NORM\"\n  \"pitch\" \"PITCH_NORM\"\n"
              "  \"soundlevel\" \"SNDLVL_70dB\"\n  \"wave\" \"test/tone.wav\"\n}\n"
              "\"RfTest.Range\"\n{\n  \"channel\" \"CHAN_VOICE\"\n  \"volume\" \"0.4,0.6\"\n  \"pitch\" \"90,110\"\n"
              "  \"soundlevel\" \"SNDLVL_NORM\"\n  \"rndwave\"\n  {\n    \"wave\" \"*test/tone.wav\"\n    \"wave\" \")test/tone_st.wav\"\n  }\n}\n"
              "\"RfTest.Music\"\n{\n  \"channel\" \"CHAN_STATIC\"\n  \"volume\" \"1\"\n  \"soundlevel\" \"SNDLVL_NONE\"\n  \"wave\" \"#music/rf_theme.mp3\"\n}\n"
              "\"RfTest.Missing\"\n{\n  \"wave\" \"test/does_not_exist.wav\"\n}\n"
              "\"RfTest.Console\" [$X360]\n{\n  \"wave\" \"test/tone.wav\"\n}\n");
    writeFile(dir / "scripts/game_sounds_rfextra.txt",
              "\"rftest.tone\" { \"volume\" \"0.5\" \"attenuation\" \"0.8\" \"wave\" \"test/tone.wav\" }\n"
              "\"RfTest.V2\" { \"soundentry_version\" \"2\" \"operator_stacks\" { \"start_stack\" { \"import_stack\" \"x\" } } \"wave\" \"test/tone.wav\" }\n");
    writeFile(dir / "maps/rf_level_level_sounds.txt", "\"RfTest.Tone\" { \"volume\" \"0.25\" \"wave\" \"test/tone.wav\" }\n\"RfTest.LevelOnly\" { \"wave\" \"test/tone.wav\" }\n");
    writeFile(dir / "scripts/soundscapes_manifest.txt", "\"soundscapes_manifest\"\n{\n  \"file\" \"scripts/soundscapes_rftest.txt\"\n}\n");
    writeFile(dir / "scripts/soundscapes_rftest.txt",
              "\"rftest.room\"\n{\n  \"dsp\" \"1\"\n"
              "  \"playlooping\" { \"volume\" \"0.5\" \"pitch\" \"100\" \"wave\" \"test/loop.wav\" }\n"
              "  \"playrandom\" { \"time\" \"0.1,0.2\" \"volume\" \"0.3,0.5\" \"pitch\" \"95,105\" \"rndwave\" { \"wave\" \"test/tone.wav\" \"wave\" \"test/tone_st.wav\" } }\n"
              "  \"playsoundscape\" { \"name\" \"rftest.sub\" \"volume\" \"0.5\" }\n"
              "  \"playsoundscape\" { \"name\" \"rftest.nonexistent\" }\n}\n"
              "\"rftest.sub\"\n{\n  \"playlooping\" { \"volume\" \"1\" \"soundlevel\" \"SNDLVL_60dB\" \"position\" \"0\" \"wave\" \"test/loop.wav\" }\n}\n");
    auto tone = sine(11025, 22050, 440, 0.5f);   // 0.5 s
    writeFile(dir / "sound/test/tone.wav", wav16(tone, 1, 22050));
    std::vector<int16_t> st; for (int16_t x : sine(4410, 44100, 660, 0.4f)) { st.push_back(x); st.push_back((int16_t)-x); }
    writeFile(dir / "sound/test/tone_st.wav", wav16(st, 2, 44100));
    Bytes cue; put32(cue, 1); put32(cue, 1); put32(cue, 0); putTag(cue, "data"); put32(cue, 0); put32(cue, 0); put32(cue, 0);
    writeFile(dir / "sound/test/loop.wav", wav16(std::vector<int16_t>(4410, 8000), 1, 44100, {{"cue ", cue}}));
    writeFile(dir / "sound/music/rf_theme.mp3", Bytes(kTestMp3, kTestMp3 + sizeof kTestMp3));

    Vfs vfs;
    vfs.add(mountDirectory(dir.string()), "test");

    SoundScriptDb db;
    CHECK(db.loadManifest(vfs) == 2);   // the missing third file is logged, not loaded
    const SoundScript* t = db.find("RFTEST.TONE");
    CHECK(t && t->volMin == 0.5f && t->hasSoundlevel && std::fabs(t->lvlMin - 75) < 0.01f);   // replaced by rfextra
    const SoundScript* r = db.find("rftest.range");
    CHECK(r && r->volMin == 0.4f && r->volMax == 0.6f && r->pitchMin == 90 && r->pitchMax == 110 && r->channelIndex == 1 && r->waves.size() == 2);
    const SoundScript* mu = db.find("RfTest.Music");
    CHECK(mu && mu->channelIndex == 2 && mu->lvlMin == 0 && mu->channel == "CHAN_STATIC");
    CHECK(db.find("RfTest.Console") == nullptr);
    const SoundScript* v2 = db.find("RfTest.V2");
    CHECK(v2 && v2->version == 2 && v2->waves.size() == 1);
    CHECK(db.loadFile(vfs, "maps/rf_level_level_sounds.txt", 1) == 2);
    CHECK(db.find("rftest.tone")->volMin == 0.25f && db.find("RfTest.LevelOnly"));
    db.removeTag(1);
    CHECK(db.find("rftest.tone")->volMin == 0.5f && !db.find("RfTest.LevelOnly"));

    SoundscapeDb sdb;
    CHECK(sdb.loadManifest(vfs) == 1 && sdb.size() == 2);
    const Soundscape* room = sdb.find("RFTEST.ROOM");
    CHECK(room && room->dsp == 1 && room->loops.size() == 1 && room->randoms.size() == 1 && room->subs.size() == 2);
    if (room) {
        CHECK(room->loops[0].volume == 0.5f && room->randoms[0].waves.size() == 2 && room->randoms[0].tMin == 0.1f);
        CHECK(room->subs[0].name == "rftest.sub" && room->subs[0].volume == 0.5f);
    }
    const Soundscape* sub = sdb.find("rftest.sub");
    CHECK(sub && sub->loops.size() == 1 && sub->loops[0].position == 0 && sub->loops[0].soundlevel == 60);

    // ---- Audio facade (offline: nothing advances until renderOffline)
    std::unique_ptr<Audio> a(Audio::createOffline(vfs, 48000));
    CHECK(!a->hasDevice() && a->sampleRate() == 48000);
    CHECK(a->hasSound("RfTest.Tone") && a->hasSound("test/tone.wav") && a->hasSound("sound/test/tone.wav") && !a->hasSound("Nope.Nothing"));
    CHECK(std::fabs(a->duration("RfTest.Tone") - 0.5f) < 0.01f);
    CHECK(std::fabs(a->duration("music/rf_theme.mp3") - 0.25f) < 0.1f);
    std::vector<std::string> started;
    a->onSoundStarted = [&](const std::string& n, float) { started.push_back(n); };
    std::vector<float> buf(2 * 48000);
    SoundHandle h = a->play("RfTest.Tone");
    CHECK(h != 0 && a->playing(h));
    a->renderOffline(buf.data(), 4800);
    float pk = 0; for (float x : buf) pk = std::max(pk, std::fabs(x));
    CHECKF(std::fabs(pk - 0.25f) < 0.02f, "script volume 0.5 * tone 0.5: %f", pk);
    CHECK(started.size() == 1 && started[0] == "rftest.tone");
    CHECK(a->play("RfTest.Missing") == 0 && a->play("RfTest.Missing") == 0);
    CHECK(a->play("Totally.Unknown") == 0);
    CHECK(a->play("*test/tone.wav") != 0);   // raw file with sound chars
    a->stopAll();
    a->renderOffline(buf.data(), 4800);
    CHECK(a->activeVoices() == 0);
    // music channel volume
    SoundHandle hm = a->play("RfTest.Music");
    CHECK(hm != 0);
    a->setChannelVolume(SoundChannel::Music, 0.f);
    a->renderOffline(buf.data(), 4800);
    pk = 0; for (float x : buf) pk = std::max(pk, std::fabs(x));
    CHECK(pk < 1e-6f);
    a->setChannelVolume(SoundChannel::Music, 1.f);
    a->stopAll(); a->renderOffline(buf.data(), 4800);
    // positional through the facade
    a->setListener({0, 0, 0}, {1, 0, 0}, {0, 0, 1});
    SoundParams pp; pp.positional = true; pp.pos = {0, -200, 0};
    a->play("RfTest.Tone", pp);
    a->renderOffline(buf.data(), 4800);
    float L = 0, R = 0; for (int i = 2400; i < 4800; i++) { L = std::max(L, std::fabs(buf[i * 2])); R = std::max(R, std::fabs(buf[i * 2 + 1])); }
    CHECKF(R > L * 2, "facade pan L=%f R=%f", L, R);
    a->stopAll(); a->renderOffline(buf.data(), 4800);
    // soundscape: loops (incl. nested playsoundscape at position 0) + random sounds
    Vec3 p0{100, 0, 0};
    a->setSoundscapePosition(0, &p0);
    a->setSoundscape("rftest.room");
    CHECK(a->soundscape() == "rftest.room");
    a->renderOffline(buf.data(), 4800);
    CHECK(a->activeVoices() == 2);
    a->update(0.5f);   // random timer (0.1..0.2 s) fires
    a->renderOffline(buf.data(), 480);
    CHECKF(a->activeVoices() >= 3, "voices %d", a->activeVoices());
    a->setPaused(true);
    a->update(5.f);   // no randoms while paused
    a->renderOffline(buf.data(), 4800);
    pk = 0; for (float x : buf) pk = std::max(pk, std::fabs(x));
    CHECK(pk < 1e-6f);
    a->setPaused(false);
    a->setSoundscape("");
    a->renderOffline(buf.data(), 48000);   // 1.5 s fade-out of the old layers
    a->renderOffline(buf.data(), 48000);
    CHECKF(a->activeVoices() == 0, "voices after soundscape off %d", a->activeVoices());
    // per-map level sounds
    a->onMapLoaded("rf_level");
    CHECK(a->hasSound("RfTest.LevelOnly"));
    a->onMapLoaded("other_map");
    CHECK(!a->hasSound("RfTest.LevelOnly"));

    // default sound table resolves against the user's scripts (here: none of the real names exist)
    CHECK(resolveDefaultSound(*a, DefaultSound::FloorButtonDown).empty());
    CHECK(playDefaultSound(*a, DefaultSound::FloorButtonDown) == 0);
    writeFile(dir / "default_sounds.txt", "# test\nfloor_button_down RfTest.Nope, RfTest.Tone\nnot_an_event X\n");
    CHECK(loadDefaultSoundOverrides((dir / "default_sounds.txt").string()) == 1);
    CHECK(resolveDefaultSound(*a, DefaultSound::FloorButtonDown) == "RfTest.Tone");
    CHECK(defaultSoundCandidates(DefaultSound::PortalOpenBlue).size() >= 1);
}

int main() {
    testPcm();
    testLoopPoints();
    testMsAdpcm();
    testImaAdpcm();
    testMp3();
    testMixer();
    fs::path dir = fs::temp_directory_path() / ("refract_test_audio_" + std::to_string((long long)std::time(nullptr)));
    fs::remove_all(dir);
    testScripts(dir);
    fs::remove_all(dir);
    // headless device path: must not crash with the dummy driver or without any device
    {
        Vfs vfs;
        std::unique_ptr<Audio> a(Audio::create(vfs));
        CHECK(a->play("nothing/here.wav") == 0);
        a->setPaused(true); a->update(0.1f); a->setPaused(false); a->update(0.1f); a->stopAll();
    }
    std::printf("audio tests: %d checks, %d failures\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
