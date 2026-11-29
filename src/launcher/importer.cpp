// Refract - MIT licensed. Imports the user's own Portal 2 install (zip or folder).
#include "launcher/importer.h"

#include <SDL3/SDL.h>
#include "miniz.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <functional>
#include <unordered_map>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

namespace rf {

namespace {


// ---------------------------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------------------------

fs::path fromUtf8(const std::string& s) {
    return fs::path(std::u8string(s.begin(), s.end()));
}

std::string toUtf8(const fs::path& p) {
    auto u = p.u8string();
    return std::string(u.begin(), u.end());
}

std::string prefDir() {
    char* p = SDL_GetPrefPath("p1e2r", "Refract");
    std::string s = p ? p : "./";
    if (p) SDL_free(p);
    if (s.empty()) s = "./";
    return s;
}

fs::path gameRootFile() { return fromUtf8(prefDir()) / "gameroot.txt"; }

std::string humanBytes(uint64_t b) {
    char buf[64];
    double v = (double)b;
    const char* u[] = {"B", "KB", "MB", "GB", "TB"};
    int i = 0;
    while (v >= 1024.0 && i < 4) { v /= 1024.0; ++i; }
    std::snprintf(buf, sizeof(buf), "%.1f %s", v, u[i]);
    return buf;
}

FILE* openWrite(const fs::path& p) {
#ifdef _WIN32
    return _wfopen(p.c_str(), L"wb");
#else
    return std::fopen(p.c_str(), "wb");
#endif
}

FILE* openRead(const std::string& utf8) {
#ifdef _WIN32
    return _wfopen(fromUtf8(utf8).c_str(), L"rb");
#else
    return std::fopen(utf8.c_str(), "rb");
#endif
}

// 64-bit file positioning (zips of 4+ GB are the whole point of this file).
int seek64(FILE* f, uint64_t off) {
#ifdef _WIN32
    return _fseeki64(f, (long long)off, SEEK_SET);
#else
    return fseeko(f, (off_t)off, SEEK_SET);
#endif
}
int seekEnd64(FILE* f) {
#ifdef _WIN32
    return _fseeki64(f, 0, SEEK_END);
#else
    return fseeko(f, 0, SEEK_END);
#endif
}
uint64_t tell64(FILE* f) {
#ifdef _WIN32
    return (uint64_t)_ftelli64(f);
#else
    return (uint64_t)ftello(f);
#endif
}

uint16_t rd16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
uint32_t rd32(const uint8_t* p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
uint64_t rd64(const uint8_t* p) { return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32); }

bool endsWith(const std::string& s, const std::string& suf) {
    return s.size() >= suf.size() && s.compare(s.size() - suf.size(), suf.size(), suf) == 0;
}

void writeGameRoot(const std::string& root) {
    std::ofstream f(gameRootFile(), std::ios::binary | std::ios::trunc);
    f << root << "\n";
}

// Test hooks (documented in tools/make_mac_install_zip.py / tests/test_importer.cpp):
//  REFRACT_ZIP_OFFSET_WRAP=<N>  treat central-directory local-header offsets modulo N (K/M/G suffix ok)
//  REFRACT_IMPORT_SLOW_US=<us>  sleep per written chunk (makes cancel tests deterministic)
uint64_t envNumber(const char* name) {
    const char* v = std::getenv(name);
    if (!v || !*v) return 0;
    char* end = nullptr;
    unsigned long long n = std::strtoull(v, &end, 10);
    if (end && *end) {
        switch (std::tolower((unsigned char)*end)) {
            case 'k': n <<= 10; break;
            case 'm': n <<= 20; break;
            case 'g': n <<= 30; break;
            default: break;
        }
    }
    return (uint64_t)n;
}

std::atomic<unsigned> g_slowUs{0};

// ---------------------------------------------------------------------------------------------
// Name handling. All matching is done on a normalized "key" (case-folded, backslashes -> '/',
// Unicode NFD combining marks dropped and Latin-1 accented letters folded to their base letter so
// that NFC and NFD spellings compare equal). The extracted file names keep their original bytes.
// ---------------------------------------------------------------------------------------------

std::string matchKey(const std::string& s) {
    static const char* fold =
        "AAAAAAACEEEEIIIIDNOOOOO*OUUUUYTs"   // U+00C0..U+00DF
        "aaaaaaaceeeeiiiidnooooo/ouuuuyty";  // U+00E0..U+00FF
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x80) { out += (char)std::tolower(c); ++i; continue; }
        size_t n = (c >= 0xC2 && c <= 0xDF) ? 2 : (c >= 0xE0 && c <= 0xEF) ? 3 : 0;
        if (n == 0 || i + n > s.size()) { out += (char)c; ++i; continue; }
        uint32_t cp = n == 2 ? (c & 0x1F) : (c & 0x0F);
        bool ok = true;
        for (size_t k = 1; k < n; ++k) {
            unsigned char cc = (unsigned char)s[i + k];
            if ((cc & 0xC0) != 0x80) { ok = false; break; }
            cp = (cp << 6) | (cc & 0x3F);
        }
        if (!ok) { out += (char)c; ++i; continue; }
        if (cp >= 0x300 && cp <= 0x36F) { i += n; continue; }  // combining mark
        if (cp >= 0xC0 && cp <= 0xFF && fold[cp - 0xC0] != '*' && fold[cp - 0xC0] != '/') {
            out += (char)std::tolower((unsigned char)fold[cp - 0xC0]);
        } else {
            out.append(s, i, n);
        }
        i += n;
    }
    return out;
}

std::vector<std::string> splitPath(const std::string& s) {
    std::vector<std::string> out;
    size_t i = 0;
    while (i <= s.size()) {
        size_t j = s.find('/', i);
        if (j == std::string::npos) j = s.size();
        if (j > i) out.push_back(s.substr(i, j - i));
        i = j + 1;
    }
    return out;
}

std::string normalizeName(std::string n) {
    std::replace(n.begin(), n.end(), '\\', '/');
    return n;
}

bool isUnsafePath(const std::string& norm) {
    if (norm.empty()) return true;
    if (norm[0] == '/') return true;
    if (norm.size() >= 2 && norm[1] == ':' && std::isalpha((unsigned char)norm[0])) return true;
    if (norm.find('\0') != std::string::npos) return true;
    for (auto& c : splitPath(norm)) if (c == "..") return true;
    return false;
}

struct Parts {
    std::vector<std::string> orig, key;
};

Parts makeParts(const std::string& normName) {
    Parts p;
    p.orig = splitPath(normName);
    for (auto& c : p.orig) p.key.push_back(matchKey(c));
    return p;
}

bool isJunkBase(const std::string& k) {
    return k.rfind("._", 0) == 0 || k == ".ds_store" || k == "icon\r" || k == "thumbs.db" ||
           k == "desktop.ini" || k == ".localized";
}

// macOS metadata / Finder junk anywhere in the path.
bool isJunkParts(const Parts& p) {
    for (auto& k : p.key) if (k == "__macosx") return true;
    return !p.key.empty() && isJunkBase(p.key.back());
}

bool isAppBundleDir(const std::string& k) { return endsWith(k, ".app") || endsWith(k, ".framework"); }

bool isExcludedDir(const std::string& k) {
    return k == "bin" || k == "osx32" || k == "osx64" || k == "linux32" || k == "linux64" || isAppBundleDir(k);
}

const char* const kTopDirs[] = {"portal2", "portal2_dlc1", "portal2_dlc2", "portal2_dlc3", "update", "platform"};

bool isTopDir(const std::string& k) {
    for (const char* t : kTopDirs) if (k == t) return true;
    return false;
}

// Decide whether rel (components, relative to the install root) should be extracted.
bool wantRel(const Parts& rel) {
    if (rel.key.size() < 2) return false;  // files directly in the root are never needed
    if (!isTopDir(rel.key[0])) return false;
    for (size_t i = 0; i < rel.key.size(); ++i) {
        // (the last component is a file; only directories are matched against the dir list, but
        //  ".app" style names are rejected for files too)
        if (i + 1 < rel.key.size() ? isExcludedDir(rel.key[i]) : isAppBundleDir(rel.key[i])) return false;
    }
    const std::string& base = rel.key.back();
    for (const char* ext : {".exe", ".dll", ".dylib", ".so"}) if (endsWith(base, ext)) return false;
    if (base.find(".so.") != std::string::npos) return false;
    return true;
}

// Find the install root: the shortest directory prefix followed by portal2/gameinfo.txt or
// portal2/pak01_dir.vpk. rootKeys receives the (folded) prefix components.
bool findRoot(const std::vector<std::string>& names, std::vector<std::string>& rootKeys) {
    bool have = false;
    for (const auto& name : names) {
        std::string norm = normalizeName(name);
        if (norm.empty() || norm.back() == '/' || isUnsafePath(norm)) continue;
        Parts p = makeParts(norm);
        if (isJunkParts(p) || p.key.size() < 2) continue;
        bool app = false;
        for (auto& k : p.key) if (isAppBundleDir(k)) app = true;
        if (app) continue;
        const std::string& b = p.key.back();
        if (p.key[p.key.size() - 2] != "portal2" || (b != "gameinfo.txt" && b != "pak01_dir.vpk")) continue;
        size_t plen = p.key.size() - 2;
        if (!have || plen < rootKeys.size()) {
            rootKeys.assign(p.key.begin(), p.key.begin() + plen);
            have = true;
        }
    }
    return have;
}

// Map an archive entry name to a path relative to the install root ('/' separated, top dir
// canonicalized to lower case). Empty => skip. `unsafe` is set for zip-slip style names.
std::string mapName(const std::string& name, const std::vector<std::string>& rootKeys, bool& unsafe) {
    unsafe = false;
    std::string norm = normalizeName(name);
    if (norm.empty() || norm.back() == '/') return {};
    if (isUnsafePath(norm)) { unsafe = true; return {}; }
    Parts p = makeParts(norm);
    if (isJunkParts(p)) return {};
    if (p.key.size() <= rootKeys.size()) return {};
    for (size_t i = 0; i < rootKeys.size(); ++i) if (p.key[i] != rootKeys[i]) return {};
    Parts rel;
    rel.orig.assign(p.orig.begin() + rootKeys.size(), p.orig.end());
    rel.key.assign(p.key.begin() + rootKeys.size(), p.key.end());
    if (!wantRel(rel)) return {};
    std::string out = rel.key[0];  // canonical top dir name
    for (size_t i = 1; i < rel.orig.size(); ++i) out += "/" + rel.orig[i];
    return out;
}

bool underDir(const fs::path& base, const fs::path& p) {
    fs::path b = base.lexically_normal(), q = p.lexically_normal();
    auto qi = q.begin();
    for (auto bi = b.begin(); bi != b.end(); ++bi) {
        if (bi->empty()) continue;
        if (qi == q.end() || *qi != *bi) return false;
        ++qi;
    }
    return qi != q.end();
}

// ---------------------------------------------------------------------------------------------
// Common import plumbing
// ---------------------------------------------------------------------------------------------

struct Selected {
    mz_uint index;
    std::string rel;       // path relative to install root ('/')
    uint64_t size;
    uint64_t headerOfs;
};

struct WriteCtx {
    FILE* f;
    ImportProgress* prog;
    bool failedWrite = false;
};

void slowdown() {
    unsigned us = g_slowUs.load();
    if (us) std::this_thread::sleep_for(std::chrono::microseconds(us));
}

size_t writeCb(void* opaque, mz_uint64 /*ofs*/, const void* buf, size_t n) {
    auto* c = static_cast<WriteCtx*>(opaque);
    if (c->prog->cancel.load()) return 0;
    slowdown();
    size_t w = std::fwrite(buf, 1, n, c->f);
    if (w != n) { c->failedWrite = true; return 0; }
    c->prog->bytesDone += n;
    return n;
}

void finish(ImportProgress& p, bool failed, const std::string& msg) {
    if (!msg.empty()) p.setMessage(msg);
    p.failed = failed;
    p.running = false;
    p.done = true;
}

void fail(ImportProgress& p, const std::string& msg) { finish(p, true, msg); }

void removeAll(const fs::path& p) {
    std::error_code ec;
    fs::remove_all(p, ec);
}

// One entry of a zip central directory (or discovered while streaming).
struct ZEntry {
    std::string name;
    uint64_t usize = 0, csize = 0, lho = 0;
    uint32_t crc = 0;
    uint16_t method = 0, flags = 0;
    mz_uint index = 0;
    bool isDir = false;
};

// ---------------------------------------------------------------------------------------------
// Central directory reader (tolerant: non-zip64 Finder zips > 4 GB have wrapped offsets/counts)
// ---------------------------------------------------------------------------------------------

bool readAt(FILE* f, uint64_t off, void* dst, size_t n) {
    if (seek64(f, off) != 0) return false;
    return std::fread(dst, 1, n, f) == n;
}

bool readCentralDir(FILE* f, uint64_t fsize, uint64_t wrapN, std::vector<ZEntry>& out) {
    out.clear();
    if (fsize < 22) return false;
    size_t tailLen = (size_t)std::min<uint64_t>(fsize, 22 + 65535 + 64);
    std::vector<uint8_t> tail(tailLen);
    if (!readAt(f, fsize - tailLen, tail.data(), tailLen)) return false;
    size_t e = std::string::npos;
    for (size_t i = tailLen - 22 + 1; i-- > 0;) {
        if (rd32(&tail[i]) == 0x06054b50) {
            if (i + 22 + rd16(&tail[i + 20]) <= tailLen) { e = i; break; }
        }
    }
    if (e == std::string::npos) return false;
    uint64_t eocdPos = fsize - tailLen + e;
    uint64_t cdSize = rd32(&tail[e + 12]), cdOfs = rd32(&tail[e + 16]);
    std::vector<uint64_t> cands;
    uint64_t endOfCd = eocdPos;
    // zip64 locator right before the EOCD
    if (e >= 20 && rd32(&tail[e - 20]) == 0x07064b50) {
        uint64_t z64pos = rd64(&tail[e - 20 + 8]);
        uint8_t z[56];
        if (z64pos + 56 <= fsize && readAt(f, z64pos, z, 56) && rd32(z) == 0x06064b50) {
            cdSize = rd64(z + 40);
            cdOfs = rd64(z + 48);
            endOfCd = z64pos;
        }
    }
    cands.push_back(cdOfs);
    if (cdSize <= endOfCd) cands.push_back(endOfCd - cdSize);  // CD normally sits right before the EOCD
    uint64_t start = UINT64_MAX;
    for (uint64_t c : cands) {
        uint8_t sig[4];
        if (c + 46 <= fsize && readAt(f, c, sig, 4) && rd32(sig) == 0x02014b50) { start = c; break; }
    }
    if (start == UINT64_MAX) return false;
    uint64_t cdLen = endOfCd > start ? endOfCd - start : 0;
    if (cdLen > (1ull << 30)) return false;
    std::vector<uint8_t> cd((size_t)cdLen);
    if (!readAt(f, start, cd.data(), cd.size())) return false;
    size_t p = 0;
    mz_uint idx = 0;
    while (p + 46 <= cd.size() && rd32(&cd[p]) == 0x02014b50) {
        const uint8_t* h = &cd[p];
        ZEntry z;
        z.flags = rd16(h + 8);
        z.method = rd16(h + 10);
        z.crc = rd32(h + 16);
        z.csize = rd32(h + 20);
        z.usize = rd32(h + 24);
        size_t nlen = rd16(h + 28), elen = rd16(h + 30), clen = rd16(h + 32);
        z.lho = rd32(h + 42);
        if (p + 46 + nlen + elen + clen > cd.size()) break;
        z.name.assign((const char*)h + 46, nlen);
        const uint8_t* x = h + 46 + nlen;
        for (size_t xo = 0; xo + 4 <= elen;) {
            uint16_t id = rd16(x + xo), sz = rd16(x + xo + 2);
            if (xo + 4 + sz > elen) break;
            if (id == 1) {
                size_t q = xo + 4;
                if (z.usize == 0xFFFFFFFFu && q + 8 <= xo + 4 + sz) { z.usize = rd64(x + q); q += 8; }
                if (z.csize == 0xFFFFFFFFu && q + 8 <= xo + 4 + sz) { z.csize = rd64(x + q); q += 8; }
                if (z.lho == 0xFFFFFFFFu && q + 8 <= xo + 4 + sz) { z.lho = rd64(x + q); q += 8; }
            }
            xo += 4 + sz;
        }
        if (wrapN) z.lho %= wrapN;
        z.isDir = !z.name.empty() && (z.name.back() == '/' || z.name.back() == '\\');
        z.index = idx++;
        out.push_back(std::move(z));
        p += 46 + nlen + elen + clen;
    }
    return !out.empty();
}

// ---------------------------------------------------------------------------------------------
// Buffered forward-only reader with 64-bit position tracking
// ---------------------------------------------------------------------------------------------

class InStream {
public:
    InStream(FILE* f) : f_(f), buf_(1 << 20) {}
    uint64_t tell() const { return base_ + pos_; }
    size_t avail() const { return len_ - pos_; }
    const uint8_t* ptr() const { return buf_.data() + pos_; }
    bool atEof() const { return eof_; }
    void consume(size_t n) { pos_ += n; }
    // Top the buffer up (compacting first). Returns avail() > 0.
    bool fill() {
        if (pos_ > 0) {
            std::memmove(buf_.data(), buf_.data() + pos_, len_ - pos_);
            base_ += pos_;
            len_ -= pos_;
            pos_ = 0;
        }
        while (!eof_ && len_ < buf_.size()) {
            size_t r = std::fread(buf_.data() + len_, 1, buf_.size() - len_, f_);
            if (r == 0) { eof_ = true; break; }
            len_ += r;
            if (len_ >= buf_.size() / 2) break;
        }
        return avail() > 0;
    }
    bool ensure(size_t n) {  // n must be << buffer size
        if (avail() >= n) return true;
        fill();
        return avail() >= n;
    }
    bool skip(uint64_t n) {
        while (n) {
            if (avail() == 0 && !fill()) return false;
            size_t k = (size_t)std::min<uint64_t>(n, avail());
            consume(k);
            n -= k;
        }
        return true;
    }
private:
    FILE* f_;
    std::vector<uint8_t> buf_;
    size_t pos_ = 0, len_ = 0;
    uint64_t base_ = 0;
    bool eof_ = false;
};

struct Sink {
    FILE* f = nullptr;            // nullptr => discard
    ImportProgress* prog = nullptr;
    uint64_t written = 0;
    uint32_t crc = 0;
    bool ioError = false;
    bool cancelled = false;
    bool write(const uint8_t* p, size_t n) {
        if (n == 0) return true;
        if (prog->cancel.load()) { cancelled = true; return false; }
        if (f) {
            slowdown();
            if (std::fwrite(p, 1, n, f) != n) { ioError = true; return false; }
            prog->bytesDone += n;
        }
        crc = (uint32_t)mz_crc32(crc, p, n);
        written += n;
        return true;
    }
};

bool isNextSig(const uint8_t* p) {
    if (p[0] != 'P' || p[1] != 'K') return false;
    uint8_t a = p[2], b = p[3];
    return (a == 3 && b == 4) || (a == 1 && b == 2) || (a == 5 && b == 6) || (a == 6 && b == 6) ||
           (a == 6 && b == 7);
}

struct Desc {
    size_t len = 0;
    uint32_t crc = 0;
    uint64_t cs = 0, us = 0;
    bool match = false;
};

// Recognise a data descriptor at p. Layouts tried: [sig] crc csize usize with 32-bit or 64-bit
// sizes; the right one is the one followed by a valid next-record signature (and, preferably,
// whose values match what was measured while streaming).
bool parseDesc(const uint8_t* p, size_t av, bool eof, uint64_t comp, uint64_t uncomp, const uint32_t* crc,
               bool strict, bool sigOnly, Desc& d) {
    for (int v = 0; v < 4; ++v) {
        bool hasSig = v < 2, is64 = (v & 1) != 0;
        if (sigOnly && !hasSig) continue;
        size_t len = (hasSig ? 4 : 0) + 4 + (is64 ? 16 : 8);
        if (av < len) continue;
        if (hasSig && rd32(p) != 0x08074b50) continue;
        bool nextOk = av >= len + 4 ? isNextSig(p + len) : (eof && av == len);
        if (!nextOk) continue;
        const uint8_t* q = p + (hasSig ? 4 : 0);
        uint32_t c = rd32(q);
        uint64_t cs, us;
        if (is64) { cs = rd64(q + 4); us = rd64(q + 12); }
        else { cs = rd32(q + 4); us = rd32(q + 8); }
        bool match = is64 ? (cs == comp && us == uncomp) : (cs == (uint32_t)comp && us == (uint32_t)uncomp);
        if (crc && c != *crc) match = false;
        if (strict && !match) continue;
        d.len = len; d.crc = c; d.cs = cs; d.us = us; d.match = match;
        return true;
    }
    return false;
}

// Stream-inflate a raw deflate stream. Leaves the stream positioned right after it.
bool inflateStream(InStream& in, Sink& sink, uint64_t& compBytes, std::string& err) {
    tinfl_decompressor d;
    tinfl_init(&d);
    std::vector<uint8_t> dict(TINFL_LZ_DICT_SIZE);
    size_t dOfs = 0;
    uint64_t start = in.tell();
    for (;;) {
        if (in.avail() == 0 && !in.fill()) { err = "unexpected end of file"; return false; }
        size_t inSize = in.avail();
        size_t outSize = dict.size() - dOfs;
        tinfl_status st = tinfl_decompress(&d, in.ptr(), &inSize, dict.data(), dict.data() + dOfs, &outSize,
                                           TINFL_FLAG_HAS_MORE_INPUT);
        in.consume(inSize);
        if (outSize) {
            if (!sink.write(dict.data() + dOfs, outSize)) { err = sink.cancelled ? "cancelled" : "write error (disk full?)"; return false; }
            dOfs = (dOfs + outSize) & (TINFL_LZ_DICT_SIZE - 1);
        }
        if (st == TINFL_STATUS_DONE) break;
        if (st < 0) { err = "corrupt deflate data"; return false; }
    }
    compBytes = in.tell() - start;
    return true;
}

// Copy a stored entry of unknown length (general purpose bit 3): data runs until a data descriptor
// whose compressed-size field equals the bytes seen so far and which is followed by a valid record.
bool copyStoredUnknown(InStream& in, Sink& sink, uint64_t& compBytes, std::string& err) {
    uint64_t comp = 0;
    for (;;) {
        in.fill();
        size_t av = in.avail();
        const uint8_t* p = in.ptr();
        bool eof = in.atEof();
        if (av == 0) { err = "unexpected end of file"; return false; }
        size_t safe = eof ? av : (av > 64 ? av - 64 : 0);
        size_t i = 0;
        bool found = false;
        while (i < safe) {
            const void* q = std::memchr(p + i, 'P', safe - i);
            if (!q) { i = safe; break; }
            i = (size_t)((const uint8_t*)q - p);
            Desc d;
            if (av - i >= 4 && rd32(p + i) == 0x08074b50 &&
                parseDesc(p + i, av - i, eof, comp + i, comp + i, nullptr, true, true, d)) { found = true; break; }
            ++i;
        }
        if (!sink.write(p, i)) { err = sink.cancelled ? "cancelled" : "write error (disk full?)"; return false; }
        comp += i;
        in.consume(i);
        if (found) { compBytes = comp; return true; }
        if (eof && in.avail() == 0) { err = "unexpected end of file (no data descriptor)"; return false; }
        if (safe == 0 && !eof) { err = "internal buffering error"; return false; }
    }
}

// ---------------------------------------------------------------------------------------------
// Sequential (streaming) zip reader
// ---------------------------------------------------------------------------------------------

struct StreamCtx {
    ImportProgress* prog = nullptr;
    fs::path dataDir;        // empty + dry => discard everything
    bool dry = false;        // dry run: just walk entries and measure them
    std::function<std::string(const std::string&, bool&)> classify;  // name -> rel ("" = skip)
    std::unordered_map<std::string, ZEntry> hints;                   // central-directory hints by name
    // results
    std::vector<ZEntry> seen;         // dry run: every non-dir entry with measured size
    std::vector<std::string> errors;  // per-file errors
    int extracted = 0;
    bool cancelled = false;
    std::string fatal;
};

void recordErr(StreamCtx& c, const std::string& name, const std::string& why) {
    c.errors.push_back(name + ": " + why);
}

void streamScan(FILE* f, StreamCtx& c) {
    if (seek64(f, 0) != 0) { c.fatal = "could not seek in zip"; return; }
    InStream in(f);
    bool first = true;
    for (;;) {
        if (c.prog->cancel.load()) { c.cancelled = true; return; }
        if (!in.ensure(4)) {
            if (first) c.fatal = "file is empty or not a zip";
            return;  // clean end (archive without central directory)
        }
        uint32_t sig = rd32(in.ptr());
        if (first && sig == 0x08074b50) { in.consume(4); first = false; continue; }  // spanned marker
        uint64_t hdrOfs = in.tell();
        if (sig == 0x02014b50 || sig == 0x06054b50 || sig == 0x06064b50 || sig == 0x07064b50) {
            if (first) c.fatal = "no entries";
            return;
        }
        if (sig != 0x04034b50) {
            char b[96];
            std::snprintf(b, sizeof(b), first ? "not a zip file (bad signature)" : "unexpected data at offset %llu in zip (lost sync)",
                          (unsigned long long)hdrOfs);
            c.fatal = b;
            return;
        }
        first = false;
        if (!in.ensure(30)) { c.fatal = "truncated local header"; return; }
        const uint8_t* h = in.ptr();
        ZEntry e;
        e.flags = rd16(h + 6);
        e.method = rd16(h + 8);
        e.crc = rd32(h + 14);
        e.csize = rd32(h + 18);
        e.usize = rd32(h + 22);
        size_t nlen = rd16(h + 26), elen = rd16(h + 28);
        size_t hl = 30 + nlen + elen;
        if (!in.ensure(hl)) { c.fatal = "truncated local header"; return; }
        h = in.ptr();
        e.name.assign((const char*)h + 30, nlen);
        e.lho = hdrOfs;
        bool z64 = false;
        const uint8_t* x = h + 30 + nlen;
        for (size_t xo = 0; xo + 4 <= elen;) {
            uint16_t id = rd16(x + xo), sz = rd16(x + xo + 2);
            if (xo + 4 + sz > elen) break;
            if (id == 1) {
                size_t q = xo + 4;
                if (e.usize == 0xFFFFFFFFu && q + 8 <= xo + 4 + sz) { e.usize = rd64(x + q); q += 8; z64 = true; }
                if (e.csize == 0xFFFFFFFFu && q + 8 <= xo + 4 + sz) { e.csize = rd64(x + q); q += 8; z64 = true; }
            }
            xo += 4 + sz;
        }
        in.consume(hl);
        e.isDir = !e.name.empty() && (e.name.back() == '/' || e.name.back() == '\\');
        bool bit3 = (e.flags & 8) != 0;
        if (e.flags & 1) { c.fatal = "encrypted entries are not supported (" + e.name + ")"; return; }
        if (e.method != 0 && e.method != 8) {
            if (!bit3 && !z64 && e.csize != 0xFFFFFFFFu) { recordErr(c, e.name, "unsupported compression method " + std::to_string(e.method)); in.skip(e.csize); continue; }
            c.fatal = "unsupported compression method " + std::to_string(e.method) + " in " + e.name;
            return;
        }

        bool unsafe = false;
        std::string rel;
        if (!c.dry && !e.isDir && c.classify) rel = c.classify(e.name, unsafe);
        bool want = !rel.empty();

        // Cheap skip for entries we do not want whose size is known up front.
        if (!want && !c.dry && !bit3) {
            if (!in.skip(e.csize)) { c.fatal = "unexpected end of file"; return; }
            continue;
        }

        Sink sink;
        sink.prog = c.prog;
        FILE* out = nullptr;
        fs::path outPath;
        if (want) {
            outPath = c.dataDir / fromUtf8(rel);
            if (!underDir(c.dataDir, outPath)) { recordErr(c, e.name, "unsafe path rejected"); want = false; }
        }
        if (want) {
            std::error_code ec;
            fs::create_directories(outPath.parent_path(), ec);
            if (ec) { c.fatal = "Could not create folder for " + rel + ": " + ec.message(); return; }
            out = openWrite(outPath);
            if (!out) { c.fatal = "Could not write " + toUtf8(outPath); return; }
            c.prog->setMessage("Extracting " + rel);
        }
        sink.f = out;

        uint64_t comp = 0;
        std::string err;
        bool ok;
        if (e.method == 8) ok = inflateStream(in, sink, comp, err);
        else if (!bit3) {
            ok = true;
            comp = e.csize;
            uint64_t left = e.csize;
            while (left) {
                if (in.avail() == 0 && !in.fill()) { ok = false; err = "unexpected end of file"; break; }
                size_t k = (size_t)std::min<uint64_t>(left, in.avail());
                if (!sink.write(in.ptr(), k)) { ok = false; err = sink.cancelled ? "cancelled" : "write error (disk full?)"; break; }
                in.consume(k);
                left -= k;
            }
        } else ok = copyStoredUnknown(in, sink, comp, err);
        if (out) {
            int rc = std::fclose(out);
            if (rc != 0 && ok) { ok = false; err = "write error (disk full?)"; sink.ioError = true; }
        }
        if (!ok) {
            if (sink.cancelled) { c.cancelled = true; return; }
            if (sink.ioError) { c.fatal = "Failed extracting " + e.name + ": " + err; return; }
            c.fatal = "Failed extracting " + e.name + ": " + err + " (archive damaged at offset " + std::to_string(hdrOfs) + ")";
            return;
        }

        // Expected CRC / sizes: from the data descriptor (bit 3) or the local header.
        uint32_t expCrc = e.crc;
        bool sizesOk = true;
        if (bit3) {
            in.ensure(40);
            Desc d;
            bool got = parseDesc(in.ptr(), in.avail(), in.atEof(), comp, sink.written, &sink.crc, true, false, d) ||
                       parseDesc(in.ptr(), in.avail(), in.atEof(), comp, sink.written, &sink.crc, false, false, d);
            if (!got) {
                c.fatal = "Failed extracting " + e.name + ": data descriptor not found after entry data (archive damaged at offset " +
                          std::to_string(hdrOfs) + ")";
                return;
            }
            in.consume(d.len);
            expCrc = d.crc;
            sizesOk = !(d.crc == sink.crc && !d.match);  // CRC ok but sizes off => report below
        } else if (e.method == 8 && !z64 && e.csize != 0xFFFFFFFFu && e.csize != (uint32_t)comp) {
            sizesOk = false;
        }
        if (c.dry) {
            ZEntry s = e;
            s.usize = sink.written;
            s.crc = sink.crc;
            s.csize = comp;
            c.seen.push_back(std::move(s));
            continue;
        }
        if (e.isDir) continue;
        if (!want && rel.empty()) continue;  // skipped entry (bit 3): data already discarded
        char buf[96];
        bool bad = false;
        if (sink.crc != expCrc) {
            std::snprintf(buf, sizeof(buf), "CRC mismatch (expected %08x, got %08x)", expCrc, sink.crc);
            recordErr(c, e.name, buf);
            bad = true;
        } else {
            auto it = c.hints.find(e.name);
            if (it != c.hints.end() && it->second.crc != sink.crc) {
                std::snprintf(buf, sizeof(buf), "CRC differs from central directory (%08x vs %08x)", it->second.crc, sink.crc);
                recordErr(c, e.name, buf);
                bad = true;
            }
        }
        if (!sizesOk && !bad) { recordErr(c, e.name, "size mismatch in data descriptor"); bad = true; }
        if (want && !bad) {
            ++c.prog->filesDone;
            ++c.extracted;
        }
    }
}

// ---------------------------------------------------------------------------------------------
// Zip import
// ---------------------------------------------------------------------------------------------

// True if every non-directory central directory entry points at a local header with the same name.
bool centralDirConsistent(FILE* f, const std::vector<ZEntry>& entries, uint64_t fsize) {
    for (const auto& e : entries) {
        uint8_t h[30];
        if (e.lho + 30 > fsize || !readAt(f, e.lho, h, 30)) return false;
        if (rd32(h) != 0x04034b50) return false;
        size_t nlen = rd16(h + 26);
        if (nlen != e.name.size()) return false;
        std::string nm(nlen, '\0');
        if (nlen && std::fread(&nm[0], 1, nlen, f) != nlen) return false;
        if (nm != e.name) return false;
    }
    return true;
}

void importZip(const std::string& source, ImportProgress& prog) {
    g_slowUs = (unsigned)envNumber("REFRACT_IMPORT_SLOW_US");
    const uint64_t wrapN = envNumber("REFRACT_ZIP_OFFSET_WRAP");

    FILE* fp = openRead(source);
    if (!fp) { fail(prog, "Could not open " + source); return; }
    struct FileCloser { FILE* f; ~FileCloser() { if (f) std::fclose(f); } } fcloser{fp};
    seekEnd64(fp);
    const uint64_t fsize = tell64(fp);

    prog.setMessage("Scanning zip...");

    // Try miniz first.
    mz_zip_archive zip;
    std::memset(&zip, 0, sizeof(zip));
    bool mzOpen = mz_zip_reader_init_file_v2(&zip, source.c_str(), 0, 0, 0) != 0;
    std::string mzErr = mzOpen ? "" : mz_zip_get_error_string(mz_zip_get_last_error(&zip));
    struct ZipCloser { mz_zip_archive* z; bool open; ~ZipCloser() { if (open) mz_zip_reader_end(z); } } zcloser{&zip, mzOpen};

    std::vector<ZEntry> entries;
    bool useMz = false;
    if (mzOpen) {
        const mz_uint count = mz_zip_reader_get_num_files(&zip);
        for (mz_uint i = 0; i < count; ++i) {
            mz_zip_archive_file_stat st;
            if (!mz_zip_reader_file_stat(&zip, i, &st)) continue;
            ZEntry z;
            z.name = st.m_filename;
            z.usize = st.m_uncomp_size;
            z.csize = st.m_comp_size;
            z.crc = st.m_crc32;
            z.lho = (uint64_t)st.m_local_header_ofs;
            if (wrapN) z.lho %= wrapN;
            z.method = st.m_method;
            z.index = i;
            z.isDir = st.m_is_directory != 0;
            entries.push_back(std::move(z));
        }
        std::vector<ZEntry> files;
        for (auto& e : entries) if (!e.isDir) files.push_back(e);
        useMz = centralDirConsistent(fp, files, fsize);
        if (!useMz) {
            mz_zip_reader_end(&zip);
            zcloser.open = false;
        }
    }

    std::vector<std::string> names;
    StreamCtx sc;
    sc.prog = &prog;
    std::vector<std::string> rootKeys;

    if (!useMz) {
        prog.setMessage("Zip has a non-standard layout (large Finder zip?); using sequential reader...");
        std::vector<ZEntry> cd;
        if (readCentralDir(fp, fsize, wrapN, cd)) {
            for (auto& e : cd) if (!e.isDir) { names.push_back(e.name); sc.hints[e.name] = e; }
        }
        if (names.empty()) {
            // No usable central directory: walk the archive once just to learn names/sizes.
            prog.setMessage("Central directory unreadable; scanning archive sequentially...");
            StreamCtx dry;
            dry.prog = &prog;
            dry.dry = true;
            streamScan(fp, dry);
            if (dry.cancelled) { fail(prog, "Cancelled"); return; }
            if (!dry.fatal.empty() && dry.seen.empty()) {
                std::string m = "Could not open zip: " + dry.fatal;
                if (!mzErr.empty()) m += " (" + mzErr + ")";
                fail(prog, m);
                return;
            }
            for (auto& e : dry.seen) { names.push_back(e.name); sc.hints[e.name] = e; }
            if (!dry.fatal.empty() || !dry.errors.empty()) {
                // keep going: the real pass reports the precise error if it matters
            }
        }
    } else {
        for (auto& e : entries) if (!e.isDir) names.push_back(e.name);
    }

    if (!findRoot(names, rootKeys)) {
        fail(prog, "This zip does not look like a Portal 2 install (no portal2/gameinfo.txt or "
                   "portal2/pak01_dir.vpk found). Zip the whole \"Portal 2\" folder.");
        return;
    }

    // Select entries + totals.
    std::vector<Selected> sel;
    uint64_t total = 0;
    int rejected = 0, expectedFiles = 0;
    for (const auto& e : entries) {
        if (e.isDir || !useMz) continue;
        bool unsafe = false;
        std::string rel = mapName(e.name, rootKeys, unsafe);
        if (unsafe) { ++rejected; continue; }
        if (rel.empty()) continue;
        sel.push_back({e.index, rel, e.usize, e.lho});
        total += e.usize;
    }
    if (!useMz) {
        for (const auto& n : names) {
            bool unsafe = false;
            std::string rel = mapName(n, rootKeys, unsafe);
            if (unsafe) { ++rejected; continue; }
            if (rel.empty()) continue;
            ++expectedFiles;
            total += sc.hints[n].usize;
        }
    }
    const int fileCount = useMz ? (int)sel.size() : expectedFiles;
    if (fileCount == 0) {
        fail(prog, "No game files found to import in this zip.");
        return;
    }
    if (useMz) std::sort(sel.begin(), sel.end(), [](const Selected& a, const Selected& b) { return a.headerOfs < b.headerOfs; });

    prog.bytesTotal = total;
    prog.filesTotal = fileCount;
    prog.bytesDone = 0;
    prog.filesDone = 0;

    // Prepare destination.
    fs::path dataDir = fromUtf8(defaultDataDir());
    std::error_code ec;
    if (fs::exists(dataDir, ec)) {
        prog.setMessage("Removing previous import...");
        removeAll(dataDir);
    }
    fs::create_directories(dataDir, ec);
    if (ec) { fail(prog, "Could not create " + toUtf8(dataDir) + ": " + ec.message()); return; }

    const uint64_t margin = 256ull * 1024 * 1024;
    auto sp = fs::space(dataDir, ec);
    if (!ec && sp.available < total + margin) {
        removeAll(dataDir);
        fail(prog, "Not enough disk space: need " + humanBytes(total + margin) + ", only " +
                       humanBytes(sp.available) + " available at " + toUtf8(dataDir));
        return;
    }

    auto cleanupFail = [&](const std::string& msg) {
        removeAll(dataDir);
        fail(prog, msg);
    };

    if (useMz) {
        std::vector<char> ioBuf(1 << 20);
        for (const auto& s : sel) {
            if (prog.cancel.load()) { cleanupFail("Cancelled"); return; }
            fs::path out = dataDir / fromUtf8(s.rel);
            if (!underDir(dataDir, out)) { cleanupFail("Unsafe path in zip: " + s.rel); return; }
            fs::create_directories(out.parent_path(), ec);
            if (ec) { cleanupFail("Could not create folder for " + s.rel + ": " + ec.message()); return; }
            prog.setMessage("Extracting " + s.rel);
            FILE* f = openWrite(out);
            if (!f) { cleanupFail("Could not write " + toUtf8(out)); return; }
            std::setvbuf(f, ioBuf.data(), _IOFBF, ioBuf.size());
            WriteCtx ctx{f, &prog};
            mz_bool ok = mz_zip_reader_extract_to_callback(&zip, s.index, writeCb, &ctx, 0);
            int closeRc = std::fclose(f);
            if (prog.cancel.load()) { cleanupFail("Cancelled"); return; }
            if (!ok || ctx.failedWrite || closeRc != 0) {
                std::string why = ctx.failedWrite || closeRc != 0
                                      ? "write error (disk full?)"
                                      : mz_zip_get_error_string(mz_zip_get_last_error(&zip));
                cleanupFail("Failed extracting " + s.rel + ": " + why);
                return;
            }
            ++prog.filesDone;
        }
    } else {
        sc.dataDir = dataDir;
        sc.classify = [&](const std::string& name, bool& unsafe) {
            std::string rel = mapName(name, rootKeys, unsafe);
            return rel;
        };
        streamScan(fp, sc);
        if (sc.cancelled || prog.cancel.load()) { cleanupFail("Cancelled"); return; }
        if (!sc.fatal.empty()) {
            std::string m = sc.fatal;
            if (!sc.errors.empty()) m += " [also: " + sc.errors[0] + "]";
            cleanupFail(m);
            return;
        }
        if (!sc.errors.empty()) {
            std::string m = std::to_string(sc.errors.size()) + " file(s) failed verification: ";
            for (size_t i = 0; i < sc.errors.size() && i < 5; ++i) m += (i ? "; " : "") + sc.errors[i];
            if (sc.errors.size() > 5) m += "; ...";
            cleanupFail(m);
            return;
        }
        if (sc.extracted < expectedFiles) {
            cleanupFail("Zip ended early: only " + std::to_string(sc.extracted) + " of " + std::to_string(expectedFiles) +
                        " game files could be read. The file may be truncated or damaged.");
            return;
        }
    }

    std::string root = toUtf8(dataDir);
    if (!isValidGameRoot(root)) {
        cleanupFail("Import finished but the result is not a valid Portal 2 install.");
        return;
    }
    writeGameRoot(root);
    std::string msg = "Import complete: " + std::to_string(fileCount) + " files, " + humanBytes(total);
    if (rejected) msg += " (" + std::to_string(rejected) + " unsafe entries skipped)";
    if (!useMz) msg += " [sequential zip reader]";
    finish(prog, false, msg);
}

void importDir(const std::string& source, ImportProgress& prog) {
    std::error_code ec;
    fs::path src = fs::absolute(fromUtf8(source), ec);
    if (ec || !fs::is_directory(src, ec)) {
        fail(prog, "Not a folder: " + source);
        return;
    }
    // Be lenient: the root itself, a parent containing "Portal 2" (steamapps/common too), the
    // portal2 folder, or a folder next to / inside portal2.app (macOS).
    std::vector<fs::path> candidates = {src, src / "Portal 2"};
    if (matchKey(toUtf8(src.filename())) == "portal2") candidates.push_back(src.parent_path());
    for (fs::path a = src; a.has_parent_path() && a.parent_path() != a; a = a.parent_path()) {
        if (endsWith(matchKey(toUtf8(a.filename())), ".app")) { candidates.push_back(a.parent_path()); break; }
    }
    candidates.push_back(src / "steamapps" / "common" / "Portal 2");
    candidates.push_back(src / "common" / "Portal 2");
    for (fs::directory_iterator it(src, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code e2;
        if (it->is_directory(e2)) candidates.push_back(it->path());  // e.g. "PORTAL 2", "Portal 2 (1)"
    }
    for (const auto& c : candidates) {
        std::string s = toUtf8(c);
        if (isValidGameRoot(s)) {
            writeGameRoot(s);
            finish(prog, false, "Using game folder: " + s);
            return;
        }
    }
    fail(prog, "That folder does not look like a Portal 2 install (expected portal2/gameinfo.txt "
               "or portal2/pak01_dir.vpk inside it).");
}

} // namespace

std::string defaultDataDir() {
    std::string s = prefDir();
    if (!s.empty() && s.back() != '/' && s.back() != '\\') s += '/';
    return s + "game";
}

bool isValidGameRoot(const std::string& root) {
    std::error_code ec;
    fs::path r = fromUtf8(root);
    if (!fs::is_directory(r, ec)) return false;
    for (fs::directory_iterator it(r, ec), end; !ec && it != end; it.increment(ec)) {
        if (matchKey(toUtf8(it->path().filename())) != "portal2") continue;
        std::error_code e2;
        if (!it->is_directory(e2)) continue;
        for (fs::directory_iterator j(it->path(), e2), end2; !e2 && j != end2; j.increment(e2)) {
            std::string n = matchKey(toUtf8(j->path().filename()));
            if (n == "gameinfo.txt" || n == "pak01_dir.vpk") return true;
        }
    }
    return false;
}

void startImport(const std::string& source, ImportProgress& progress, std::thread& worker) {
    progress.running = true;
    progress.done = false;
    progress.failed = false;
    progress.cancel = false;
    progress.bytesDone = 0;
    progress.bytesTotal = 0;
    progress.filesDone = 0;
    progress.filesTotal = 0;
    progress.setMessage("Starting import...");
    if (worker.joinable()) worker.join();
    worker = std::thread([source, &progress]() {
        try {
            std::error_code ec;
            if (fs::is_directory(fromUtf8(source), ec)) importDir(source, progress);
            else importZip(source, progress);
        } catch (const std::exception& e) {
            fail(progress, std::string("Import error: ") + e.what());
        } catch (...) {
            fail(progress, "Import error: unknown exception");
        }
    });
}

std::string loadSavedGameRoot() {
    std::ifstream f(gameRootFile(), std::ios::binary);
    if (!f) return {};
    std::string line;
    std::getline(f, line);
    while (!line.empty() && std::isspace((unsigned char)line.back())) line.pop_back();
    while (!line.empty() && std::isspace((unsigned char)line.front())) line.erase(line.begin());
    if (line.empty() || !isValidGameRoot(line)) return {};
    return line;
}

} // namespace rf
