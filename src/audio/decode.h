#pragma once
// Audio file decoding (clean-room): RIFF WAVE (PCM 8/16/24/32-bit, IEEE float, Microsoft ADPCM, IMA ADPCM) with
// loop points from 'cue ' / 'smpl' chunks, and MP3 (via dr_mp3, public domain / MIT-0).
// Decoders work over an in-memory copy of the file and decode incrementally, so long music/dialog can be
// streamed instead of being expanded to PCM up front.
#include "core/vfs.h"
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace rf::audio {

enum class Codec { Unknown, Pcm, Float, MsAdpcm, ImaAdpcm, Mp3 };

struct StreamInfo {
    Codec codec = Codec::Unknown;
    int channels = 0;
    int rate = 0;
    int bits = 0;                 // PCM bits per sample (0 for compressed)
    int64_t frames = -1;          // total PCM frames (-1 = unknown)
    int64_t loopStart = -1;       // loop start frame (-1 = not looping)
    int64_t loopEnd = -1;         // loop end frame, exclusive (== frames when looping to the end)
};

class Decoder {
public:
    virtual ~Decoder() = default;
    const StreamInfo& info() const { return info_; }
    // Decode up to `frames` interleaved float frames (channels() samples each) into out. Returns frames written;
    // 0 at end of stream.
    virtual size_t read(float* out, size_t frames) = 0;
    virtual bool seek(int64_t frame) = 0;
    // Exact frame count (may scan the stream the first time for MP3). -1 if unknown.
    virtual int64_t frameCount() { return info_.frames; }
protected:
    StreamInfo info_;
};

// Identify by content (RIFF/WAVE, ID3 / MPEG sync). `data` is kept alive by the decoder.
std::unique_ptr<Decoder> openDecoder(std::shared_ptr<const Bytes> data, std::string& err);

// Parse only the WAV header (no decoding). Returns false if not a supported WAV.
bool parseWavHeader(const uint8_t* p, size_t n, StreamInfo& info, size_t& dataOff, size_t& dataLen,
                    int& blockAlign, int& samplesPerBlock, std::vector<int16_t>& adpcmCoefs, std::string& err);

// Convenience: decode a whole file to interleaved int16.
bool decodeAll(std::shared_ptr<const Bytes> data, std::vector<int16_t>& pcm, StreamInfo& info, std::string& err);

} // namespace rf::audio
