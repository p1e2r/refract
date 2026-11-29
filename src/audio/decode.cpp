// Audio decoders (clean-room, MIT). WAV container parsing and the PCM / Microsoft ADPCM / IMA ADPCM block decoders
// are written from the public format descriptions; MP3 decoding uses dr_mp3 (public domain / MIT-0).
#include "audio/decode.h"
#include <algorithm>
#include <cmath>
#include <cstring>

#define DR_MP3_IMPLEMENTATION
#define DR_MP3_NO_STDIO
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#endif
#include "dr_mp3.h"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

namespace rf::audio {

namespace {

uint16_t rd16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
uint32_t rd32(const uint8_t* p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
int16_t rds16(const uint8_t* p) { return (int16_t)rd16(p); }

constexpr int kFmtPcm = 1, kFmtMsAdpcm = 2, kFmtFloat = 3, kFmtImaAdpcm = 0x11, kFmtMp3 = 0x55, kFmtExtensible = 0xFFFE;

// Microsoft ADPCM: default predictor coefficient pairs and the step adaptation table (from the format description).
const int16_t kMsDefaultCoefs[14] = {256, 0, 512, -256, 0, 0, 192, 64, 240, 0, 460, -208, 392, -232};
const int kMsAdapt[16] = {230, 230, 230, 230, 307, 409, 512, 614, 768, 614, 512, 409, 307, 230, 230, 230};

// IMA ADPCM step / index tables (IMA recommended practice).
const int kImaStep[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107,
    118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963,
    1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894,
    6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767};
const int kImaIndex[16] = {-1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8};

inline int16_t clamp16(int v) { return (int16_t)std::clamp(v, -32768, 32767); }

// ------------------------------------------------------------------ PCM / float WAV
class PcmDecoder : public Decoder {
public:
    PcmDecoder(std::shared_ptr<const Bytes> d, const StreamInfo& in, size_t off, size_t len, int codec, int bits)
        : data_(std::move(d)), off_(off), len_(len), fmt_(codec), bits_(bits) {
        info_ = in;
        bpf_ = in.channels * (bits / 8);
    }
    size_t read(float* out, size_t frames) override {
        int64_t left = info_.frames - pos_;
        size_t n = (size_t)std::max<int64_t>(0, std::min<int64_t>(left, (int64_t)frames));
        const uint8_t* p = data_->data() + off_ + (size_t)pos_ * bpf_;
        size_t cnt = n * info_.channels;
        for (size_t i = 0; i < cnt; i++) {
            float v = 0;
            if (fmt_ == kFmtFloat) {
                if (bits_ == 32) { float f; std::memcpy(&f, p, 4); v = f; }
                else { double dd; std::memcpy(&dd, p, 8); v = (float)dd; }
            } else switch (bits_) {
                case 8: v = ((int)p[0] - 128) / 128.f; break;
                case 16: v = rds16(p) / 32768.f; break;
                case 24: v = (int32_t)(((uint32_t)p[0] << 8) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 24)) / 2147483648.f; break;
                case 32: v = (int32_t)rd32(p) / 2147483648.f; break;
            }
            out[i] = v;
            p += bits_ / 8;
        }
        pos_ += (int64_t)n;
        return n;
    }
    bool seek(int64_t f) override { pos_ = std::clamp<int64_t>(f, 0, info_.frames); return true; }
private:
    std::shared_ptr<const Bytes> data_;
    size_t off_, len_;
    int fmt_, bits_, bpf_ = 1;
    int64_t pos_ = 0;
};

// ------------------------------------------------------------------ ADPCM WAV (block based)
class AdpcmDecoder : public Decoder {
public:
    AdpcmDecoder(std::shared_ptr<const Bytes> d, const StreamInfo& in, size_t off, size_t len, int blockAlign, int spb,
                 std::vector<int16_t> coefs)
        : data_(std::move(d)), off_(off), len_(len), align_(blockAlign), spb_(spb), coefs_(std::move(coefs)) {
        info_ = in;
        block_.resize((size_t)spb_ * info_.channels);
    }
    size_t read(float* out, size_t frames) override {
        size_t done = 0;
        while (done < frames && pos_ < info_.frames) {
            int64_t blk = pos_ / spb_;
            if (blk != cur_) { if (!decodeBlock(blk)) break; }
            int within = (int)(pos_ - blk * spb_);
            int avail = std::min<int64_t>(curFrames_ - within, info_.frames - pos_);
            if (avail <= 0) break;
            int n = (int)std::min<size_t>((size_t)avail, frames - done);
            const int16_t* s = block_.data() + (size_t)within * info_.channels;
            for (int i = 0; i < n * info_.channels; i++) out[done * info_.channels + i] = s[i] / 32768.f;
            done += n; pos_ += n;
        }
        return done;
    }
    bool seek(int64_t f) override { pos_ = std::clamp<int64_t>(f, 0, info_.frames); return true; }

private:
    bool decodeBlock(int64_t blk) {
        size_t start = (size_t)blk * align_;
        if (start >= len_) return false;
        size_t n = std::min<size_t>(align_, len_ - start);
        const uint8_t* p = data_->data() + off_ + start;
        cur_ = blk;
        curFrames_ = info_.codec == Codec::MsAdpcm ? decodeMs(p, n) : decodeIma(p, n);
        return curFrames_ > 0;
    }
    int decodeMs(const uint8_t* p, size_t n) {
        const int ch = info_.channels;
        if (n < (size_t)7 * ch) return 0;
        int c1[2], c2[2], delta[2], s1[2], s2[2];
        int ncoef = (int)coefs_.size() / 2;
        for (int c = 0; c < ch; c++) {
            int pi = std::min<int>(p[c], ncoef - 1);
            c1[c] = coefs_[pi * 2]; c2[c] = coefs_[pi * 2 + 1];
        }
        const uint8_t* q = p + ch;
        for (int c = 0; c < ch; c++, q += 2) delta[c] = rds16(q);
        for (int c = 0; c < ch; c++, q += 2) s1[c] = rds16(q);
        for (int c = 0; c < ch; c++, q += 2) s2[c] = rds16(q);
        int16_t* o = block_.data();
        for (int c = 0; c < ch; c++) o[c] = (int16_t)s2[c];
        for (int c = 0; c < ch; c++) o[ch + c] = (int16_t)s1[c];
        int frames = 2 + (int)((n - 7 * ch) * 2 / ch);
        frames = std::min(frames, spb_);
        int total = (frames - 2) * ch;   // nibbles to decode
        int si = 2 * ch, c = 0;
        for (int k = 0; k < total; k++) {
            uint8_t b = q[k >> 1];
            int nib = (k & 1) ? (b & 15) : (b >> 4);
            int sn = nib >= 8 ? nib - 16 : nib;
            int pred = (s1[c] * c1[c] + s2[c] * c2[c]) >> 8;
            int v = clamp16(pred + sn * delta[c]);
            s2[c] = s1[c]; s1[c] = v;
            delta[c] = std::max(16, (kMsAdapt[nib] * delta[c]) >> 8);
            o[si++] = (int16_t)v;
            c = (c + 1) % ch;
        }
        return frames;
    }
    int decodeIma(const uint8_t* p, size_t n) {
        const int ch = info_.channels;
        if (n < (size_t)4 * ch) return 0;
        int pred[2], idx[2];
        for (int c = 0; c < ch; c++) { pred[c] = rds16(p + 4 * c); idx[c] = std::clamp<int>(p[4 * c + 2], 0, 88); }
        int16_t* o = block_.data();
        for (int c = 0; c < ch; c++) o[c] = (int16_t)pred[c];
        const uint8_t* q = p + 4 * ch;
        size_t rest = n - 4 * ch;
        int groups = (int)(rest / (4 * ch));
        int frames = std::min(1 + groups * 8, spb_);
        for (int g = 0; g < groups; g++) {
            for (int c = 0; c < ch; c++) {
                const uint8_t* b = q + (size_t)(g * ch + c) * 4;
                for (int k = 0; k < 8; k++) {
                    int fi = 1 + g * 8 + k;
                    if (fi >= frames) break;
                    int nib = (k & 1) ? (b[k >> 1] >> 4) : (b[k >> 1] & 15);
                    int step = kImaStep[idx[c]];
                    int diff = step >> 3;
                    if (nib & 1) diff += step >> 2;
                    if (nib & 2) diff += step >> 1;
                    if (nib & 4) diff += step;
                    pred[c] = clamp16((nib & 8) ? pred[c] - diff : pred[c] + diff);
                    idx[c] = std::clamp(idx[c] + kImaIndex[nib], 0, 88);
                    o[(size_t)fi * ch + c] = (int16_t)pred[c];
                }
            }
        }
        return frames;
    }

    std::shared_ptr<const Bytes> data_;
    size_t off_, len_;
    int align_, spb_;
    std::vector<int16_t> coefs_;
    std::vector<int16_t> block_;
    int64_t cur_ = -1;
    int curFrames_ = 0;
    int64_t pos_ = 0;
};

// ------------------------------------------------------------------ MP3 (dr_mp3), optionally a sub-range of a WAV
class Mp3Decoder : public Decoder {
public:
    bool open(std::shared_ptr<const Bytes> d, size_t off, size_t len) {
        data_ = std::move(d);
        mp3_ = std::make_unique<drmp3>();
        if (!drmp3_init_memory(mp3_.get(), data_->data() + off, len, nullptr)) { mp3_.reset(); return false; }
        ok_ = true;
        info_.codec = Codec::Mp3;
        info_.channels = (int)mp3_->channels;
        info_.rate = (int)mp3_->sampleRate;
        info_.frames = -1;
        return info_.channels > 0 && info_.channels <= 2 && info_.rate > 0;
    }
    ~Mp3Decoder() override { if (ok_) drmp3_uninit(mp3_.get()); }
    size_t read(float* out, size_t frames) override { return (size_t)drmp3_read_pcm_frames_f32(mp3_.get(), frames, out); }
    bool seek(int64_t f) override { return drmp3_seek_to_pcm_frame(mp3_.get(), (drmp3_uint64)std::max<int64_t>(0, f)); }
    int64_t frameCount() override {
        if (info_.frames < 0) {
            // drmp3_get_pcm_frame_count scans the stream and restores the read position
            info_.frames = (int64_t)drmp3_get_pcm_frame_count(mp3_.get());
        }
        return info_.frames;
    }
private:
    std::shared_ptr<const Bytes> data_;
    std::unique_ptr<drmp3> mp3_;
    bool ok_ = false;
};

bool looksLikeMp3(const uint8_t* p, size_t n) {
    if (n >= 3 && std::memcmp(p, "ID3", 3) == 0) return true;
    return n >= 2 && p[0] == 0xFF && (p[1] & 0xE0) == 0xE0;
}

} // namespace

bool parseWavHeader(const uint8_t* p, size_t n, StreamInfo& info, size_t& dataOff, size_t& dataLen, int& blockAlign,
                    int& samplesPerBlock, std::vector<int16_t>& coefs, std::string& err) {
    if (n < 12 || std::memcmp(p, "RIFF", 4) != 0 || std::memcmp(p + 8, "WAVE", 4) != 0) { err = "not a RIFF/WAVE file"; return false; }
    bool haveFmt = false, haveData = false;
    int fmt = 0, ch = 0, bits = 0; uint32_t rate = 0; int64_t factFrames = -1;
    int64_t cueStart = -1, smplStart = -1, smplEnd = -1;
    blockAlign = 0; samplesPerBlock = 0; coefs.clear();
    size_t pos = 12;
    while (pos + 8 <= n) {
        const uint8_t* c = p + pos;
        uint32_t sz = rd32(c + 4);
        size_t body = pos + 8;
        size_t avail = std::min<size_t>(sz, n - body);
        if (!std::memcmp(c, "fmt ", 4) && avail >= 16) {
            fmt = rd16(p + body); ch = rd16(p + body + 2); rate = rd32(p + body + 4);
            blockAlign = rd16(p + body + 12); bits = rd16(p + body + 14);
            int cb = avail >= 18 ? rd16(p + body + 16) : 0;
            const uint8_t* ext = p + body + 18;
            size_t extN = avail >= 18 ? std::min<size_t>(cb, avail - 18) : 0;
            if (fmt == kFmtExtensible && extN >= 8) fmt = rd16(ext + 6);   // SubFormat GUID's first two bytes = tag
            if ((fmt == kFmtMsAdpcm || fmt == kFmtImaAdpcm) && extN >= 2) samplesPerBlock = rd16(ext);
            if (fmt == kFmtMsAdpcm && extN >= 4) {
                int nc = rd16(ext + 2);
                for (int i = 0; i < nc && 4 + (size_t)i * 4 + 4 <= extN; i++) {
                    coefs.push_back(rds16(ext + 4 + i * 4)); coefs.push_back(rds16(ext + 6 + i * 4));
                }
            }
            haveFmt = true;
        } else if (!std::memcmp(c, "data", 4)) {
            dataOff = body; dataLen = avail; haveData = true;
        } else if (!std::memcmp(c, "fact", 4) && avail >= 4) {
            factFrames = rd32(p + body);
        } else if (!std::memcmp(c, "cue ", 4) && avail >= 4) {
            uint32_t cnt = rd32(p + body);
            if (cnt > 0 && avail >= 4 + 24) cueStart = rd32(p + body + 4 + 20);   // dwSampleOffset of the first cue
        } else if (!std::memcmp(c, "smpl", 4) && avail >= 36) {
            uint32_t loops = rd32(p + body + 28);
            if (loops > 0 && avail >= 36 + 24) { smplStart = rd32(p + body + 36 + 8); smplEnd = (int64_t)rd32(p + body + 36 + 12) + 1; }
        }
        if (sz > n) break;
        pos = body + sz + (sz & 1);
    }
    if (!haveFmt) { err = "WAV without fmt chunk"; return false; }
    if (!haveData) { err = "WAV without data chunk"; return false; }
    if (ch < 1 || ch > 2) { err = "unsupported channel count " + std::to_string(ch); return false; }
    if (rate < 1000 || rate > 192000) { err = "unsupported sample rate"; return false; }
    info = StreamInfo{};
    info.channels = ch; info.rate = (int)rate; info.bits = bits;
    switch (fmt) {
        case kFmtPcm:
            if (bits != 8 && bits != 16 && bits != 24 && bits != 32) { err = "unsupported PCM bits " + std::to_string(bits); return false; }
            info.codec = Codec::Pcm; blockAlign = ch * bits / 8;
            info.frames = (int64_t)(dataLen / blockAlign);
            break;
        case kFmtFloat:
            if (bits != 32 && bits != 64) { err = "unsupported float bits"; return false; }
            info.codec = Codec::Float; blockAlign = ch * bits / 8;
            info.frames = (int64_t)(dataLen / blockAlign);
            break;
        case kFmtMsAdpcm: {
            info.codec = Codec::MsAdpcm; info.bits = 0;
            if (blockAlign < 7 * ch) { err = "bad MS ADPCM block size"; return false; }
            int spbCalc = (blockAlign - 7 * ch) * 2 / ch + 2;
            if (samplesPerBlock <= 0 || samplesPerBlock > spbCalc) samplesPerBlock = spbCalc;
            if (coefs.size() < 2) coefs.assign(kMsDefaultCoefs, kMsDefaultCoefs + 14);
            size_t full = dataLen / blockAlign, rem = dataLen % blockAlign;
            int64_t fr = (int64_t)full * samplesPerBlock;
            if (rem >= (size_t)7 * ch) fr += std::min<int64_t>(samplesPerBlock, 2 + (int64_t)(rem - 7 * ch) * 2 / ch);
            info.frames = fr;
            break;
        }
        case kFmtImaAdpcm: {
            info.codec = Codec::ImaAdpcm; info.bits = 0;
            if (blockAlign < 4 * ch) { err = "bad IMA ADPCM block size"; return false; }
            int spbCalc = (blockAlign - 4 * ch) * 2 / ch + 1;
            if (samplesPerBlock <= 0 || samplesPerBlock > spbCalc) samplesPerBlock = spbCalc;
            size_t full = dataLen / blockAlign, rem = dataLen % blockAlign;
            int64_t fr = (int64_t)full * samplesPerBlock;
            if (rem >= (size_t)4 * ch) fr += std::min<int64_t>(samplesPerBlock, 1 + (int64_t)((rem - 4 * ch) / (4 * ch)) * 8);
            info.frames = fr;
            break;
        }
        case kFmtMp3: info.codec = Codec::Mp3; info.frames = -1; break;
        default: err = "unsupported WAV format tag " + std::to_string(fmt); return false;
    }
    if (factFrames > 0 && info.frames > 0 && (info.codec == Codec::MsAdpcm || info.codec == Codec::ImaAdpcm))
        info.frames = std::min(info.frames, factFrames);
    if (smplStart >= 0 && smplEnd > smplStart) { info.loopStart = smplStart; info.loopEnd = smplEnd; }
    else if (cueStart >= 0) { info.loopStart = cueStart; info.loopEnd = -1; }
    if (info.frames >= 0 && info.loopStart >= 0) {
        if (info.loopEnd < 0 || info.loopEnd > info.frames) info.loopEnd = info.frames;
        if (info.loopStart >= info.loopEnd) { info.loopStart = info.loopEnd = -1; }
    }
    return true;
}

std::unique_ptr<Decoder> openDecoder(std::shared_ptr<const Bytes> data, std::string& err) {
    if (!data || data->empty()) { err = "empty file"; return nullptr; }
    const uint8_t* p = data->data(); size_t n = data->size();
    if (n >= 12 && std::memcmp(p, "RIFF", 4) == 0) {
        StreamInfo info; size_t off = 0, len = 0; int align = 0, spb = 0; std::vector<int16_t> coefs;
        if (!parseWavHeader(p, n, info, off, len, align, spb, coefs, err)) return nullptr;
        switch (info.codec) {
            case Codec::Pcm: case Codec::Float:
                return std::make_unique<PcmDecoder>(data, info, off, len, info.codec == Codec::Float ? kFmtFloat : kFmtPcm, info.bits);
            case Codec::MsAdpcm: case Codec::ImaAdpcm:
                if (spb <= 0) { err = "bad ADPCM samples per block"; return nullptr; }
                return std::make_unique<AdpcmDecoder>(data, info, off, len, align, spb, std::move(coefs));
            case Codec::Mp3: {
                auto d = std::make_unique<Mp3Decoder>();
                if (!d->open(data, off, len)) { err = "bad MP3 data in WAV"; return nullptr; }
                return d;
            }
            default: err = "unsupported WAV"; return nullptr;
        }
    }
    if (looksLikeMp3(p, n)) {
        auto d = std::make_unique<Mp3Decoder>();
        if (!d->open(data, 0, n)) { err = "bad MP3 stream"; return nullptr; }
        return d;
    }
    err = "unknown audio format";
    return nullptr;
}

bool decodeAll(std::shared_ptr<const Bytes> data, std::vector<int16_t>& pcm, StreamInfo& info, std::string& err) {
    auto d = openDecoder(std::move(data), err);
    if (!d) return false;
    info = d->info();
    int ch = info.channels;
    pcm.clear();
    if (info.frames > 0) pcm.reserve((size_t)info.frames * ch);
    std::vector<float> buf(4096 * ch);
    for (;;) {
        size_t got = d->read(buf.data(), 4096);
        if (!got) break;
        for (size_t i = 0; i < got * ch; i++) pcm.push_back((int16_t)std::clamp((int)std::lround(buf[i] * 32767.f), -32768, 32767));
    }
    info.frames = (int64_t)(pcm.size() / ch);
    if (info.loopStart >= info.frames) info.loopStart = info.loopEnd = -1;
    if (info.loopEnd > info.frames) info.loopEnd = info.frames;
    return true;
}

} // namespace rf::audio
