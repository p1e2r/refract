// Virtual filesystem: loose directories, VPK archives, in-memory zips. MIT licensed.
#include "core/vfs.h"
#include "core/log.h"
#include "core/lzma.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <unordered_map>

#include "miniz.h"

namespace fs = std::filesystem;

namespace rf {

namespace {

std::string lowerStr(std::string s) {
    for (auto& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

std::string pathToUtf8(const fs::path& p) {
    auto u = p.generic_u8string();
    return std::string(u.begin(), u.end());
}

fs::path pathFromUtf8(const std::string& s) {
    return fs::path(std::u8string(s.begin(), s.end()));
}

int seek64(FILE* f, uint64_t off) {
#ifdef _WIN32
    return _fseeki64(f, (long long)off, SEEK_SET);
#else
    return fseeko(f, (off_t)off, SEEK_SET);
#endif
}

std::string dirPrefix(const std::string& dir) {
    std::string d = normalizePath(dir);
    if (!d.empty() && d.back() != '/') d += '/';
    return d;
}

bool matches(const std::string& path, const std::string& prefix, const std::string& extLower) {
    if (path.size() < prefix.size() || path.compare(0, prefix.size(), prefix) != 0) return false;
    if (extLower.empty()) return true;
    return path.size() >= extLower.size() &&
           path.compare(path.size() - extLower.size(), extLower.size(), extLower) == 0;
}

// ---------------------------------------------------------------- directory
class DirMount : public Mount {
public:
    std::unordered_map<std::string, fs::path> files;

    std::optional<Bytes> read(const std::string& np) override {
        auto it = files.find(np);
        if (it == files.end()) return std::nullopt;
        std::ifstream f(it->second, std::ios::binary | std::ios::ate);
        if (!f) return std::nullopt;
        auto sz = f.tellg();
        if (sz < 0) return std::nullopt;
        Bytes b((size_t)sz);
        f.seekg(0);
        if (sz > 0) f.read(reinterpret_cast<char*>(b.data()), sz);
        if (!f && sz > 0) return std::nullopt;
        return b;
    }
    bool exists(const std::string& np) override { return files.count(np) != 0; }
    void list(const std::string& dir, const std::string& ext, std::vector<std::string>& out) override {
        std::string pre = dirPrefix(dir), e = lowerStr(ext);
        for (const auto& kv : files)
            if (matches(kv.first, pre, e)) out.push_back(kv.first);
    }
};

// ---------------------------------------------------------------- VPK
class VpkMount : public Mount {
public:
    struct Entry {
        uint16_t archive = 0;
        uint32_t offset = 0, length = 0;
        Bytes preload;
    };
    std::unordered_map<std::string, Entry> entries;
    fs::path dirPath;
    std::string baseName;  // dir filename without "_dir.vpk"
    uint64_t dataStart = 0;

    std::mutex mu;
    std::map<int, FILE*> handles;

    ~VpkMount() override {
        for (auto& kv : handles) if (kv.second) std::fclose(kv.second);
    }

    FILE* openArchive(int idx) {  // caller holds mu
        auto it = handles.find(idx);
        if (it != handles.end()) return it->second;
        FILE* f = nullptr;
        if (idx == 0x7FFF) {
            f = std::fopen(dirPath.string().c_str(), "rb");
        } else {
            char suffix[32];
            std::snprintf(suffix, sizeof suffix, "_%03d.vpk", idx);
            std::string want = baseName + suffix;
            fs::path folder = dirPath.parent_path();
            if (folder.empty()) folder = ".";
            fs::path exact = folder / pathFromUtf8(want);
            std::error_code ec;
            if (fs::exists(exact, ec)) {
                f = std::fopen(exact.string().c_str(), "rb");
            } else {
                std::string wl = lowerStr(want);
                for (fs::directory_iterator di(folder, ec), end; !ec && di != end; di.increment(ec)) {
                    if (lowerStr(pathToUtf8(di->path().filename())) == wl) {
                        f = std::fopen(di->path().string().c_str(), "rb");
                        break;
                    }
                }
            }
            if (!f) RF_LOG("vpk: cannot open archive %s", want.c_str());
        }
        handles[idx] = f;
        return f;
    }

    std::optional<Bytes> read(const std::string& np) override {
        auto it = entries.find(np);
        if (it == entries.end()) return std::nullopt;
        const Entry& e = it->second;
        Bytes out(e.preload.size() + e.length);
        if (!e.preload.empty()) std::memcpy(out.data(), e.preload.data(), e.preload.size());
        if (e.length == 0) return out;
        std::lock_guard<std::mutex> lk(mu);
        FILE* f = openArchive(e.archive);
        if (!f) return std::nullopt;
        uint64_t off = (e.archive == 0x7FFF ? dataStart : 0) + e.offset;
        if (seek64(f, off) != 0) return std::nullopt;
        if (std::fread(out.data() + e.preload.size(), 1, e.length, f) != e.length) return std::nullopt;
        return out;
    }
    bool exists(const std::string& np) override { return entries.count(np) != 0; }
    void list(const std::string& dir, const std::string& ext, std::vector<std::string>& out) override {
        std::string pre = dirPrefix(dir), e = lowerStr(ext);
        for (const auto& kv : entries)
            if (matches(kv.first, pre, e)) out.push_back(kv.first);
    }
};

uint32_t rd32(const uint8_t* p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
uint16_t rd16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }

// ---------------------------------------------------------------- zip
class ZipMount : public Mount {
public:
    Bytes data;
    mz_zip_archive zip;
    bool ok = false;
    std::unordered_map<std::string, mz_uint> index;
    std::mutex mu;

    ZipMount() { std::memset(&zip, 0, sizeof zip); }
    ~ZipMount() override { if (ok) mz_zip_reader_end(&zip); }

    std::optional<Bytes> read(const std::string& np) override {
        auto it = index.find(np);
        if (it == index.end()) return std::nullopt;
        std::lock_guard<std::mutex> lk(mu);
        mz_zip_archive_file_stat st;
        if (!mz_zip_reader_file_stat(&zip, it->second, &st)) return std::nullopt;
        Bytes out((size_t)st.m_uncomp_size);
        if (st.m_uncomp_size == 0) return out;
        if (st.m_method == 14) return readLzmaEntry(st, std::move(out));
        if (!mz_zip_reader_extract_to_mem(&zip, it->second, out.data(), out.size(), 0)) return std::nullopt;
        return out;
    }
    // Zip method 14 (LZMA), which miniz refuses: parse the local header ourselves.
    // Entry data = { u8 verMajor, u8 verMinor, u16 propsSize(=5), u8 props[5], raw LZMA stream }.
    std::optional<Bytes> readLzmaEntry(const mz_zip_archive_file_stat& st, Bytes out) {
        const uint64_t ofs = st.m_local_header_ofs, total = data.size();
        if (ofs > total || total - ofs < 30) return std::nullopt;
        const uint8_t* h = data.data() + ofs;
        uint32_t sig = (uint32_t)h[0] | ((uint32_t)h[1] << 8) | ((uint32_t)h[2] << 16) | ((uint32_t)h[3] << 24);
        if (sig != 0x04034b50u) return std::nullopt;
        uint64_t start = ofs + 30 + rd16(h + 26) + rd16(h + 28);
        if (start > total || st.m_comp_size > total - start || st.m_comp_size < 9) return std::nullopt;
        const uint8_t* p = data.data() + start;
        if (rd16(p + 2) != 5) return std::nullopt;
        if (!lzmaDecode(p + 4, p + 9, (size_t)st.m_comp_size - 9, out.data(), out.size())) return std::nullopt;
        return out;
    }
    bool exists(const std::string& np) override { return index.count(np) != 0; }
    void list(const std::string& dir, const std::string& ext, std::vector<std::string>& out) override {
        std::string pre = dirPrefix(dir), e = lowerStr(ext);
        for (const auto& kv : index)
            if (matches(kv.first, pre, e)) out.push_back(kv.first);
    }
};

} // namespace

std::string normalizePath(std::string p) {
    std::string o;
    o.reserve(p.size());
    for (char c : p) {
        if (c == '\\') c = '/';
        c = (char)std::tolower((unsigned char)c);
        if (c == '/' && !o.empty() && o.back() == '/') continue;
        o += c;
    }
    for (;;) {
        if (o.size() >= 2 && o[0] == '.' && o[1] == '/') o.erase(0, 2);
        else if (!o.empty() && o[0] == '/') o.erase(0, 1);
        else break;
    }
    return o;
}

std::unique_ptr<Mount> mountDirectory(const std::string& diskPath) {
    fs::path root = pathFromUtf8(diskPath);
    std::error_code ec;
    if (!fs::is_directory(root, ec)) {
        RF_LOG("vfs: not a directory: %s", diskPath.c_str());
        return nullptr;
    }
    auto m = std::make_unique<DirMount>();
    fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
    while (!ec && it != end) {
        std::error_code e2;
        if (it->is_regular_file(e2)) {
            fs::path rel = fs::relative(it->path(), root, e2);
            if (!e2) m->files.emplace(normalizePath(pathToUtf8(rel)), it->path());
        }
        it.increment(ec);
    }
    return m;
}

std::unique_ptr<Mount> mountVpk(const std::string& dirVpkPath) {
    fs::path p = pathFromUtf8(dirVpkPath);
    FILE* f = std::fopen(p.string().c_str(), "rb");
    if (!f) { RF_LOG("vpk: cannot open %s", dirVpkPath.c_str()); return nullptr; }
    uint8_t hdr[28];
    size_t got = std::fread(hdr, 1, 12, f);
    if (got != 12 || rd32(hdr) != 0x55AA1234u) {
        RF_LOG("vpk: bad signature in %s", dirVpkPath.c_str());
        std::fclose(f);
        return nullptr;
    }
    uint32_t version = rd32(hdr + 4), treeSize = rd32(hdr + 8);
    size_t headerSize = 12;
    if (version == 2) {
        if (std::fread(hdr + 12, 1, 16, f) != 16) { std::fclose(f); return nullptr; }
        headerSize = 28;
    } else if (version != 1) {
        RF_LOG("vpk: unsupported version %u in %s", version, dirVpkPath.c_str());
        std::fclose(f);
        return nullptr;
    }
    Bytes tree(treeSize);
    if (treeSize && std::fread(tree.data(), 1, treeSize, f) != treeSize) {
        RF_LOG("vpk: truncated tree in %s", dirVpkPath.c_str());
        std::fclose(f);
        return nullptr;
    }

    auto m = std::make_unique<VpkMount>();
    m->dirPath = p;
    m->dataStart = headerSize + (uint64_t)treeSize;
    std::string fname = pathToUtf8(p.filename());
    const std::string suf = "_dir.vpk";
    if (fname.size() >= suf.size() && lowerStr(fname.substr(fname.size() - suf.size())) == suf)
        m->baseName = fname.substr(0, fname.size() - suf.size());
    else if (fname.size() >= 4 && lowerStr(fname.substr(fname.size() - 4)) == ".vpk")
        m->baseName = fname.substr(0, fname.size() - 4);
    else
        m->baseName = fname;
    m->handles[0x7FFF] = f;  // keep the dir file open for embedded data

    size_t pos = 0;
    bool bad = false;
    auto readStr = [&](std::string& s) -> bool {
        size_t st = pos;
        while (pos < tree.size() && tree[pos] != 0) ++pos;
        if (pos >= tree.size()) { bad = true; return false; }
        s.assign(reinterpret_cast<const char*>(tree.data() + st), pos - st);
        ++pos;
        return true;
    };
    std::string ext, dir, name;
    while (!bad && readStr(ext) && !ext.empty()) {
        while (!bad && readStr(dir) && !dir.empty()) {
            while (!bad && readStr(name) && !name.empty()) {
                if (pos + 18 > tree.size()) { bad = true; break; }
                const uint8_t* q = tree.data() + pos;
                VpkMount::Entry e;
                uint16_t preload = rd16(q + 4);
                e.archive = rd16(q + 6);
                e.offset = rd32(q + 8);
                e.length = rd32(q + 12);
                pos += 18;
                if (pos + preload > tree.size()) { bad = true; break; }
                e.preload.assign(tree.begin() + pos, tree.begin() + pos + preload);
                pos += preload;
                std::string full = (dir == " " ? std::string() : dir + "/") + name + (ext == " " ? std::string() : "." + ext);
                m->entries[normalizePath(full)] = std::move(e);
            }
        }
    }
    if (bad) RF_LOG("vpk: tree parse ended early in %s", dirVpkPath.c_str());
    return m;
}

std::unique_ptr<Mount> mountZipMemory(Bytes zipData) {
    auto m = std::make_unique<ZipMount>();
    m->data = std::move(zipData);
    if (m->data.empty() || !mz_zip_reader_init_mem(&m->zip, m->data.data(), m->data.size(), 0)) {
        RF_LOG("zip: failed to open in-memory archive");
        return nullptr;
    }
    m->ok = true;
    mz_uint n = mz_zip_reader_get_num_files(&m->zip);
    for (mz_uint i = 0; i < n; ++i) {
        if (mz_zip_reader_is_file_a_directory(&m->zip, i)) continue;
        mz_zip_archive_file_stat st;
        if (!mz_zip_reader_file_stat(&m->zip, i, &st)) continue;
        m->index[normalizePath(st.m_filename)] = i;
    }
    return m;
}

// ---------------------------------------------------------------- Vfs
void Vfs::add(std::unique_ptr<Mount> m, const std::string& tag) {
    if (m) mounts_.push_back({std::move(m), tag});
}
void Vfs::addFront(std::unique_ptr<Mount> m, const std::string& tag) {
    if (m) mounts_.insert(mounts_.begin(), Entry{std::move(m), tag});
}
void Vfs::removeTag(const std::string& tag) {
    mounts_.erase(std::remove_if(mounts_.begin(), mounts_.end(), [&](const Entry& e) { return e.tag == tag; }), mounts_.end());
}

std::optional<Bytes> Vfs::read(const std::string& path) {
    std::string np = normalizePath(path);
    for (auto& e : mounts_) {
        if (!e.m->exists(np)) continue;
        auto b = e.m->read(np);
        if (b) return b;
    }
    return std::nullopt;
}

std::optional<std::string> Vfs::readText(const std::string& path) {
    auto b = read(path);
    if (!b) return std::nullopt;
    return std::string(b->begin(), b->end());
}

bool Vfs::exists(const std::string& path) {
    std::string np = normalizePath(path);
    for (auto& e : mounts_)
        if (e.m->exists(np)) return true;
    return false;
}

std::vector<std::string> Vfs::list(const std::string& dir, const std::string& ext) {
    std::vector<std::string> all;
    for (auto& e : mounts_) e.m->list(dir, ext, all);
    std::sort(all.begin(), all.end());
    all.erase(std::unique(all.begin(), all.end()), all.end());
    return all;
}

int Vfs::mountGameRoot(const std::string& root) {
    static const char* const names[] = {"update", "portal2_dlc3", "portal2_dlc2", "portal2_dlc1", "portal2", "platform"};
    fs::path r = pathFromUtf8(root);
    std::error_code ec;
    std::vector<std::pair<std::string, fs::path>> subdirs;  // lowercase name -> path
    for (fs::directory_iterator di(r, ec), end; !ec && di != end; di.increment(ec)) {
        std::error_code e2;
        if (di->is_directory(e2)) subdirs.emplace_back(lowerStr(pathToUtf8(di->path().filename())), di->path());
    }
    int count = 0;
    for (const char* n : names) {
        for (const auto& sd : subdirs) {
            if (sd.first != n) continue;
            auto dm = mountDirectory(pathToUtf8(sd.second));
            if (dm) { add(std::move(dm), std::string("dir:") + n); ++count; RF_LOG("vfs: mounted dir %s", pathToUtf8(sd.second).c_str()); }
            std::error_code e3;
            for (fs::directory_iterator di(sd.second, e3), end; !e3 && di != end; di.increment(e3)) {
                if (lowerStr(pathToUtf8(di->path().filename())) == "pak01_dir.vpk") {
                    auto vm = mountVpk(pathToUtf8(di->path()));
                    if (vm) { add(std::move(vm), std::string("vpk:") + n); ++count; RF_LOG("vfs: mounted vpk %s", pathToUtf8(di->path()).c_str()); }
                    break;
                }
            }
            break;
        }
    }
    return count;
}

} // namespace rf
