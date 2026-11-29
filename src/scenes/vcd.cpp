// Choreographed scene (VCD) parsing - clean-room implementation, MIT.
#include "scenes/vcd.h"
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>

namespace rf {

static const char* kTypeNames[] = {"unspecified", "section", "expression", "lookat", "moveto", "speak", "gesture",
                                   "sequence", "face", "firetrigger", "flexanimation", "subscene", "loop", "interrupt",
                                   "stoppoint", "permitresponses", "generic", "camera", "script"};
static_assert(sizeof(kTypeNames) / sizeof(kTypeNames[0]) == (size_t)SceneEventType::Count);

const char* sceneEventTypeName(SceneEventType t) {
    return (size_t)t < (size_t)SceneEventType::Count ? kTypeNames[(size_t)t] : "unknown";
}
SceneEventType sceneEventTypeFromName(const std::string& n) {
    for (size_t i = 0; i < (size_t)SceneEventType::Count; i++)
        if (n == kTypeNames[i]) return (SceneEventType)i;
    return SceneEventType::Unspecified;
}

float Scene::duration() const {
    float d = 0;
    auto acc = [&](const SceneEvent& e) {
        if (!e.active()) return;
        d = std::max(d, std::max(e.start, e.end));
    };
    for (auto& e : events) acc(e);
    for (auto& a : actors) {
        if (!a.active) continue;
        for (auto& c : a.channels) {
            if (!c.active) continue;
            for (auto& e : c.events) acc(e);
        }
    }
    return d;
}

std::vector<Scene::Ref> Scene::flatten() const {
    static const std::string none;
    std::vector<Ref> r;
    for (auto& e : events) if (e.active()) r.push_back({&e, &none});
    for (auto& a : actors) {
        if (!a.active) continue;
        for (auto& c : a.channels) {
            if (!c.active) continue;
            for (auto& e : c.events) if (e.active()) r.push_back({&e, &a.name});
        }
    }
    std::stable_sort(r.begin(), r.end(), [](const Ref& a, const Ref& b) { return a.ev->start < b.ev->start; });
    return r;
}

// ---------------------------------------------------------------- binary
namespace {
struct Reader {
    const uint8_t* p; size_t n, pos = 0; bool bad = false;
    bool need(size_t k) { if (bad || pos + k > n) { bad = true; return false; } return true; }
    uint8_t u8() { if (!need(1)) return 0; return p[pos++]; }
    int16_t i16() { if (!need(2)) return 0; int16_t v; std::memcpy(&v, p + pos, 2); pos += 2; return v; }
    uint16_t u16() { return (uint16_t)i16(); }
    int32_t i32() { if (!need(4)) return 0; int32_t v; std::memcpy(&v, p + pos, 4); pos += 4; return v; }
    float f32() { if (!need(4)) return 0; float v; std::memcpy(&v, p + pos, 4); pos += 4; return v; }
    void skip(size_t k) { if (need(k)) pos += k; }
};

void skipRamp(Reader& r) {
    // { u8 count; count * (float time, u8 value*255) }
    int c = r.u8();
    r.skip((size_t)c * 5);
}

bool readEvent(Reader& r, const std::function<std::string(int)>& str, SceneEvent& e) {
    auto S = [&](int16_t i) { return i < 0 ? std::string() : str(i); };
    uint8_t type = r.u8();
    e.type = type < (uint8_t)SceneEventType::Count ? (SceneEventType)type : SceneEventType::Unspecified;
    e.name = S(r.i16());
    e.start = r.f32();
    e.end = r.f32();
    e.param = S(r.i16());
    e.param2 = S(r.i16());
    e.param3 = S(r.i16());
    skipRamp(r);
    e.flags = r.u8();
    e.distanceToTarget = r.f32();
    int nrel = r.u8();
    for (int i = 0; i < nrel && !r.bad; i++) { SceneTag t; t.name = S(r.i16()); t.value = r.u8() / 255.f; e.relativeTags.push_back(t); }
    int ntim = r.u8();
    for (int i = 0; i < ntim && !r.bad; i++) {
        SceneTag t; t.name = S(r.i16()); t.value = r.u8() / 255.f; t.locked = r.u8() != 0; e.timingTags.push_back(t);
    }
    for (int k = 0; k < 2 && !r.bad; k++) {   // absolute tags: playback, original
        int na = r.u8();
        r.skip((size_t)na * 4);                // i16 name, u16 value
    }
    if (e.type == SceneEventType::Gesture) e.gestureDuration = r.f32();
    if (r.u8()) { e.tagName = S(r.i16()); e.tagWav = S(r.i16()); }
    // flex animation tracks
    int ntracks = r.u8();
    for (int t = 0; t < ntracks && !r.bad; t++) {
        r.i16();                 // name
        uint8_t tflags = r.u8();
        r.f32(); r.f32();        // min, max
        int ns = r.u16();
        r.skip((size_t)ns * 7);  // float time, u8 value, u16 curve type
        if (tflags & 2) { int ns2 = r.u16(); r.skip((size_t)ns2 * 7); }   // combo (left/right) samples
    }
    if (e.type == SceneEventType::Loop) { int8_t lc = (int8_t)r.u8(); e.loopCount = lc; }
    if (e.type == SceneEventType::Speak) {
        uint8_t ct = r.u8();
        e.ccType = ct <= 2 ? (CaptionType)ct : CaptionType::Master;
        e.ccToken = S(r.i16());
        uint8_t f = r.u8();
        e.ccCombined = f & 1; e.ccGender = f & 2; e.ccNoAttenuate = f & 4;
    }
    return !r.bad;
}
} // namespace

bool parseBinaryVcd(const uint8_t* data, size_t len, const std::function<std::string(int)>& str, Scene& out,
                    std::string* err) {
    auto fail = [&](const char* m) { if (err) *err = m; return false; };
    if (!data || len < 9 || std::memcmp(data, "bvcd", 4) != 0) return fail("not a bvcd blob");
    Reader r{data, len};
    r.pos = 4;
    out.binaryVersion = r.u8();
    out.textCrc = (uint32_t)r.i32();
    auto S = [&](int16_t i) { return i < 0 ? std::string() : str(i); };
    int nev = r.u8();
    for (int i = 0; i < nev && !r.bad; i++) {
        SceneEvent e;
        if (!readEvent(r, str, e)) return fail("truncated scene event");
        out.events.push_back(std::move(e));
    }
    int nact = r.u8();
    for (int a = 0; a < nact && !r.bad; a++) {
        SceneActor act;
        act.name = S(r.i16());
        int nch = r.u8();
        for (int c = 0; c < nch && !r.bad; c++) {
            SceneChannel ch;
            ch.name = S(r.i16());
            int ne = r.u8();
            for (int i = 0; i < ne && !r.bad; i++) {
                SceneEvent e;
                if (!readEvent(r, str, e)) return fail("truncated channel event");
                ch.events.push_back(std::move(e));
            }
            ch.active = r.u8() != 0;
            act.channels.push_back(std::move(ch));
        }
        act.active = r.u8() != 0;
        out.actors.push_back(std::move(act));
    }
    skipRamp(r);                              // scene ramp
    out.ignorePhonemes = r.u8() != 0;
    if (r.bad) return fail("truncated bvcd");
    return true;
}

// ---------------------------------------------------------------- text
namespace {
struct Tok { std::string s; int line; bool quoted; };

std::vector<Tok> tokenize(const std::string& t) {
    std::vector<Tok> out;
    int line = 1;
    size_t i = 0, n = t.size();
    while (i < n) {
        char c = t[i];
        if (c == '\n') { line++; i++; continue; }
        if (std::isspace((unsigned char)c)) { i++; continue; }
        if (c == '/' && i + 1 < n && t[i + 1] == '/') { while (i < n && t[i] != '\n') i++; continue; }
        if (c == '{' || c == '}') { out.push_back({std::string(1, c), line, false}); i++; continue; }
        if (c == '"') {
            std::string s; i++;
            while (i < n && t[i] != '"') { if (t[i] == '\n') line++; s += t[i++]; }
            i++;
            out.push_back({s, line, true});
            continue;
        }
        std::string s;
        while (i < n && !std::isspace((unsigned char)t[i]) && t[i] != '{' && t[i] != '}' && t[i] != '"') s += t[i++];
        out.push_back({s, line, false});
    }
    return out;
}

std::string lower(std::string s) { for (char& c : s) c = (char)std::tolower((unsigned char)c); return s; }

struct TextParser {
    std::vector<Tok> t; size_t i = 0;
    bool more() const { return i < t.size(); }
    bool isBrace(size_t k, char c) const { return k < t.size() && !t[k].quoted && t[k].s.size() == 1 && t[k].s[0] == c; }
    // Values on the same line as the key (stops at a brace).
    std::vector<std::string> lineValues(int line) {
        std::vector<std::string> v;
        while (more() && t[i].line == line && !isBrace(i, '{') && !isBrace(i, '}')) v.push_back(t[i++].s);
        return v;
    }
    void skipBlock() {   // at '{'
        if (!isBrace(i, '{')) return;
        int depth = 0;
        while (more()) {
            if (isBrace(i, '{')) depth++;
            else if (isBrace(i, '}')) { depth--; if (depth == 0) { i++; return; } }
            i++;
        }
    }
    void readTags(std::vector<SceneTag>& out, bool timing) {   // { "name" value [locked] ... }
        if (!isBrace(i, '{')) return;
        i++;
        while (more() && !isBrace(i, '}')) {
            int line = t[i].line;
            auto v = lineValues(line);
            if (v.empty()) { if (isBrace(i, '{')) skipBlock(); else i++; continue; }
            SceneTag tag; tag.name = v[0];
            if (v.size() > 1) tag.value = (float)std::atof(v[1].c_str());
            if (timing && v.size() > 2) tag.locked = v[2] != "0";
            out.push_back(tag);
        }
        if (more()) i++;
    }
    void readEventBody(SceneEvent& e) {   // at '{'
        if (!isBrace(i, '{')) return;
        i++;
        while (more() && !isBrace(i, '}')) {
            if (isBrace(i, '{')) { skipBlock(); continue; }
            int line = t[i].line;
            std::string key = lower(t[i++].s);
            auto v = lineValues(line);
            auto f = [&](size_t k, float d) { return k < v.size() ? (float)std::atof(v[k].c_str()) : d; };
            auto s = [&](size_t k) { return k < v.size() ? v[k] : std::string(); };
            if (key == "time") { e.start = f(0, 0); e.end = f(1, -1); }
            else if (key == "param") e.param = s(0);
            else if (key == "param2") e.param2 = s(0);
            else if (key == "param3") e.param3 = s(0);
            else if (key == "loopcount") e.loopCount = (int)f(0, -1);
            else if (key == "resumecondition") e.flags |= SceneFlag::ResumeCondition;
            else if (key == "lockbodyfacing") e.flags |= SceneFlag::LockBodyFacing;
            else if (key == "fixedlength") e.flags |= SceneFlag::FixedLength;
            else if (key == "forceshortmovement") e.flags |= SceneFlag::ForceShortMovement;
            else if (key == "playoverscript") e.flags |= SceneFlag::PlayOverScript;
            else if (key == "active") { if (s(0) == "0") e.flags &= ~SceneFlag::Active; }
            else if (key == "distancetotarget") e.distanceToTarget = f(0, 0);
            else if (key == "sequenceduration") e.gestureDuration = f(0, 0);
            else if (key == "cctype") {
                std::string c = lower(s(0));
                e.ccType = c == "cc_slave" ? CaptionType::Slave : c == "cc_disabled" ? CaptionType::Disabled : CaptionType::Master;
            } else if (key == "cctoken") e.ccToken = s(0);
            else if (key == "cc_usingcombinedfile") e.ccCombined = true;
            else if (key == "cc_combinedusesgender") e.ccGender = true;
            else if (key == "cc_noattenuate") e.ccNoAttenuate = true;
            else if (key == "tags") { readTags(e.relativeTags, false); continue; }
            else if (key == "flextimingtags") { readTags(e.timingTags, true); continue; }
            else if (key == "synctofollowinggesture" || key == "tagname" || key == "tagwavname") {
                if (key == "tagname") e.tagName = s(0);
                if (key == "tagwavname") e.tagWav = s(0);
            }
            if (isBrace(i, '{')) skipBlock();   // event_ramp, flexanimations, absolutetags ...
        }
        if (more()) i++;
    }
    bool readEvent(int line, SceneEvent& e) {   // after "event": type "name" {
        auto v = lineValues(line);
        if (v.empty()) return false;
        e.type = sceneEventTypeFromName(lower(v[0]));
        if (v.size() > 1) e.name = v[1];
        readEventBody(e);
        return true;
    }
    void readChannel(SceneChannel& ch) {
        if (!isBrace(i, '{')) return;
        i++;
        while (more() && !isBrace(i, '}')) {
            if (isBrace(i, '{')) { skipBlock(); continue; }
            int line = t[i].line;
            std::string key = lower(t[i++].s);
            if (key == "event") { SceneEvent e; if (readEvent(line, e)) ch.events.push_back(std::move(e)); continue; }
            auto v = lineValues(line);
            if (key == "active" && !v.empty() && v[0] == "0") ch.active = false;
            if (isBrace(i, '{')) skipBlock();
        }
        if (more()) i++;
    }
    void readActor(SceneActor& a) {
        if (!isBrace(i, '{')) return;
        i++;
        while (more() && !isBrace(i, '}')) {
            if (isBrace(i, '{')) { skipBlock(); continue; }
            int line = t[i].line;
            std::string key = lower(t[i++].s);
            auto v = lineValues(line);
            if (key == "channel") {
                SceneChannel ch; if (!v.empty()) ch.name = v[0];
                readChannel(ch);
                a.channels.push_back(std::move(ch));
                continue;
            }
            if (key == "active" && !v.empty() && v[0] == "0") a.active = false;
            if (isBrace(i, '{')) skipBlock();
        }
        if (more()) i++;
    }
};
} // namespace

bool parseTextVcd(const std::string& text, Scene& out, std::string* err) {
    TextParser p; p.t = tokenize(text);
    bool any = false;
    while (p.more()) {
        if (p.isBrace(p.i, '{')) { p.skipBlock(); continue; }
        if (p.isBrace(p.i, '}')) { p.i++; continue; }
        int line = p.t[p.i].line;
        std::string key = lower(p.t[p.i++].s);
        if (key == "event") {
            SceneEvent e;
            if (p.readEvent(line, e)) { out.events.push_back(std::move(e)); any = true; }
            continue;
        }
        auto v = p.lineValues(line);
        if (key == "actor") {
            SceneActor a; if (!v.empty()) a.name = v[0];
            p.readActor(a);
            out.actors.push_back(std::move(a));
            any = true;
            continue;
        }
        if (key == "ignorephonemes") out.ignorePhonemes = true;
        if (p.isBrace(p.i, '{')) p.skipBlock();   // scalesettings, scene_ramp, ...
    }
    if (!any && err) *err = "no actors or events in text vcd";
    return any;
}

} // namespace rf
