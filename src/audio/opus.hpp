#pragma once

#include <cstdint>
#include <memory>
#include <vector>

// libopus's opaque state types (opus/opus.h names them the same as the wrappers below).
struct OpusEncoder;
struct OpusDecoder;

namespace ttb
{
inline constexpr int kSampleRate = 48000;
inline constexpr int kChannels = 2;

// Opus encoder, 48 kHz stereo, fixed frame size (10 or 20 ms).
class OpusEncoder
{
public:
    OpusEncoder(int frameMs, int bitrate);
    ~OpusEncoder();
    OpusEncoder(OpusEncoder const&) = delete;
    OpusEncoder& operator=(OpusEncoder const&) = delete;
    [[nodiscard]] bool ok() const { return enc_ != nullptr; }
    [[nodiscard]] int frameSamples() const { return frameSamples_; }
    // Encodes one frame (frameSamples() × 2 interleaved floats). Empty on error.
    std::vector<std::uint8_t> encode(float const* interleaved);

private:
    ::OpusEncoder* enc_ = nullptr;
    int frameSamples_;
};

// Opus decoder, 48 kHz stereo output whatever the sender's channel count.
class OpusDecoder
{
public:
    OpusDecoder();
    ~OpusDecoder();
    OpusDecoder(OpusDecoder const&) = delete;
    OpusDecoder& operator=(OpusDecoder const&) = delete;
    [[nodiscard]] bool ok() const { return dec_ != nullptr; }
    // Decodes a packet into `out` (interleaved stereo); returns the samples per channel or -1.
    int decode(std::uint8_t const* data, std::size_t size, std::vector<float>& out);
    // Packet-loss concealment for `samples` per channel.
    int conceal(int samples, std::vector<float>& out);
    // Samples per channel of a packet without decoding it (-1 when invalid).
    static int packetSamples(std::uint8_t const* data, std::size_t size);

private:
    ::OpusDecoder* dec_ = nullptr;
};
} // namespace ttb
