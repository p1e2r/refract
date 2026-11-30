// DMX reader (binary 1-5 + keyvalues2). Clean-room implementation from the public format description.
#include "formats/dmx.h"
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_map>

namespace rf::dmx {

const char* typeName(AttrType t) {
    static const char* n[] = {"unknown", "element", "int", "float", "bool", "string", "binary", "time", "color",
                              "vector2", "vector3", "vector4", "qangle", "quaternion", "matrix", "elementid"};
    unsigned i = (unsigned)t;
    return i < sizeof n / sizeof n[0] ? n[i] : "unknown";
}

int Attribute::components() const {
    switch (type) {
    case AttrType::Color: case AttrType::Vec4: case AttrType::Quat: return 4;
    case AttrType::Vec2: return 2;
    case AttrType::Vec3: case AttrType::QAngle: return 3;
    case AttrType::Matrix: return 16;
    default: return 1;
    }
}

size_t Attribute::count() const {
    size_t c = (size_t)components();
    switch (type) {
    case AttrType::Element: case AttrType::Int: case AttrType::Bool: case AttrType::Color: return ints.size() / c;
    case AttrType::String: return strings.size();
    case AttrType::Binary: case AttrType::ObjectId: return bytes.empty() ? 0 : 1;
    case AttrType::Unknown: return 0;
    default: return floats.size() / c;
    }
}

static bool ieq(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); i++)
        if (std::tolower((unsigned char)a[i]) != std::tolower((unsigned char)b[i])) return false;
    return true;
}

const Attribute* Element::find(const std::string& n) const {
    for (auto& a : attrs) if (a.name == n) return &a;
    for (auto& a : attrs) if (ieq(a.name, n)) return &a;
    return nullptr;
}

// ------------------------------------------------------------------------------------------- typed getters
int Document::getInt(const Element& e, const std::string& n, int def) const {
    const Attribute* a = e.find(n);
    if (!a || a->array) return def;
    if ((a->type == AttrType::Int || a->type == AttrType::Bool) && !a->ints.empty()) return a->ints[0];
    if ((a->type == AttrType::Float || a->type == AttrType::Time) && !a->floats.empty()) return (int)a->floats[0];
    return def;
}
float Document::getFloat(const Element& e, const std::string& n, float def) const {
    const Attribute* a = e.find(n);
    if (!a || a->array) return def;
    if ((a->type == AttrType::Float || a->type == AttrType::Time) && !a->floats.empty()) return a->floats[0];
    if ((a->type == AttrType::Int || a->type == AttrType::Bool) && !a->ints.empty()) return (float)a->ints[0];
    return def;
}
bool Document::getBool(const Element& e, const std::string& n, bool def) const {
    const Attribute* a = e.find(n);
    if (!a || a->array) return def;
    if ((a->type == AttrType::Int || a->type == AttrType::Bool) && !a->ints.empty()) return a->ints[0] != 0;
    if (a->type == AttrType::Float && !a->floats.empty()) return a->floats[0] != 0;
    return def;
}
std::string Document::getString(const Element& e, const std::string& n, const std::string& def) const {
    const Attribute* a = e.find(n);
    if (!a || a->array || a->type != AttrType::String || a->strings.empty()) return def;
    return a->strings[0];
}
bool Document::getVec(const Element& e, const std::string& n, float* out, int cnt) const {
    const Attribute* a = e.find(n);
    if (!a || a->array) return false;
    if (a->type == AttrType::Color) {
        if (a->ints.size() < 4) return false;
        for (int i = 0; i < cnt && i < 4; i++) out[i] = a->ints[i] / 255.f;
        return true;
    }
    if (a->type == AttrType::Float || a->type == AttrType::Int) {   // scalar broadcast
        float v = getFloat(e, n, 0);
        for (int i = 0; i < cnt; i++) out[i] = v;
        return true;
    }
    if (a->type < AttrType::Vec2 || a->type > AttrType::Matrix) return false;
    if ((int)a->floats.size() < cnt) return false;
    for (int i = 0; i < cnt; i++) out[i] = a->floats[i];
    return true;
}
bool Document::getColor(const Element& e, const std::string& n, uint8_t out[4]) const {
    const Attribute* a = e.find(n);
    if (!a || a->array || a->type != AttrType::Color || a->ints.size() < 4) return false;
    for (int i = 0; i < 4; i++) out[i] = (uint8_t)std::clamp(a->ints[i], 0, 255);
    return true;
}
const Element* Document::getElement(const Element& e, const std::string& n) const {
    const Attribute* a = e.find(n);
    if (!a || a->array || a->type != AttrType::Element || a->ints.empty()) return nullptr;
    return element(a->ints[0]);
}
std::vector<const Element*> Document::getElementArray(const Element& e, const std::string& n) const {
    std::vector<const Element*> r;
    const Attribute* a = e.find(n);
    if (!a || a->type != AttrType::Element) return r;
    for (int32_t i : a->ints) if (const Element* x = element(i)) r.push_back(x);
    return r;
}

// ------------------------------------------------------------------------------------------- binary
namespace {

struct Reader {
    const uint8_t* p; const uint8_t* end;
    bool ok = true;
    size_t left() const { return ok ? (size_t)(end - p) : 0; }
    bool need(size_t n) { if (!ok || (size_t)(end - p) < n) { ok = false; return false; } return true; }
    uint8_t u8() { if (!need(1)) return 0; return *p++; }
    uint16_t u16() { if (!need(2)) return 0; uint16_t v = (uint16_t)(p[0] | (p[1] << 8)); p += 2; return v; }
    int32_t i32() { if (!need(4)) return 0; uint32_t v = (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); p += 4; return (int32_t)v; }
    float f32() { int32_t i = i32(); float f; std::memcpy(&f, &i, 4); return f; }
    std::string cstr() {
        if (!ok) return {};
        const uint8_t* z = (const uint8_t*)std::memchr(p, 0, (size_t)(end - p));
        if (!z) { ok = false; return {}; }
        std::string s((const char*)p, (size_t)(z - p));
        p = z + 1;
        return s;
    }
    void raw(void* dst, size_t n) { if (n == 0 || !need(n)) return; std::memcpy(dst, p, n); p += n; }
};

struct Layout {
    bool nullAfterHeader = true;
    int dictCountBytes = 0;   // 0: no string dictionary
    int idxBytes = 2;
    bool elemNameIdx = false; // element names via the dictionary
    bool stringValIdx = false;// scalar string values via the dictionary
    bool timeType = true;     // type 7 = time (else object id)
};

struct BinParser {
    Layout L;
    Reader r;
    std::vector<std::string> dict;
    std::string err;

    bool fail(const char* what) { if (err.empty()) err = what; r.ok = false; return false; }
    bool dictStr(std::string& out) {
        uint32_t i = L.idxBytes == 4 ? (uint32_t)r.i32() : (uint32_t)r.u16();
        if (!r.ok) return fail("truncated string index");
        if (i >= dict.size()) {
            if (L.idxBytes == 4 && i == 0xFFFFFFFFu) { out.clear(); return true; }
            return fail("string index out of range");
        }
        out = dict[i];
        return true;
    }
    bool name(std::string& out, bool viaDict) {
        if (viaDict && L.dictCountBytes) return dictStr(out);
        out = r.cstr();
        return r.ok || fail("truncated string");
    }

    static int itemSize(AttrType t) {
        switch (t) {
        case AttrType::Element: case AttrType::Int: case AttrType::Float: case AttrType::Time: case AttrType::Color: return 4;
        case AttrType::Bool: return 1;
        case AttrType::Vec2: return 8;
        case AttrType::Vec3: case AttrType::QAngle: return 12;
        case AttrType::Vec4: case AttrType::Quat: case AttrType::ObjectId: return 16;
        case AttrType::Matrix: return 64;
        default: return 1;   // strings / binary: at least one byte
        }
    }

    bool value(Attribute& a, bool inArray) {
        switch (a.type) {
        case AttrType::Element: {
            int32_t i = r.i32();
            if (i == -2) { r.cstr(); i = -1; }   // external element given by ASCII GUID: not part of this file
            a.ints.push_back(i < -1 ? -1 : i);
            break;
        }
        case AttrType::Int: a.ints.push_back(r.i32()); break;
        case AttrType::Bool: a.ints.push_back(r.u8() ? 1 : 0); break;
        case AttrType::Float: a.floats.push_back(r.f32()); break;
        case AttrType::Time: a.floats.push_back(r.i32() / 10000.f); break;
        case AttrType::Color: for (int k = 0; k < 4; k++) a.ints.push_back(r.u8()); break;
        case AttrType::Vec2: case AttrType::Vec3: case AttrType::Vec4: case AttrType::QAngle: case AttrType::Quat: case AttrType::Matrix: {
            int n = a.components();
            for (int k = 0; k < n; k++) a.floats.push_back(r.f32());
            break;
        }
        case AttrType::String: {
            if (!inArray && L.stringValIdx) { std::string s; if (!dictStr(s)) return false; a.strings.push_back(std::move(s)); }
            else a.strings.push_back(r.cstr());
            break;
        }
        case AttrType::Binary: {
            int32_t n = r.i32();
            if (n < 0 || (size_t)n > r.left()) return fail("bad binary length");
            size_t o = a.bytes.size(); a.bytes.resize(o + (size_t)n);
            r.raw(a.bytes.data() + o, (size_t)n);
            break;
        }
        case AttrType::ObjectId: { size_t o = a.bytes.size(); a.bytes.resize(o + 16); r.raw(a.bytes.data() + o, 16); break; }
        default: return fail("unknown attribute type");
        }
        return r.ok || fail("truncated attribute value");
    }

    bool run(const uint8_t* body, const uint8_t* end, Document& doc) {
        r = Reader{body, end};
        if (L.nullAfterHeader) { if (r.u8() != 0) return fail("missing header terminator"); }
        if (L.dictCountBytes) {
            int32_t n = L.dictCountBytes == 4 ? r.i32() : (int32_t)r.u16();
            if (!r.ok || n < 0 || (size_t)n > r.left()) return fail("bad string dictionary count");
            dict.reserve((size_t)n);
            for (int32_t i = 0; i < n; i++) { dict.push_back(r.cstr()); if (!r.ok) return fail("truncated string dictionary"); }
        }
        int32_t ne = r.i32();
        if (!r.ok || ne < 0 || (size_t)ne > r.left() / 17 + 1) return fail("bad element count");
        doc.elements.resize((size_t)ne);
        for (auto& e : doc.elements) {
            if (!name(e.type, true) || !name(e.name, L.elemNameIdx)) return false;
            r.raw(e.guid, 16);
            if (!r.ok) return fail("truncated element header");
        }
        for (auto& e : doc.elements) {
            int32_t na = r.i32();
            if (!r.ok || na < 0 || (size_t)na > r.left() / 2) return fail("bad attribute count");
            e.attrs.resize((size_t)na);
            for (auto& a : e.attrs) {
                if (!name(a.name, true)) return false;
                int t = r.u8();
                if (!r.ok) return fail("truncated attribute header");
                if (t < 1 || t > 28) return fail("unknown attribute type");
                a.array = t > 14;
                int base = a.array ? t - 14 : t;
                a.type = base == 7 ? (L.timeType ? AttrType::Time : AttrType::ObjectId) : (AttrType)base;
                if (a.array) {
                    int32_t n = r.i32();
                    if (!r.ok || n < 0 || (size_t)n > r.left() / (size_t)itemSize(a.type)) return fail("bad array count");
                    for (int32_t k = 0; k < n; k++) if (!value(a, true)) return false;
                } else if (!value(a, false)) return false;
            }
        }
        // element references must point into the file
        for (auto& e : doc.elements)
            for (auto& a : e.attrs)
                if (a.type == AttrType::Element)
                    for (int32_t i : a.ints) if (i >= ne) return fail("element reference out of range");
        return true;
    }
};

bool parseBinary(const uint8_t* body, const uint8_t* end, int ver, Document& out, std::string& err) {
    // Documented layout first, then tolerant variants (exporters differ in small details); prefer one
    // that consumes the whole file.
    Layout d;
    d.dictCountBytes = ver >= 4 ? 4 : ver >= 2 ? 2 : 0;
    d.idxBytes = ver >= 5 ? 4 : 2;
    d.elemNameIdx = ver >= 4;
    d.stringValIdx = ver >= 4;
    d.timeType = ver >= 3;
    std::vector<Layout> tries{d};
    auto add = [&](Layout l) { tries.push_back(l); };
    { Layout l = d; l.nullAfterHeader = false; add(l); }
    if (ver >= 2) {
        Layout l = d; l.dictCountBytes = d.dictCountBytes == 4 ? 2 : 4; add(l); l.nullAfterHeader = false; add(l);
    }
    if (ver >= 4) {
        Layout l = d; l.elemNameIdx = false; add(l);
        l = d; l.idxBytes = d.idxBytes == 4 ? 2 : 4; add(l);
    }
    std::string firstErr;
    Document partial; bool havePartial = false;
    for (const Layout& l : tries) {
        BinParser p; p.L = l;
        Document doc = out;
        if (p.run(body, end, doc)) {
            if (p.r.p == end || (end - p.r.p) <= 1) { out = std::move(doc); return true; }
            if (!havePartial) { partial = std::move(doc); havePartial = true; }
        } else if (firstErr.empty()) firstErr = p.err;
    }
    if (havePartial) { out = std::move(partial); return true; }
    err = "binary dmx: " + (firstErr.empty() ? std::string("parse failed") : firstErr);
    return false;
}

// ------------------------------------------------------------------------------------------- keyvalues2 text
struct Tok { enum K { Str, LBrace, RBrace, LBrack, RBrack, Comma, End } k; std::string s; };

struct KV2 {
    const char* p; const char* end;
    std::string err;
    Document* doc = nullptr;
    struct Ref { size_t elem, attr, item; std::string guid; };
    std::vector<Ref> refs;
    std::unordered_map<std::string, int> byGuid;
    bool peeked = false; Tok pk;
    int depth = 0;

    Tok lex() {
        for (;;) {
            while (p < end && (std::isspace((unsigned char)*p) || *p == 0)) p++;
            if (p + 1 < end && p[0] == '/' && p[1] == '/') { while (p < end && *p != '\n') p++; continue; }
            if (p + 3 < end && std::memcmp(p, "<!--", 4) == 0) {
                const char* q = p; while (q + 2 < end && std::memcmp(q, "-->", 3) != 0) q++;
                p = q + 2 < end ? q + 3 : end; continue;
            }
            break;
        }
        if (p >= end) return {Tok::End, {}};
        char c = *p;
        if (c == '{') { p++; return {Tok::LBrace, {}}; }
        if (c == '}') { p++; return {Tok::RBrace, {}}; }
        if (c == '[') { p++; return {Tok::LBrack, {}}; }
        if (c == ']') { p++; return {Tok::RBrack, {}}; }
        if (c == ',') { p++; return {Tok::Comma, {}}; }
        std::string s;
        if (c == '"') {
            p++;
            while (p < end && *p != '"') {
                if (*p == '\\' && p + 1 < end) {
                    p++;
                    char e = *p++;
                    s += e == 'n' ? '\n' : e == 't' ? '\t' : e;
                } else s += *p++;
            }
            if (p >= end) { err = "unterminated string"; return {Tok::End, {}}; }
            p++;
            return {Tok::Str, s};
        }
        while (p < end && *p != 0 && !std::isspace((unsigned char)*p) && !std::memchr("{}[],\"", *p, 6)) s += *p++;
        return {Tok::Str, s};
    }
    Tok next() { if (peeked) { peeked = false; return pk; } return lex(); }
    Tok& peek() { if (!peeked) { pk = lex(); peeked = true; } return pk; }
    bool fail(const std::string& m) { if (err.empty()) err = m; return false; }

    static bool parseGuid(const std::string& s, uint8_t out[16]) {
        int n = 0; int hi = -1;
        for (char c : s) {
            int v = std::isdigit((unsigned char)c) ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
            if (v < 0) continue;
            if (hi < 0) hi = v; else { if (n < 16) out[n++] = (uint8_t)(hi * 16 + v); hi = -1; }
        }
        return n == 16;
    }

    static bool typeFromName(std::string t, AttrType& at, bool& arr) {
        arr = false;
        if (t.size() > 6 && t.ends_with("_array")) { arr = true; t.resize(t.size() - 6); }
        static const std::pair<const char*, AttrType> M[] = {
            {"element", AttrType::Element}, {"int", AttrType::Int}, {"float", AttrType::Float}, {"bool", AttrType::Bool},
            {"string", AttrType::String}, {"binary", AttrType::Binary}, {"time", AttrType::Time}, {"color", AttrType::Color},
            {"vector2", AttrType::Vec2}, {"vector3", AttrType::Vec3}, {"vector4", AttrType::Vec4}, {"qangle", AttrType::QAngle},
            {"quaternion", AttrType::Quat}, {"matrix", AttrType::Matrix}, {"elementid", AttrType::ObjectId}};
        for (auto& [n, v] : M) if (t == n) { at = v; return true; }
        return false;
    }

    bool scalar(Attribute& a, const std::string& s) {
        auto nums = [&](int n, bool asInt) {
            const char* q = s.c_str();
            for (int i = 0; i < n; i++) {
                char* e = nullptr;
                double v = std::strtod(q, &e);
                if (e == q) v = 0; else q = e;
                if (asInt) a.ints.push_back((int32_t)v); else a.floats.push_back((float)v);
            }
        };
        switch (a.type) {
        case AttrType::Int: a.ints.push_back((int32_t)std::strtol(s.c_str(), nullptr, 10)); break;
        case AttrType::Bool: a.ints.push_back(std::atoi(s.c_str()) != 0 || s == "true" ? 1 : 0); break;
        case AttrType::Float: case AttrType::Time: a.floats.push_back((float)std::strtod(s.c_str(), nullptr)); break;
        case AttrType::Color: nums(4, true); break;
        case AttrType::String: a.strings.push_back(s); break;
        case AttrType::Binary: {
            int hi = -1;
            for (char c : s) {
                int v = std::isxdigit((unsigned char)c) ? (std::isdigit((unsigned char)c) ? c - '0' : (std::tolower((unsigned char)c) - 'a' + 10)) : -1;
                if (v < 0) continue;
                if (hi < 0) hi = v; else { a.bytes.push_back((uint8_t)(hi * 16 + v)); hi = -1; }
            }
            break;
        }
        case AttrType::ObjectId: { uint8_t g[16] = {}; parseGuid(s, g); a.bytes.insert(a.bytes.end(), g, g + 16); break; }
        default: nums(a.components(), false); break;
        }
        return true;
    }

    // Parses "{ ... }" after the element type string; returns the element index.
    bool element(const std::string& type, int& index) {
        if (++depth > 256) return fail("elements nested too deeply");
        if (next().k != Tok::LBrace) return fail("expected '{'");
        index = (int)doc->elements.size();
        doc->elements.emplace_back();
        doc->elements[(size_t)index].type = type;
        for (;;) {
            Tok n = next();
            if (n.k == Tok::RBrace) break;
            if (n.k != Tok::Str) return fail("expected attribute name");
            Tok t = next();
            if (t.k != Tok::Str) return fail("expected attribute type");
            if (n.s == "id" && t.s == "elementid") {
                Tok v = next(); if (v.k != Tok::Str) return fail("expected element id");
                parseGuid(v.s, doc->elements[(size_t)index].guid);
                byGuid[v.s] = index;
                continue;
            }
            Attribute a; a.name = n.s;
            if (peek().k == Tok::LBrace) {   // inline element value: "name" "DmeType" { ... }
                int child;
                if (!element(t.s, child)) return false;
                a.type = AttrType::Element; a.ints.push_back(child);
            } else {
                if (!typeFromName(t.s, a.type, a.array)) return fail("unknown attribute type " + t.s);
                if (a.array) {
                    if (next().k != Tok::LBrack) return fail("expected '['");
                    for (;;) {
                        Tok v = next();
                        if (v.k == Tok::RBrack) break;
                        if (v.k == Tok::Comma) continue;
                        if (v.k != Tok::Str) return fail("bad array item");
                        if (a.type == AttrType::Element) {
                            if (peek().k == Tok::LBrace) { int child; if (!element(v.s, child)) return false; a.ints.push_back(child); }
                            else {
                                Tok g = next(); if (g.k != Tok::Str) return fail("expected element reference");
                                refs.push_back({(size_t)index, doc->elements[(size_t)index].attrs.size(), a.ints.size(), g.s});
                                a.ints.push_back(-1);
                            }
                        } else scalar(a, v.s);
                    }
                } else {
                    Tok v = next(); if (v.k != Tok::Str) return fail("expected value");
                    if (a.type == AttrType::Element) {
                        refs.push_back({(size_t)index, doc->elements[(size_t)index].attrs.size(), 0, v.s});
                        a.ints.push_back(-1);
                    } else scalar(a, v.s);
                }
            }
            doc->elements[(size_t)index].attrs.push_back(std::move(a));
        }
        Element& e = doc->elements[(size_t)index];
        for (auto& a : e.attrs) if (a.name == "name" && a.type == AttrType::String && !a.strings.empty()) e.name = a.strings[0];
        depth--;
        return true;
    }

    bool run(const char* b, const char* e, Document& d) {
        p = b; end = e; doc = &d;
        for (;;) {
            Tok t = next();
            if (t.k == Tok::End) break;
            if (t.k != Tok::Str) return fail("expected element type");
            int idx;
            if (!element(t.s, idx)) return false;
        }
        if (!err.empty()) return false;
        for (auto& r : refs) {
            auto it = byGuid.find(r.guid);
            if (it != byGuid.end()) d.elements[r.elem].attrs[r.attr].ints[r.item] = it->second;
        }
        return !d.elements.empty() || fail("no elements");
    }
};

} // namespace

bool parse(const uint8_t* data, size_t size, Document& out, std::string& err) {
    out = Document{};
    if (!data || size < 8) { err = "dmx: file too small"; return false; }
    // header comment: <!-- dmx encoding <enc> <ver> format <fmt> <ver> -->
    size_t lim = std::min<size_t>(size, 512);
    std::string head((const char*)data, lim);
    size_t open = head.find("<!--");
    size_t close = head.find("-->");
    if (open == std::string::npos || close == std::string::npos || close < open) { err = "dmx: missing header"; return false; }
    char enc[64] = {}, fmt[64] = {};
    int ev = 0, fv = 0;
    std::string inner = head.substr(open + 4, close - open - 4);
    if (std::sscanf(inner.c_str(), " dmx encoding %63s %d format %63s %d", enc, &ev, fmt, &fv) != 4) {
        if (inner.find("binary_v2") != std::string::npos) { std::strcpy(enc, "binary"); ev = 1; std::strcpy(fmt, "dmx"); }
        else { err = "dmx: unrecognized header"; return false; }
    }
    out.encoding = enc; out.encodingVersion = ev; out.format = fmt; out.formatVersion = fv;
    size_t bodyOff = close + 3;
    while (bodyOff < size && (data[bodyOff] == '\r' || data[bodyOff] == '\n')) bodyOff++;
    if (out.encoding == "binary") {
        if (ev < 1 || ev > 5) { err = "dmx: unsupported binary encoding version " + std::to_string(ev); return false; }
        return parseBinary(data + bodyOff, data + size, ev, out, err);
    }
    if (out.encoding == "keyvalues2" || out.encoding == "keyvalues2_flat") {
        KV2 k;
        if (!k.run((const char*)data + bodyOff, (const char*)data + size, out)) { err = "kv2 dmx: " + k.err; return false; }
        return true;
    }
    err = "dmx: unsupported encoding " + out.encoding;
    return false;
}

} // namespace rf::dmx
