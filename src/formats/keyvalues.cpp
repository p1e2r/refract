// Clean-room KeyValues text parser. MIT licensed.
#include "formats/keyvalues.h"

#include <cctype>
#include <cstdlib>

namespace rf {
namespace {

std::string lower(std::string s) {
    for (auto& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

enum class Tok { End, Open, Close, Str, Cond };

struct Lexer {
    const std::string& s;
    size_t i = 0;
    std::string text;      // payload for Str / Cond
    bool quoted = false;

    explicit Lexer(const std::string& src) : s(src) {
        if (s.size() >= 3 && (unsigned char)s[0] == 0xEF && (unsigned char)s[1] == 0xBB && (unsigned char)s[2] == 0xBF) i = 3;
    }

    void skipWs() {
        for (;;) {
            while (i < s.size() && (std::isspace((unsigned char)s[i]) || s[i] == '\0')) ++i;
            if (i + 1 < s.size() && s[i] == '/' && s[i + 1] == '/') {
                while (i < s.size() && s[i] != '\n') ++i;
                continue;
            }
            break;
        }
    }

    Tok next() {
        text.clear();
        quoted = false;
        skipWs();
        if (i >= s.size()) return Tok::End;
        char c = s[i];
        if (c == '{') { ++i; return Tok::Open; }
        if (c == '}') { ++i; return Tok::Close; }
        if (c == '"') {
            quoted = true;
            ++i;
            while (i < s.size() && s[i] != '"') {
                if (s[i] == '\\' && i + 1 < s.size()) {
                    char n = s[i + 1];
                    if (n == '"') { text += '"'; i += 2; continue; }
                    if (n == '\\') { text += '\\'; i += 2; continue; }
                    if (n == 'n') { text += '\n'; i += 2; continue; }
                    if (n == 't') { text += '\t'; i += 2; continue; }
                }
                text += s[i++];
            }
            if (i < s.size()) ++i;  // closing quote (absent if unterminated)
            return Tok::Str;
        }
        size_t st = i;
        while (i < s.size() && !std::isspace((unsigned char)s[i]) && s[i] != '"' && s[i] != '{' && s[i] != '}' && s[i] != '\0') ++i;
        if (i == st) { ++i; return next(); }  // defensive, should not happen
        text = s.substr(st, i - st);
        if (text.size() >= 2 && text.front() == '[' && text.back() == ']') {
            text = text.substr(1, text.size() - 2);
            return Tok::Cond;
        }
        return Tok::Str;
    }
};

bool condAtom(std::string a) {
    bool neg = false;
    size_t p = 0;
    while (p < a.size() && (a[p] == '!' || std::isspace((unsigned char)a[p]))) { if (a[p] == '!') neg = !neg; ++p; }
    std::string n = lower(a.substr(p));
    if (!n.empty() && n[0] == '$') n.erase(0, 1);
    bool v = (n == "win32" || n == "windows" || n == "pc" || n == "win64");
    return neg ? !v : v;
}

bool evalCond(const std::string& c) {
    // || of && groups
    size_t pos = 0;
    bool any = false;
    while (pos <= c.size()) {
        size_t e = c.find("||", pos);
        std::string grp = c.substr(pos, e == std::string::npos ? std::string::npos : e - pos);
        bool all = true;
        size_t q = 0;
        while (q <= grp.size()) {
            size_t e2 = grp.find("&&", q);
            if (!condAtom(grp.substr(q, e2 == std::string::npos ? std::string::npos : e2 - q))) all = false;
            if (e2 == std::string::npos) break;
            q = e2 + 2;
        }
        if (all) any = true;
        if (e == std::string::npos) break;
        pos = e + 2;
    }
    return any;
}

struct Parser {
    Lexer lx;
    bool havePeek = false;
    Tok peekTok = Tok::End;
    std::string peekText;
    bool peekQuoted = false;

    explicit Parser(const std::string& s) : lx(s) {}

    Tok peek() {
        if (!havePeek) {
            peekTok = lx.next();
            peekText = lx.text;
            peekQuoted = lx.quoted;
            havePeek = true;
        }
        return peekTok;
    }
    Tok take(std::string& text, bool* q = nullptr) {
        Tok t = peek();
        text = peekText;
        if (q) *q = peekQuoted;
        havePeek = false;
        return t;
    }

    // Consumes an optional condition; returns whether the entry is kept.
    bool optCond() {
        bool keep = true;
        while (peek() == Tok::Cond) {
            std::string c;
            take(c);
            if (!evalCond(c)) keep = false;
        }
        return keep;
    }

    void parseBlock(std::vector<KV>& out, int depth, bool top) {
        for (;;) {
            Tok t = peek();
            std::string key;
            if (t == Tok::End) return;
            if (t == Tok::Close) {
                take(key);
                if (top) continue;  // stray '}' at top level
                return;
            }
            if (t == Tok::Open) {  // anonymous block: parse and discard (or nest if depth allows)
                take(key);
                std::vector<KV> dummy;
                if (depth < 128) parseBlock(dummy, depth + 1, false);
                continue;
            }
            if (t == Tok::Cond) { take(key); continue; }

            take(key);
            std::string lk = lower(key);
            if (lk == "#include" || lk == "#base") {
                if (peek() == Tok::Str) { std::string d; take(d); }
                continue;
            }

            bool keep = optCond();
            KV kv;
            kv.key = key;
            Tok n = peek();
            if (n == Tok::Open) {
                take(key);
                kv.isBlock = true;
                if (depth < 128) parseBlock(kv.children, depth + 1, false);
                else { std::vector<KV> d; /* too deep: skip by consuming to matching close */ int lvl = 1; std::string tx;
                       while (lvl > 0) { Tok x = take(tx); if (x == Tok::End) break; if (x == Tok::Open) ++lvl; else if (x == Tok::Close) --lvl; } }
                if (!optCond()) keep = false;
            } else if (n == Tok::Str) {
                std::string v;
                take(v);
                kv.value = v;
                if (!optCond()) keep = false;
                if (peek() == Tok::Open) {  // "key" "value" { ... }: treat as block, keep stray value
                    take(v);
                    kv.isBlock = true;
                    if (depth < 128) parseBlock(kv.children, depth + 1, false);
                    if (!optCond()) keep = false;
                }
            }
            // else: key with no value (Close/End next) -> empty value
            if (keep) out.push_back(std::move(kv));
        }
    }
};

} // namespace

const KV* KV::find(const std::string& k) const {
    std::string lk = lower(k);
    for (const auto& c : children)
        if (lower(c.key) == lk) return &c;
    return nullptr;
}

std::string KV::get(const std::string& k, const std::string& def) const {
    const KV* c = find(k);
    return c ? c->value : def;
}

float KV::getFloat(const std::string& k, float def) const {
    const KV* c = find(k);
    if (!c || c->value.empty()) return def;
    char* end = nullptr;
    float v = std::strtof(c->value.c_str(), &end);
    return end == c->value.c_str() ? def : v;
}

int KV::getInt(const std::string& k, int def) const {
    const KV* c = find(k);
    if (!c || c->value.empty()) return def;
    char* end = nullptr;
    double v = std::strtod(c->value.c_str(), &end);
    if (end == c->value.c_str()) return def;
    if (v > 2147483647.0) return 2147483647;
    if (v < -2147483648.0) return (-2147483647 - 1);
    return (int)v;
}

KV parseKeyValues(const std::string& text) {
    KV root;
    root.isBlock = true;
    Parser p(text);
    p.parseBlock(root.children, 0, true);
    return root;
}

} // namespace rf
