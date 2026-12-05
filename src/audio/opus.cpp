#include "audio/opus.hpp"

#include <opus/opus.h>

namespace ttb
{
OpusEncoder::OpusEncoder(int frameMs, int bitrate) : frameSamples_(kSampleRate * frameMs / 1000)
{
    int err = 0;
    // AUDIO, not VOIP: the talk path carries programme and IFB as well as voice.
    enc_ = opus_encoder_create(kSampleRate, kChannels, OPUS_APPLICATION_AUDIO, &err);
    if (err != OPUS_OK)
    {
        enc_ = nullptr;
        return;
    }
    opus_encoder_ctl(enc_, OPUS_SET_BITRATE(bitrate));
    opus_encoder_ctl(enc_, OPUS_SET_VBR(1));
    opus_encoder_ctl(enc_, OPUS_SET_COMPLEXITY(5));
    opus_encoder_ctl(enc_, OPUS_SET_DTX(0));
    // In-band FEC lets a receiver rebuild a lost frame from the next one.
    opus_encoder_ctl(enc_, OPUS_SET_INBAND_FEC(1));
    opus_encoder_ctl(enc_, OPUS_SET_PACKET_LOSS_PERC(5));
}

OpusEncoder::~OpusEncoder()
{
    if (enc_ != nullptr)
    {
        opus_encoder_destroy(enc_);
    }
}

std::vector<std::uint8_t> OpusEncoder::encode(float const* interleaved)
{
    std::vector<std::uint8_t> out(1500);
    if (enc_ == nullptr)
    {
        return {};
    }
    auto const n = opus_encode_float(enc_, interleaved, frameSamples_, out.data(), static_cast<opus_int32>(out.size()));
    if (n < 0)
    {
        return {};
    }
    out.resize(static_cast<std::size_t>(n));
    return out;
}

OpusDecoder::OpusDecoder()
{
    int err = 0;
    dec_ = opus_decoder_create(kSampleRate, kChannels, &err);
    if (err != OPUS_OK)
    {
        dec_ = nullptr;
    }
}

OpusDecoder::~OpusDecoder()
{
    if (dec_ != nullptr)
    {
        opus_decoder_destroy(dec_);
    }
}

int OpusDecoder::decode(std::uint8_t const* data, std::size_t size, std::vector<float>& out)
{
    // 120 ms is Opus's longest frame.
    out.resize(static_cast<std::size_t>(5760 * kChannels));
    if (dec_ == nullptr)
    {
        return -1;
    }
    int const n = opus_decode_float(dec_, data, static_cast<opus_int32>(size), out.data(), 5760, 0);
    if (n < 0)
    {
        return -1;
    }
    out.resize(static_cast<std::size_t>(n * kChannels));
    return n;
}

int OpusDecoder::conceal(int samples, std::vector<float>& out)
{
    out.resize(static_cast<std::size_t>(samples * kChannels));
    if (dec_ == nullptr)
    {
        return -1;
    }
    int const n = opus_decode_float(dec_, nullptr, 0, out.data(), samples, 0);
    if (n < 0)
    {
        return -1;
    }
    out.resize(static_cast<std::size_t>(n * kChannels));
    return n;
}

int OpusDecoder::packetSamples(std::uint8_t const* data, std::size_t size)
{
    return opus_packet_get_nb_samples(data, static_cast<opus_int32>(size), kSampleRate);
}
} // namespace ttb
