// Refract - MIT licensed. Imports the user's own Portal 2 install (zip or folder).
#include "launcher/importer.h"

#include <SDL3/SDL.h>
#include "miniz.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace rf {

namespace {

std::string lower(std::string s) {
    for (auto& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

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

void writeGameRoot(const std::string& root) {
    std::ofstream f(gameRootFile(), std::ios::binary | std::ios::trunc);
    f << root << "\n";
}

// Split a normalized ('/'-separated) path into components (empty ones dropped).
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

bool isMacJunk(const std::string& lowerNorm) {
    if (lowerNorm.rfind("__macosx/", 0) == 0 || lowerNorm.find("/__macosx/") != std::string::npos) return true;
    size_t slash = lowerNorm.find_last_of('/');
    std::string base = slash == std::string::npos ? lowerNorm : lowerNorm.substr(slash + 1);
    return base.rfind("._", 0) == 0;
}

bool endsWith(const std::string& s, const std::string& suf) {
    return s.size() >= suf.size() && s.compare(s.size() - suf.size(), suf.size(), suf) == 0;
}

// Decide whether the path relative to the install root should be extracted.
bool wantRelPath(const std::string& rel) {
    static const std::set<std::string> topDirs = {
        "portal2", "portal2_dlc1", "portal2_dlc2", "portal2_dlc3", "update", "platform"};
    auto parts = splitPath(rel);
    if (parts.size() < 2) return false; // files directly in the root are never needed
    if (!topDirs.count(lower(parts[0]))) return false;
    for (size_t i = 0; i < parts.size(); ++i) {
        std::string c = lower(parts[i]);
        if (c == "bin" || endsWith(c, ".app")) return false;
    }
    std::string base = lower(parts.back());
    for (const char* ext : {".exe", ".dll", ".dylib", ".so"}) if (endsWith(base, ext)) return false;
    if (base.find(".so.") != std::string::npos) return false;
    return true;
}

struct Selected {
    mz_uint index;
    std::string rel;       // path relative to install root (original case, '/')
    uint64_t size;
    uint64_t headerOfs;
};

struct WriteCtx {
    FILE* f;
    ImportProgress* prog;
    bool failedWrite = false;
};

size_t writeCb(void* opaque, mz_uint64 /*ofs*/, const void* buf, size_t n) {
    auto* c = static_cast<WriteCtx*>(opaque);
    if (c->prog->cancel.load()) return 0;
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

void importZip(const std::string& source, ImportProgress& prog) {
    mz_zip_archive zip;
    std::memset(&zip, 0, sizeof(zip));
    if (!mz_zip_reader_init_file_v2(&zip, source.c_str(), 0, 0, 0)) {
        fail(prog, std::string("Could not open zip: ") +
                       mz_zip_get_error_string(mz_zip_get_last_error(&zip)));
        return;
    }
    struct Closer { mz_zip_archive* z; ~Closer() { mz_zip_reader_end(z); } } closer{&zip};

    prog.setMessage("Scanning zip...");
    const mz_uint count = mz_zip_reader_get_num_files(&zip);

    // Pass 1: find install root = shortest prefix preceding portal2/gameinfo.txt or pak01_dir.vpk.
    bool haveRoot = false;
    std::string rootLower; // lowercase prefix incl. trailing '/', or ""
    for (mz_uint i = 0; i < count; ++i) {
        mz_zip_archive_file_stat st;
        if (!mz_zip_reader_file_stat(&zip, i, &st)) continue;
        if (st.m_is_directory) continue;
        std::string n = lower(normalizeName(st.m_filename));
        if (isMacJunk(n) || isUnsafePath(n)) continue;
        for (const char* key : {"portal2/gameinfo.txt", "portal2/pak01_dir.vpk"}) {
            std::string k = key;
            if (n == k || (endsWith(n, k) && n[n.size() - k.size() - 1] == '/')) {
                std::string prefix = n.substr(0, n.size() - k.size());
                if (!haveRoot || prefix.size() < rootLower.size()) { rootLower = prefix; haveRoot = true; }
            }
        }
    }
    if (!haveRoot) {
        fail(prog, "This zip does not look like a Portal 2 install (no portal2/gameinfo.txt or "
                   "portal2/pak01_dir.vpk found). Zip the whole \"Portal 2\" folder.");
        return;
    }

    // Pass 2: select entries.
    std::vector<Selected> sel;
    uint64_t total = 0;
    int rejected = 0;
    for (mz_uint i = 0; i < count; ++i) {
        mz_zip_archive_file_stat st;
        if (!mz_zip_reader_file_stat(&zip, i, &st)) continue;
        if (st.m_is_directory) continue;
        std::string norm = normalizeName(st.m_filename);
        std::string ln = lower(norm);
        if (isMacJunk(ln)) continue;
        if (ln.compare(0, rootLower.size(), rootLower) != 0) continue;
        std::string rel = norm.substr(rootLower.size());
        if (isUnsafePath(norm) || isUnsafePath(rel)) { ++rejected; continue; }
        if (!wantRelPath(rel)) continue;
        sel.push_back({i, rel, (uint64_t)st.m_uncomp_size, (uint64_t)st.m_local_header_ofs});
        total += st.m_uncomp_size;
    }
    if (sel.empty()) {
        fail(prog, "No game files found to import in this zip.");
        return;
    }
    // Read in on-disk order for sequential I/O.
    std::sort(sel.begin(), sel.end(), [](const Selected& a, const Selected& b) { return a.headerOfs < b.headerOfs; });

    prog.bytesTotal = total;
    prog.filesTotal = (int)sel.size();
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

    std::vector<char> ioBuf(1 << 20);
    for (const auto& s : sel) {
        if (prog.cancel.load()) { cleanupFail("Cancelled"); return; }
        fs::path out = dataDir / fromUtf8(s.rel);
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

    std::string root = toUtf8(dataDir);
    if (!isValidGameRoot(root)) {
        cleanupFail("Import finished but the result is not a valid Portal 2 install.");
        return;
    }
    writeGameRoot(root);
    std::string msg = "Import complete: " + std::to_string(sel.size()) + " files, " + humanBytes(total);
    if (rejected) msg += " (" + std::to_string(rejected) + " unsafe entries skipped)";
    finish(prog, false, msg);
}

void importDir(const std::string& source, ImportProgress& prog) {
    std::error_code ec;
    fs::path src = fs::absolute(fromUtf8(source), ec);
    if (ec || !fs::is_directory(src, ec)) {
        fail(prog, "Not a folder: " + source);
        return;
    }
    // Be lenient: accept the root itself, a parent containing "Portal 2", or the portal2 folder.
    std::vector<fs::path> candidates = {src, src / "Portal 2"};
    if (lower(toUtf8(src.filename())) == "portal2") candidates.push_back(src.parent_path());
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
        if (lower(toUtf8(it->path().filename())) != "portal2") continue;
        std::error_code e2;
        if (!it->is_directory(e2)) continue;
        for (fs::directory_iterator j(it->path(), e2), end2; !e2 && j != end2; j.increment(e2)) {
            std::string n = lower(toUtf8(j->path().filename()));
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
