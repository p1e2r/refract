// Software mixer (clean-room, MIT). See mixer.h.
#include "audio/mixer.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>

namespace rf::audio {

// ------------------------------------------------------------------ soundlevel model
// Refract's own falloff model: a sound of level L dB is heard at full volume up to kRefDist units, and fades in
// log-distance space to silence at maxDist = kRefDist * 10^((L - kFloorDb) / 20). The ATTN convenience factor
// follows the usual scripting convention where 0.8 ("normal") corresponds to 75 dB.
static constexpr float kRefDist = 36.f, kFloorDb = 35.f;

float soundlevelMaxDistance(float db) {
    if (db <= 0) return 1e30f;
    return kRefDist * std::pow(10.f, (std::max(db, kFloorDb + 1.f) - kFloorDb) / 20.f);
}
float soundlevelForRadius(float radius) {
    if (radius <= 0) return 0;
    return kFloorDb + 20.f * std::log10(std::max(radius, kRefDist * 1.2f) / kRefDist);
}
float soundlevelFromAttenuation(float attn) { return attn <= 0 ? 0.f : 50.f + 20.f / attn; }
float distanceGain(float db, float dist) {
    if (db <= 0) return 1.f;
    if (dist <= kRefDist) return 1.f;
    float maxD = soundlevelMaxDistance(db);
    if (dist >= maxD) return 0.f;
    float t = std::log(dist / kRefDist) / std::log(maxD / kRefDist);
    float g = 1.f - t;
    return g * g;
}

// ------------------------------------------------------------------ clips
std::shared_ptr<Clip> loadClip(const std::string& path, std::shared_ptr<const Bytes> data, bool forceStream, std::string& err) {
    auto dec = openDecoder(data, err);
    if (!dec) return nullptr;
    auto c = std::make_shared<Clip>();
    c->path = path;
    StreamInfo in = dec->info();
    c->channels = in.channels; c->rate = in.rate;
    // Stream long sounds: MP3 over ~512 KB, anything else over ~2 MB encoded, or when the soundscript asks ('*').
    bool stream = forceStream || (in.codec == Codec::Mp3 ? data->size() > 512 * 1024 : data->size() > 2 * 1024 * 1024);
    if (stream) {
        c->streamed = true;
        c->file = data;
        c->frames = dec->frameCount();
        c->loopStart = in.loopStart; c->loopEnd = in.loopEnd;
        if (c->frames <= 0) { err = "empty audio stream"; return nullptr; }
        return c;
    }
    std::vector<float> buf(4096 * (size_t)in.channels);
    if (in.frames > 0) c->pcm.reserve((size_t)in.frames * in.channels);
    for (;;) {
        size_t got = dec->read(buf.data(), 4096);
        if (!got) break;
        for (size_t i = 0; i < got * in.channels; i++)
            c->pcm.push_back((int16_t)std::clamp((int)std::lround(buf[i] * 32767.f), -32768, 32767));
    }
    c->frames = (int64_t)(c->pcm.size() / in.channels);
    if (c->frames <= 0) { err = "no audio data"; return nullptr; }
    c->loopStart = in.loopStart; c->loopEnd = in.loopEnd;
    if (c->loopStart >= c->frames) c->loopStart = c->loopEnd = -1;
    if (c->loopEnd > c->frames) c->loopEnd = c->frames;
    return c;
}

// ------------------------------------------------------------------ voices
struct Mixer::Voice {
    uint32_t handle = 0;
    VoiceParams p;
    double pos = 0;
    bool done = false;
    float fade = 1, fadeTarget = 1, fadeRate = 0; bool stopAtFadeEnd = false;
    float occl = 1, occlCur = 1;
    float g[4] = {0, 0, 0, 0}; bool gInit = false;   // L = g0*s0 + g1*s1, R = g2*s0 + g3*s1
    int64_t loopS = -1, loopE = -1;
    // streaming state
    std::unique_ptr<Decoder> dec;
    std::vector<float> chunk;
    int64_t base = 0; int len = 0;

    bool looping() const { return loopS >= 0 && loopE > loopS; }

    // Fetch source frame i into (a, b) (b = 0 for mono).
    void frame(int64_t i, float& a, float& b) {
        const Clip& c = *p.clip;
        if (i < 0 || i >= c.frames) { a = b = 0; return; }
        if (!c.streamed) {
            const int16_t* s = c.pcm.data() + (size_t)i * c.channels;
            a = s[0] * (1.f / 32768.f);
            b = c.channels > 1 ? s[1] * (1.f / 32768.f) : 0.f;
            return;
        }
        if (i < base || i >= base + len) {
            if (!dec) { a = b = 0; return; }
            const int ch = c.channels;
            constexpr int kChunk = 2048;
            if (chunk.size() < (size_t)(kChunk + 1) * ch) chunk.resize((size_t)(kChunk + 1) * ch);
            if (len > 0 && i == base + len) {
                // sequential: keep the last frame, decode the next chunk after it
                std::memmove(chunk.data(), chunk.data() + (size_t)(len - 1) * ch, sizeof(float) * ch);
                base = base + len - 1;
                size_t got = dec->read(chunk.data() + ch, kChunk);
                len = 1 + (int)got;
            } else {
                dec->seek(i);
                base = i;
                len = (int)dec->read(chunk.data(), kChunk);
            }
            if (i < base || i >= base + len) { a = b = 0; return; }
        }
        const float* s = chunk.data() + (size_t)(i - base) * c.channels;
        a = s[0];
        b = c.channels > 1 ? s[1] : 0.f;
    }
};

Mixer::Mixer(int rate) : rate_(rate > 0 ? rate : 48000) {}
Mixer::~Mixer() = default;

Mixer::Voice* Mixer::find(uint32_t h) const {
    if (!h) return nullptr;
    for (auto& v : voices_) if (v->handle == h && !v->done) return v.get();
    return nullptr;
}

uint32_t Mixer::play(VoiceParams p) {
    if (!p.clip || p.clip->frames <= 0) return 0;
    auto v = std::make_unique<Voice>();
    if (p.clip->loopStart >= 0) { v->loopS = p.clip->loopStart; v->loopE = p.clip->loopEnd > 0 ? p.clip->loopEnd : p.clip->frames; }
    else if (p.loop) { v->loopS = 0; v->loopE = p.clip->frames; }
    if (p.clip->streamed) {
        std::string err;
        v->dec = openDecoder(p.clip->file, err);
        if (!v->dec) return 0;
    }
    if (p.fadeIn > 0) { v->fade = 0; v->fadeTarget = 1; v->fadeRate = 1.f / p.fadeIn; }
    p.pitch = std::clamp(p.pitch, 0.05f, 8.f);
    v->p = std::move(p);
    std::lock_guard<std::mutex> lk(m_);
    if ((int)voices_.size() >= maxVoices) {
        // steal the quietest voice
        int best = -1; float bg = 1e30f;
        for (int i = 0; i < (int)voices_.size(); i++) {
            const Voice& o = *voices_[i];
            float g = o.done ? -1.f : (o.g[0] + o.g[1] + o.g[2] + o.g[3]) * o.fade;
            if (g < bg) { bg = g; best = i; }
        }
        if (best >= 0) voices_.erase(voices_.begin() + best);
    }
    v->handle = nextHandle_++;
    if (nextHandle_ == 0) nextHandle_ = 1;
    uint32_t h = v->handle;
    voices_.push_back(std::move(v));
    return h;
}

void Mixer::fadeTo(uint32_t h, float target, float seconds, bool stopAtEnd) {
    std::lock_guard<std::mutex> lk(m_);
    if (Voice* v = find(h)) {
        v->fadeTarget = std::clamp(target, 0.f, 1.f);
        v->fadeRate = std::fabs(v->fadeTarget - v->fade) / std::max(seconds, 1e-3f);
        if (v->fadeRate <= 0) v->fadeRate = 1000.f;
        v->stopAtFadeEnd = stopAtEnd;
    }
}
void Mixer::stop(uint32_t h, float fade) { fadeTo(h, 0.f, fade, true); }

static bool sameName(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); i++) if (std::tolower((unsigned char)a[i]) != std::tolower((unsigned char)b[i])) return false;
    return true;
}
void Mixer::stopEntity(int entity, const std::string& name, float fade) {
    std::lock_guard<std::mutex> lk(m_);
    for (auto& v : voices_) {
        if (v->done || v->p.entity != entity) continue;
        if (!name.empty() && !sameName(v->p.name, name)) continue;
        v->fadeTarget = 0; v->fadeRate = 1.f / std::max(fade, 1e-3f); v->stopAtFadeEnd = true;
    }
}
void Mixer::stopGroup(uint32_t group, float fade) {
    std::lock_guard<std::mutex> lk(m_);
    for (auto& v : voices_) if (!v->done && v->p.group == group) { v->fadeTarget = 0; v->fadeRate = std::max(v->fade, 0.01f) / std::max(fade, 1e-3f); v->stopAtFadeEnd = true; }
}
void Mixer::stopAll(float fade) {
    std::lock_guard<std::mutex> lk(m_);
    if (fade <= 0) { voices_.clear(); return; }
    for (auto& v : voices_) { v->fadeTarget = 0; v->fadeRate = 1.f / fade; v->stopAtFadeEnd = true; }
}
bool Mixer::playing(uint32_t h) const { std::lock_guard<std::mutex> lk(m_); return find(h) != nullptr; }
void Mixer::setVolume(uint32_t h, float x) { std::lock_guard<std::mutex> lk(m_); if (Voice* v = find(h)) v->p.volume = std::max(0.f, x); }
void Mixer::setPitch(uint32_t h, float x) { std::lock_guard<std::mutex> lk(m_); if (Voice* v = find(h)) v->p.pitch = std::clamp(x, 0.05f, 8.f); }
void Mixer::setPosition(uint32_t h, Vec3 pos) { std::lock_guard<std::mutex> lk(m_); if (Voice* v = find(h)) v->p.pos = pos; }
void Mixer::setOcclusion(uint32_t h, float g) { std::lock_guard<std::mutex> lk(m_); if (Voice* v = find(h)) v->occl = std::clamp(g, 0.f, 1.f); }
void Mixer::setListener(Vec3 pos, Vec3 fwd, Vec3 up) {
    std::lock_guard<std::mutex> lk(m_);
    lpos_ = pos;
    if (length(fwd) > 1e-4f) lfwd_ = normalize(fwd);
    if (length(up) > 1e-4f) lup_ = normalize(up);
}
void Mixer::setChannelVolume(int c, float v) { std::lock_guard<std::mutex> lk(m_); if (c >= 0 && c < kNumChannels) chanVol_[c] = std::clamp(v, 0.f, 4.f); }
void Mixer::setMasterVolume(float v) { std::lock_guard<std::mutex> lk(m_); master_ = std::clamp(v, 0.f, 4.f); }
void Mixer::setPaused(bool p) { std::lock_guard<std::mutex> lk(m_); paused_ = p; }
int Mixer::voiceCount() const {
    std::lock_guard<std::mutex> lk(m_);
    int n = 0; for (auto& v : voices_) if (!v->done) n++;
    return n;
}
std::vector<Mixer::VoiceState> Mixer::voices() const {
    std::lock_guard<std::mutex> lk(m_);
    std::vector<VoiceState> out;
    for (auto& v : voices_) if (!v->done)
        out.push_back({v->handle, v->p.positional, v->p.pos, v->p.channel, v->g[0] + v->g[1], v->g[2] + v->g[3], v->pos});
    return out;
}

void Mixer::computeGains(Voice& v, float& g0, float& g1, float& g2, float& g3) const {
    const VoiceParams& p = v.p;
    float base = p.volume * v.fade * chanVol_[std::clamp(p.channel, 0, kNumChannels - 1)] * master_ * v.occlCur;
    bool stereo = p.clip->channels > 1;
    if (!p.positional || p.soundlevel <= 0) {   // SNDLVL_NONE: heard everywhere, not spatialized
        if (stereo) { g0 = base; g1 = 0; g2 = 0; g3 = base; }
        else { g0 = base; g1 = 0; g2 = base; g3 = 0; }
        return;
    }
    Vec3 d = p.pos - lpos_;
    float dist = length(d);
    float att = distanceGain(p.soundlevel, dist);
    float pan = 0;
    if (!p.omni && dist > 1e-3f) {
        Vec3 dir = d / dist;
        Vec3 right = cross(lfwd_, lup_);   // Source: x forward, y left, z up -> forward x up = right
        float closeness = std::min(1.f, dist / 48.f);   // very close sounds stay centred
        pan = std::clamp(dot(dir, right), -1.f, 1.f) * 0.8f * closeness;
        float behind = std::max(0.f, -dot(dir, lfwd_));
        att *= 1.f - 0.2f * behind * closeness;
    }
    float pl = std::min(1.f, 1.f - pan), pr = std::min(1.f, 1.f + pan);
    float g = base * att;
    if (stereo && p.spatialStereo) { g0 = g * pl; g1 = 0; g2 = 0; g3 = g * pr; }
    else if (stereo) { g0 = g1 = 0.5f * g * pl; g2 = g3 = 0.5f * g * pr; }
    else { g0 = g * pl; g1 = 0; g2 = g * pr; g3 = 0; }
}

void Mixer::render(float* out, int frames) {
    std::memset(out, 0, sizeof(float) * 2 * (size_t)frames);
    std::lock_guard<std::mutex> lk(m_);
    constexpr int kBlock = 64;
    for (auto& vp : voices_) {
        Voice& v = *vp;
        if (v.done) continue;
        if (paused_ && v.p.channel != kChannelUI) continue;
        const Clip& c = *v.p.clip;
        const double step = (double)c.rate / rate_ * v.p.pitch;
        for (int b0 = 0; b0 < frames && !v.done; b0 += kBlock) {
            int n = std::min(kBlock, frames - b0);
            float blockSec = (float)n / rate_;
            // fade + occlusion smoothing
            if (v.fade != v.fadeTarget) {
                float dlt = v.fadeRate * blockSec;
                v.fade = v.fade < v.fadeTarget ? std::min(v.fadeTarget, v.fade + dlt) : std::max(v.fadeTarget, v.fade - dlt);
            }
            v.occlCur += (v.occl - v.occlCur) * std::min(1.f, blockSec * 8.f);
            float t[4];
            computeGains(v, t[0], t[1], t[2], t[3]);
            if (!v.gInit) { std::copy(t, t + 4, v.g); v.gInit = true; }
            float d[4]; for (int k = 0; k < 4; k++) d[k] = (t[k] - v.g[k]) / n;
            float* o = out + (size_t)b0 * 2;
            const bool silent = t[0] + t[1] + t[2] + t[3] + v.g[0] + v.g[1] + v.g[2] + v.g[3] <= 0.f;
            for (int j = 0; j < n; j++) {
                for (int k = 0; k < 4; k++) v.g[k] += d[k];
                if (!silent) {
                    int64_t i = (int64_t)v.pos;
                    float fr = (float)(v.pos - (double)i);
                    float a0, b0s, a1, b1;
                    v.frame(i, a0, b0s);
                    int64_t nx = i + 1;
                    if (v.looping() && nx >= v.loopE) nx = c.streamed ? i : v.loopS;
                    if (nx >= c.frames) nx = i;
                    v.frame(nx, a1, b1);
                    float s0 = a0 + (a1 - a0) * fr, s1 = b0s + (b1 - b0s) * fr;
                    o[j * 2] += v.g[0] * s0 + v.g[1] * s1;
                    o[j * 2 + 1] += v.g[2] * s0 + v.g[3] * s1;
                }
                v.pos += step;
                if (v.looping()) {
                    if (v.pos >= (double)v.loopE) v.pos -= (double)(v.loopE - v.loopS);
                } else if (v.pos >= (double)c.frames) { v.done = true; break; }
            }
            std::copy(t, t + 4, v.g);
            if (v.stopAtFadeEnd && v.fade <= 0.f) v.done = true;
        }
    }
    voices_.erase(std::remove_if(voices_.begin(), voices_.end(), [](const std::unique_ptr<Voice>& v) { return v->done; }), voices_.end());
}

} // namespace rf::audio
