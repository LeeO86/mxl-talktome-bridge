#include "audio/jitter.hpp"
#include "audio/opus.hpp"

#include <doctest/doctest.h>

#include <opus.h>

#include <cmath>
#include <vector>

using namespace ttb;

namespace
{
// Encodes a 1 kHz tone into 20 ms Opus frames.
std::vector<std::vector<std::uint8_t>> toneFrames(int count)
{
    ttb::OpusEncoder enc(20, 96000);
    std::vector<std::vector<std::uint8_t>> out;
    std::vector<float> pcm(960 * 2);
    double phase = 0;
    for (int f = 0; f < count; ++f)
    {
        for (int i = 0; i < 960; ++i)
        {
            float const v = 0.3F * static_cast<float>(std::sin(phase));
            phase += 2 * M_PI * 1000 / 48000.0;
            pcm[2 * i] = v;
            pcm[2 * i + 1] = v;
        }
        out.push_back(enc.encode(pcm.data()));
    }
    return out;
}

double rms(std::vector<float> const& v)
{
    double s = 0;
    for (float x : v)
    {
        s += x * x;
    }
    return std::sqrt(s / static_cast<double>(v.size()));
}
} // namespace

TEST_CASE("steady stream: audio comes out after the target delay, no loss")
{
    auto const frames = toneFrames(100);
    JitterBuffer jb;
    std::int64_t clock = 0;
    std::uint32_t ts = 123456;
    std::size_t next = 0;
    std::vector<float> out;
    int audible = 0;
    for (int tick = 0; tick < 190; ++tick)
    {
        if (tick % 2 == 0 && next < frames.size())
        {
            jb.push(static_cast<std::uint16_t>(next), ts, frames[next].data(), frames[next].size(), clock);
            ts += 960;
            ++next;
        }
        std::vector<float> mix(480 * 2, 0.0F);
        jb.pull(480, 1.0F, mix.data());
        if (tick > 20 && rms(mix) > 0.1)
        {
            ++audible;
        }
        clock += 480;
    }
    CHECK(audible > 150);
    CHECK(jb.stats().lost == 0);
    CHECK(jb.stats().late == 0);
    CHECK(jb.stats().targetMs >= 20);
    CHECK(jb.stats().targetMs <= 60);
}

TEST_CASE("long packets: the playout starts one packet deep, also after a pause")
{
    for (int const ms : {20, 40, 60})
    {
        int const frame = ms * 48;
        std::vector<float> const pcm(static_cast<std::size_t>(frame * 2), 0.1F);
        int error = 0;
        auto* const encoder = opus_encoder_create(48000, 2, OPUS_APPLICATION_AUDIO, &error);
        std::vector<std::uint8_t> packet(4000);
        packet.resize(static_cast<std::size_t>(opus_encode_float(encoder, pcm.data(), frame, packet.data(), 4000)));
        opus_encoder_destroy(encoder);
        JitterBuffer jb;
        std::vector<float> mix(960);
        for (std::uint32_t const start : {0U, 480'000U})
        {
            jb.push(static_cast<std::uint16_t>(start / static_cast<std::uint32_t>(frame)), start, packet.data(), packet.size(), start);
            jb.pull(480, 1.0F, mix.data());
            CHECK(jb.stats().depthMs == doctest::Approx(ms).epsilon(0.05));
            for (int i = 0; i < 100; ++i)
            {
                jb.pull(480, 1.0F, mix.data()); // 1 s without a packet
            }
            CHECK_FALSE(jb.stats().active);
        }
    }
}

TEST_CASE("a lost packet is concealed, the stream goes on")
{
    auto const frames = toneFrames(60);
    JitterBuffer jb;
    std::int64_t clock = 0;
    std::uint32_t ts = 0;
    for (std::size_t i = 0; i < frames.size(); ++i)
    {
        if (i != 30)
        {
            jb.push(static_cast<std::uint16_t>(i), ts, frames[i].data(), frames[i].size(), clock);
        }
        ts += 960;
        for (int k = 0; k < 2; ++k)
        {
            std::vector<float> mix(960, 0.0F);
            jb.pull(480, 1.0F, mix.data());
            clock += 480;
        }
    }
    CHECK(jb.stats().concealed >= 1);
    CHECK(jb.stats().lost >= 1);
    CHECK(jb.stats().resyncs == 0);
}

TEST_CASE("silence while idle, restart after a pause")
{
    auto const frames = toneFrames(10);
    JitterBuffer jb;
    std::vector<float> mix(960, 0.0F);
    CHECK_FALSE(jb.pull(480, 1.0F, mix.data()));
    std::int64_t clock = 0;
    std::uint32_t ts = 1000;
    for (int i = 0; i < 5; ++i)
    {
        jb.push(static_cast<std::uint16_t>(i), ts, frames[static_cast<std::size_t>(i)].data(), frames[static_cast<std::size_t>(i)].size(), clock);
        ts += 960;
        for (int k = 0; k < 2; ++k)
        {
            std::fill(mix.begin(), mix.end(), 0.0F);
            jb.pull(480, 1.0F, mix.data());
            clock += 480;
        }
    }
    // 1 s with no packet: idle.
    bool active = true;
    for (int k = 0; k < 100; ++k)
    {
        std::fill(mix.begin(), mix.end(), 0.0F);
        active = jb.pull(480, 1.0F, mix.data());
        clock += 480;
    }
    CHECK_FALSE(active);
    // The talker resumes far ahead in RTP time: playout restarts cleanly.
    ts += 48000 * 5;
    jb.push(99, ts, frames[5].data(), frames[5].size(), clock);
    std::fill(mix.begin(), mix.end(), 0.0F);
    CHECK(jb.pull(480, 1.0F, mix.data()));
    CHECK(jb.stats().late == 0);
}

TEST_CASE("a fast sender's clock is absorbed by slips, not resyncs")
{
    auto const frames = toneFrames(1);
    JitterBuffer jb;
    // Sender 0.5 % fast: a packet every 19.9 ms of our clock.
    double clock = 0;
    std::uint32_t ts = 0;
    std::int64_t pulled = 0;
    double nextSend = 0;
    std::vector<float> mix(960);
    while (pulled < 48000 * 30)
    {
        while (nextSend <= static_cast<double>(pulled))
        {
            jb.push(0, ts, frames[0].data(), frames[0].size(), static_cast<std::int64_t>(nextSend));
            ts += 960;
            nextSend += 960 * 0.995;
        }
        std::fill(mix.begin(), mix.end(), 0.0F);
        jb.pull(480, 1.0F, mix.data());
        pulled += 480;
        clock += 480;
    }
    CHECK(jb.stats().slips > 0);
    CHECK(jb.stats().resyncs <= 1);
    CHECK(jb.stats().depthMs < 120);
}

TEST_CASE("talk ends in loud audio while the buffer runs shallow: no read past the buffer")
{
    // A slow sender (0.5 %) makes the buffer shallow, so slips of −4 samples are planned; the tone
    // is loud, so they are dropped again. When the talker stops, the block is filled with silence
    // exactly up to the planned length: the block must still not take more than the buffer holds.
    // (Before the fix this erased past the end of the buffer; _GLIBCXX_DEBUG reports it.)
    auto const frames = toneFrames(1);
    for (int stopAfterBlocks = 200; stopAfterBlocks < 260; stopAfterBlocks += 3)
    {
        JitterBuffer jb;
        std::uint32_t ts = 0;
        std::uint16_t seq = 0;
        std::int64_t pulled = 0;
        double nextSend = 0;
        std::vector<float> mix(960);
        for (int block = 0; block < stopAfterBlocks + 100; ++block)
        {
            while (block < stopAfterBlocks && nextSend <= static_cast<double>(pulled))
            {
                jb.push(seq++, ts, frames[0].data(), frames[0].size(), static_cast<std::int64_t>(nextSend));
                ts += 960;
                nextSend += 960 * 1.005;
            }
            std::fill(mix.begin(), mix.end(), 0.0F);
            jb.pull(480, 1.0F, mix.data());
            pulled += 480;
        }
        CHECK(jb.stats().late == 0);
    }
}
