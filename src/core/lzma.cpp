// Clean-room LZMA1 decoder written from the published algorithm description. MIT licensed.
#include "core/lzma.h"

#include <array>
#include <cstring>

namespace rf {
namespace {

using Prob = uint16_t;
constexpr int kBits = 11;
constexpr Prob kProbInit = 1 << (kBits - 1);
constexpr int kMoveBits = 5;
constexpr uint32_t kTop = 1u << 24;

struct RangeDec {
    const uint8_t* p; const uint8_t* end;
    uint32_t range = 0xFFFFFFFFu, code = 0;
    bool err = false;

    bool init(const uint8_t* s, size_t n) {
        p = s; end = s + n;
        if (n < 5 || s[0] != 0) return false;
        code = ((uint32_t)s[1] << 24) | ((uint32_t)s[2] << 16) | ((uint32_t)s[3] << 8) | s[4];
        p += 5;
        return code != range;   // code must be < range
    }
    inline void norm() {
        if (range < kTop) {
            range <<= 8;
            uint32_t b = 0;
            if (p < end) b = *p++; else err = true;
            code = (code << 8) | b;
        }
    }
    inline uint32_t bit(Prob& pr) {
        norm();
        uint32_t bound = (range >> kBits) * pr;
        if (code < bound) { range = bound; pr = (Prob)(pr + (((1u << kBits) - pr) >> kMoveBits)); return 0; }
        range -= bound; code -= bound; pr = (Prob)(pr - (pr >> kMoveBits)); return 1;
    }
    inline uint32_t direct(int n) {
        uint32_t r = 0;
        while (n--) {
            norm();
            range >>= 1;
            uint32_t t = (code >= range) ? 1u : 0u;
            if (t) code -= range;
            r = (r << 1) | t;
        }
        return r;
    }
    inline uint32_t tree(Prob* probs, int nbits) {
        uint32_t m = 1;
        for (int i = 0; i < nbits; i++) m = (m << 1) | bit(probs[m]);
        return m - (1u << nbits);
    }
    inline uint32_t revTree(Prob* probs, int nbits) {
        uint32_t m = 1, r = 0;
        for (int i = 0; i < nbits; i++) { uint32_t b = bit(probs[m]); m = (m << 1) | b; r |= b << i; }
        return r;
    }
};

struct LenCoder {
    Prob choice, choice2;
    Prob low[16][8], mid[16][8], high[256];
    void reset() {
        choice = choice2 = kProbInit;
        for (auto& a : low) for (auto& x : a) x = kProbInit;
        for (auto& a : mid) for (auto& x : a) x = kProbInit;
        for (auto& x : high) x = kProbInit;
    }
    uint32_t decode(RangeDec& rc, uint32_t posState) {
        if (!rc.bit(choice)) return rc.tree(low[posState], 3);
        if (!rc.bit(choice2)) return 8 + rc.tree(mid[posState], 3);
        return 16 + rc.tree(high, 8);
    }
};

} // namespace

bool lzmaDecode(const uint8_t* props5, const uint8_t* src, size_t srcLen, uint8_t* dst, size_t dstLen) {
    if (!props5) return false;
    uint32_t pv = props5[0];
    if (pv >= 9 * 5 * 5) return false;
    const int lc = (int)(pv % 9); pv /= 9;
    const int lp = (int)(pv % 5);
    const int pb = (int)(pv / 5);
    if (dstLen == 0) return true;
    if (!src || !dst) return false;

    RangeDec rc;
    if (!rc.init(src, srcLen)) return false;

    std::vector<Prob> lit((size_t)0x300 << (lc + lp), kProbInit);
    Prob isMatch[12][16], isRep[12], isRepG0[12], isRepG1[12], isRepG2[12], isRep0Long[12][16];
    Prob slotP[4][64], spec[14][32], align[16];
    for (auto& a : isMatch) for (auto& x : a) x = kProbInit;
    for (auto& a : isRep0Long) for (auto& x : a) x = kProbInit;
    for (int i = 0; i < 12; i++) isRep[i] = isRepG0[i] = isRepG1[i] = isRepG2[i] = kProbInit;
    for (auto& a : slotP) for (auto& x : a) x = kProbInit;
    for (auto& a : spec) for (auto& x : a) x = kProbInit;
    for (auto& x : align) x = kProbInit;
    LenCoder lenC, repLenC; lenC.reset(); repLenC.reset();

    uint32_t state = 0, rep0 = 0, rep1 = 0, rep2 = 0, rep3 = 0;
    size_t pos = 0;
    const uint32_t pbMask = (1u << pb) - 1, lpMask = (1u << lp) - 1;

    while (pos < dstLen) {
        if (rc.err) return false;
        uint32_t posState = (uint32_t)pos & pbMask;
        if (!rc.bit(isMatch[state][posState])) {
            // literal
            uint32_t prev = pos ? dst[pos - 1] : 0;
            Prob* pr = &lit[(size_t)0x300 * ((((uint32_t)pos & lpMask) << lc) + (prev >> (8 - lc)))];
            uint32_t sym = 1;
            if (state >= 7) {
                uint32_t mb = (pos > rep0) ? dst[pos - rep0 - 1] : 0;
                while (sym < 0x100) {
                    uint32_t mbit = (mb >> 7) & 1; mb <<= 1;
                    uint32_t b = rc.bit(pr[((1 + mbit) << 8) + sym]);
                    sym = (sym << 1) | b;
                    if (mbit != b) break;
                }
            }
            while (sym < 0x100) sym = (sym << 1) | rc.bit(pr[sym]);
            dst[pos++] = (uint8_t)sym;
            state = state < 4 ? 0 : (state < 10 ? state - 3 : state - 6);
            continue;
        }
        uint32_t len;
        if (!rc.bit(isRep[state])) {
            rep3 = rep2; rep2 = rep1; rep1 = rep0;
            len = lenC.decode(rc, posState);
            state = state < 7 ? 7 : 10;
            uint32_t lenState = len < 4 ? len : 3;
            uint32_t slot = rc.tree(slotP[lenState], 6);
            if (slot < 4) rep0 = slot;
            else {
                int nd = (int)(slot >> 1) - 1;
                uint32_t d = (2 | (slot & 1)) << nd;
                if (slot < 14) d += rc.revTree(spec[slot - 4], nd);
                else {
                    d += rc.direct(nd - 4) << 4;
                    d += rc.revTree(align, 4);
                }
                rep0 = d;
                if (rep0 == 0xFFFFFFFFu) return false;   // end marker before the expected size
            }
        } else {
            if (pos == 0) return false;
            if (!rc.bit(isRepG0[state])) {
                if (!rc.bit(isRep0Long[state][posState])) {   // short rep: single byte
                    state = state < 7 ? 9 : 11;
                    if (pos <= rep0) return false;
                    dst[pos] = dst[pos - rep0 - 1]; pos++;
                    continue;
                }
            } else {
                uint32_t d;
                if (!rc.bit(isRepG1[state])) d = rep1;
                else {
                    if (!rc.bit(isRepG2[state])) d = rep2;
                    else { d = rep3; rep3 = rep2; }
                    rep2 = rep1;
                }
                rep1 = rep0; rep0 = d;
            }
            len = repLenC.decode(rc, posState);
            state = state < 7 ? 8 : 11;
        }
        len += 2;
        if (rc.err) return false;
        if ((size_t)rep0 >= pos) return false;           // distance beyond data produced so far
        if (len > dstLen - pos) return false;            // match overruns declared size
        const uint8_t* s = dst + pos - rep0 - 1;
        uint8_t* o = dst + pos;
        for (uint32_t i = 0; i < len; i++) o[i] = s[i];  // forward copy (overlap is intentional)
        pos += len;
    }
    return !rc.err;
}

bool decompressValveLzma(const uint8_t* data, size_t len, std::vector<uint8_t>& out) {
    out.clear();
    if (!data || len < 17 || std::memcmp(data, "LZMA", 4) != 0) return false;
    auto u32 = [&](size_t o) { return (uint32_t)data[o] | ((uint32_t)data[o + 1] << 8) | ((uint32_t)data[o + 2] << 16) | ((uint32_t)data[o + 3] << 24); };
    uint64_t actual = u32(4), csize = u32(8);
    if (csize > len - 17) return false;
    if (actual > (1ull << 30)) return false;
    if (actual > (csize + 1) * 100000ull) return false;   // implausible ratio -> corrupt
    std::vector<uint8_t> tmp((size_t)actual);
    if (!lzmaDecode(data + 12, data + 17, (size_t)csize, tmp.data(), tmp.size())) return false;
    out = std::move(tmp);
    return true;
}

} // namespace rf
