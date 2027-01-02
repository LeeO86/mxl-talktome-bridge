#pragma once

#include "audio/opus.hpp"

#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <vector>

namespace ttb
{
struct JitterStats
{
    std::uint64_t packets = 0;
    std::uint64_t late = 0;      // arrived after their time had been played
    std::uint64_t lost = 0;      // missing from the RTP sequence (counted when a later packet arrives)
    std::uint64_t concealed = 0; // frames of packet-loss concealment
    std::uint64_t duplicates = 0;
    std::uint64_t resyncs = 0;
    std::uint64_t slips = 0; // samples dropped or inserted for drift
    double depthMs = 0;      // smoothed audio held ahead of the playout point
    double targetMs = 0;
    double syncDelayMs = 0; // held longer than the network needs, for the lip sync
    bool active = false;
};

// One consumed producer's receive path (SPECIFICATION.md §5): RTP Opus packets in, 48 kHz stereo
// out on the bridge's own clock.
//
// How it works, in short:
// - Packets wait in a map keyed by their (unwrapped) RTP timestamp.
// - The playout point `play_` is an RTP time: pull(n) hands out the audio from play_ to play_ + n
//   and moves play_ on by n. A missing packet is concealed (Opus PLC, at most 5 frames), then
//   silence; a packet behind play_ is late and dropped.
// - The target depth follows the network: the spread of (arrival − RTP time) over the last 10 s
//   plus one frame, clamped to 20–200 ms. The first packet starts playout one target behind it.
// - The sender's clock drifts against ours, so the depth slowly grows or shrinks. When the smoothed
//   depth is off the target by more than 5 ms, pull() reads one sample more or less per 100 it
//   hands out (linear interpolation across the block, so there is no click), preferably in quiet
//   blocks. More than 40 ms too deep, it also drops whole blocks of silence (below −60 dBFS).
//   Far off (more than 200 ms, a talker who paused, a restarted sender) it restarts playout.
// - Lip sync: syncTo() names the playout point that fits the video. It can only make the depth greater
//   than the target, at most by 400 ms. In the first 3 s of a talker the playout point moves there at once;
//   later as with the drift: in quiet passages, whole blocks of silence at a time.
class JitterBuffer
{
public:
    explicit JitterBuffer(int minMs = 20, int maxMs = 200);

    // `arrivalSamples`: the local clock at arrival in 48 kHz samples (any origin, monotonic).
    void push(std::uint16_t sequence, std::uint32_t timestamp, std::uint8_t const* payload, std::size_t size, std::int64_t arrivalSamples);
    // Adds `frames` interleaved stereo samples to `mix` scaled by `gain` (nothing while idle).
    // Returns false when the source is idle (no packet for 500 ms).
    bool pull(int frames, float gain, float* mix);
    [[nodiscard]] JitterStats const& stats() const { return stats_; }

    // For the lip sync, all in RTP time (48 kHz samples, counted on over the 32-bit wrap).
    // The first sample that the next pull() hands out.
    [[nodiscard]] std::int64_t playPosition() const { return play_; }
    // The place of the RTP time `ts`, which is near the newest packet.
    [[nodiscard]] std::int64_t position(std::uint32_t ts) const { return newest_ + static_cast<std::int32_t>(ts - static_cast<std::uint32_t>(newest_)); }
    // How many samples deeper than the network needs the buffer is now (0 = not at all).
    [[nodiscard]] double extraDepth() const { return depth_ - jitterTarget_; }
    // Where playPosition() should be now. For the next pull() only.
    void syncTo(std::int64_t position) { syncTo_ = position; }

private:
    void step(std::int64_t samples);
    void restart(std::int64_t newestTs);
    bool fill(std::int64_t upTo);
    std::int64_t unwrap(std::uint32_t ts);
    void updateTarget(std::int64_t arrivalSamples, std::int64_t ts);

    int minSamples_;
    int maxSamples_;
    OpusDecoder decoder_;
    std::map<std::int64_t, std::vector<std::uint8_t>> packets_;
    std::deque<float> pcm_; // decoded audio from play_ onwards (interleaved stereo)
    std::int64_t play_ = 0;
    bool started_ = false;
    bool haveRef_ = false;
    std::uint32_t lastTs32_ = 0;
    std::int64_t tsBase_ = 0;
    std::int64_t newest_ = 0;
    int frameSamples_ = 960;
    int concealedRun_ = 0;
    // RTP sequence tracking: a forward jump of the sequence counts the packets in between as lost.
    bool haveSeq_ = false;
    std::uint16_t lastSeq_ = 0;
    int idlePulls_ = 0;
    int idleSamples_ = 0;
    // (arrival, transit) pairs of the last 10 s for the target.
    std::deque<std::pair<std::int64_t, std::int64_t>> transits_;
    [[nodiscard]] int target() const { return jitterTarget_ + syncExtra_; }
    int jitterTarget_;  // the depth that the network needs
    int syncExtra_ = 0; // more depth for the lip sync; always 0 without one
    std::optional<std::int64_t> syncTo_;
    int playedSamples_ = 0; // since the start of the talker, up to kFreshSamples
    int targetCountdown_ = 0;
    double depth_ = 0;
    double slipCredit_ = 0;
    int quietWaitSamples_ = 0;
    std::vector<float> decoded_;
    std::vector<float> block_;
    JitterStats stats_;
};
} // namespace ttb
