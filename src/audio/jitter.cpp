#include "audio/jitter.hpp"

#include "audio/dsp.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <utility>

namespace ttb
{
namespace
{
constexpr int kMaxConcealFrames = 5;
constexpr std::int64_t kWindowSamples = 10 * kSampleRate; // 10 s of arrivals for the target
constexpr int kIdleSamples = kSampleRate / 2;              // 500 ms without a packet = idle
constexpr int kSlipThreshold = kSampleRate / 200;          // 5 ms off the target
constexpr int kSyncThreshold = kSampleRate * 3 / 1000;     // the same with a lip sync: 3 ms
constexpr int kResyncSamples = kSampleRate / 5;            // 200 ms off = restart playout
constexpr double kQuietDb = -45.0;
constexpr int kQuietWaitMax = 2 * kSampleRate; // slip in loud audio after 2 s without a quiet block
constexpr int kCatchUpSamples = kSampleRate / 25;  // 40 ms too deep: drop silent blocks
constexpr float kSilentPeak = 0.001F;             // −60 dBFS
constexpr int kMaxSyncSamples = kSampleRate * 2 / 5; // 400 ms more depth for the lip sync
constexpr int kFreshSamples = 3 * kSampleRate;       // until then the lip sync may jump

float peakOf(std::deque<float>::const_iterator begin, std::deque<float>::const_iterator end)
{
    float peak = 0;
    for (; begin != end; ++begin)
    {
        peak = std::max(peak, std::fabs(*begin));
    }
    return peak;
}
} // namespace

JitterBuffer::JitterBuffer(int minMs, int maxMs)
    : minSamples_(kSampleRate * minMs / 1000), maxSamples_(kSampleRate * maxMs / 1000), jitterTarget_(kSampleRate * minMs / 1000),
      target_(kSampleRate * minMs / 1000)
{
    stats_.targetMs = minMs;
}

std::int64_t JitterBuffer::unwrap(std::uint32_t ts)
{
    if (!haveRef_)
    {
        haveRef_ = true;
        lastTs32_ = ts;
        tsBase_ = 0;
        return static_cast<std::int64_t>(ts);
    }
    auto const delta = static_cast<std::int32_t>(ts - lastTs32_);
    std::int64_t const value = static_cast<std::int64_t>(lastTs32_) + tsBase_ + delta;
    if (delta > 0)
    {
        if (ts < lastTs32_)
        {
            tsBase_ += 1LL << 32;
        }
        lastTs32_ = ts;
    }
    return value;
}

void JitterBuffer::updateTarget(std::int64_t arrivalSamples, std::int64_t ts)
{
    transits_.emplace_back(arrivalSamples, arrivalSamples - ts);
    while (!transits_.empty() && arrivalSamples - transits_.front().first > kWindowSamples)
    {
        transits_.pop_front();
    }
    // Recomputed every 25 packets (0.5 s at 20 ms): the 1st to 99th percentile of the transit
    // times, so one late packet (a consumer just set up, a stall) does not set the target for 10 s.
    if (++targetCountdown_ < 25 && transits_.size() > 1)
    {
        return;
    }
    targetCountdown_ = 0;
    std::vector<std::int64_t> sorted;
    sorted.reserve(transits_.size());
    for (auto const& t : transits_)
    {
        sorted.push_back(t.second);
    }
    std::sort(sorted.begin(), sorted.end());
    auto const lo = sorted[sorted.size() / 100];
    auto const hi = sorted[sorted.size() - 1 - sorted.size() / 100];
    jitterTarget_ = static_cast<int>(std::clamp<std::int64_t>(hi - lo + frameSamples_, minSamples_, maxSamples_));
    stats_.targetMs = jitterTarget_ * 1000.0 / kSampleRate;
}

void JitterBuffer::restart(std::int64_t newestTs)
{
    play_ = newestTs - target_;
    pcm_.clear();
    for (auto it = packets_.begin(); it != packets_.end();)
    {
        it = it->first < play_ ? packets_.erase(it) : std::next(it);
    }
    depth_ = target_;
    concealedRun_ = kMaxConcealFrames; // no concealment before the first real packet
    started_ = true;
}

void JitterBuffer::push(std::uint16_t sequence, std::uint32_t timestamp, std::uint8_t const* payload, std::size_t size, std::int64_t arrivalSamples)
{
    ++stats_.packets;
    if (haveSeq_)
    {
        auto const step = static_cast<std::int16_t>(static_cast<std::uint16_t>(sequence - lastSeq_));
        if (step > 1 && step < 1000)
        {
            stats_.lost += static_cast<std::uint64_t>(step - 1);
        }
        if (step > 0)
        {
            lastSeq_ = sequence;
        }
        else if (step < 0 && stats_.lost > 0)
        {
            --stats_.lost; // a reordered packet arrived after all
        }
    }
    else
    {
        haveSeq_ = true;
        lastSeq_ = sequence;
    }
    auto const ts = unwrap(timestamp);
    int const samples = OpusDecoder::packetSamples(payload, size);
    if (samples > 0)
    {
        frameSamples_ = samples;
    }
    updateTarget(arrivalSamples, ts);
    bool const wasIdle = !started_ || idleSamples_ >= kIdleSamples;
    newest_ = std::max(newest_, ts);
    idleSamples_ = 0;
    if (wasIdle)
    {
        packets_.clear();
        packets_.emplace(ts, std::vector<std::uint8_t>(payload, payload + size));
        newest_ = ts;
        restart(ts);
        if (stats_.packets > 1)
        {
            ++stats_.resyncs;
        }
        return;
    }
    if (ts > newest_ + kResyncSamples + maxSamples_ || ts + kResyncSamples + maxSamples_ < play_)
    {
        // A jump in the sender's time line (a new producer, a restarted sender).
        packets_.clear();
        packets_.emplace(ts, std::vector<std::uint8_t>(payload, payload + size));
        newest_ = ts;
        restart(ts);
        ++stats_.resyncs;
        return;
    }
    std::int64_t const decodedUpTo = play_ + static_cast<std::int64_t>(pcm_.size() / kChannels);
    if (ts < decodedUpTo)
    {
        ++stats_.late;
        return;
    }
    if (!packets_.emplace(ts, std::vector<std::uint8_t>(payload, payload + size)).second)
    {
        ++stats_.duplicates;
    }
}

// Decodes until pcm_ holds audio up to RTP time `upTo` (exclusive). False if there is nothing at
// all to play (only silence).
bool JitterBuffer::fill(std::int64_t upTo)
{
    bool real = false;
    while (true)
    {
        std::int64_t const next = play_ + static_cast<std::int64_t>(pcm_.size() / kChannels);
        if (next >= upTo)
        {
            break;
        }
        auto it = packets_.find(next);
        if (it == packets_.end())
        {
            // A packet that starts inside the gap's frame (an odd frame size): take it.
            auto const after = packets_.lower_bound(next);
            if (after != packets_.end() && after->first < next + frameSamples_ && after->first > next)
            {
                // Pad with silence up to it so the time line stays exact.
                auto const pad = after->first - next;
                pcm_.insert(pcm_.end(), static_cast<std::size_t>(pad * kChannels), 0.0F);
                continue;
            }
        }
        if (it != packets_.end())
        {
            int const n = decoder_.decode(it->second.data(), it->second.size(), decoded_);
            packets_.erase(it);
            if (n > 0)
            {
                pcm_.insert(pcm_.end(), decoded_.begin(), decoded_.end());
                concealedRun_ = 0;
                real = true;
                continue;
            }
        }
        // Missing: conceal while a packet may still follow, else silence up to the next packet.
        auto const after = packets_.lower_bound(next);
        // Conceal at most 5 frames after real audio (also at the end of a talk spurt: Opus PLC fades).
        if (concealedRun_ < kMaxConcealFrames)
        {
            int const n = decoder_.conceal(frameSamples_, decoded_);
            if (n > 0)
            {
                pcm_.insert(pcm_.end(), decoded_.begin(), decoded_.end());
                ++concealedRun_;
                ++stats_.concealed;
                real = true;
                continue;
            }
        }
        std::int64_t const until = after != packets_.end() ? std::min(after->first, upTo) : upTo;
        if (until <= next)
        {
            break; // cannot happen (lower_bound, loop condition); never insert a negative count
        }
        pcm_.insert(pcm_.end(), static_cast<std::size_t>((until - next) * kChannels), 0.0F);
    }
    return real;
}

// Moves the playout point: forward over audio that is not played, or back, which plays silence first.
void JitterBuffer::step(std::int64_t samples)
{
    if (samples > 0)
    {
        fill(play_ + samples);
        pcm_.erase(pcm_.begin(), pcm_.begin() + static_cast<std::ptrdiff_t>(std::min(pcm_.size(), static_cast<std::size_t>(samples * kChannels))));
    }
    else
    {
        pcm_.insert(pcm_.begin(), static_cast<std::size_t>(-samples * kChannels), 0.0F);
    }
    play_ += samples;
    depth_ -= static_cast<double>(samples);
}

bool JitterBuffer::pull(int frames, float gain, float* mix)
{
    auto const syncTo = std::exchange(syncTo_, std::nullopt);
    idleSamples_ += frames;
    bool const idle = !started_ || idleSamples_ >= kIdleSamples;
    stats_.active = !idle;
    if (idle)
    {
        if (started_ && idleSamples_ >= kIdleSamples)
        {
            packets_.clear();
            pcm_.clear();
        }
        stats_.depthMs = 0;
        stats_.syncDelayMs = 0;
        playedSamples_ = 0;
        return false;
    }

    // The lip sync asks for a playout point: as a depth, never below what the network needs.
    target_ = jitterTarget_;
    if (syncTo)
    {
        double const asked = depth_ + static_cast<double>(play_ - *syncTo);
        target_ = static_cast<int>(std::clamp(asked, static_cast<double>(jitterTarget_), static_cast<double>(jitterTarget_ + kMaxSyncSamples)));
        if (auto const jump = std::llround(depth_ - target_); playedSamples_ < kFreshSamples && std::llabs(jump) > kSlipThreshold)
        {
            step(jump);
        }
    }
    playedSamples_ = std::min(playedSamples_ + frames, kFreshSamples);
    stats_.syncDelayMs = (target_ - jitterTarget_) * 1000.0 / kSampleRate;

    // Depth = audio held ahead of the playout point (decoded and still in packets). Only measured
    // while packets flow: at the end of a talk spurt the depth runs down on purpose.
    bool const flowing = idleSamples_ <= 2 * frameSamples_ + frames;
    if (flowing)
    {
        std::int64_t const ahead = newest_ + frameSamples_ - play_;
        depth_ += 0.02 * (static_cast<double>(ahead) - depth_);
        if (ahead > target_ + kResyncSamples || ahead < jitterTarget_ - kResyncSamples)
        {
            restart(newest_);
            ++stats_.resyncs;
        }
    }
    stats_.depthMs = depth_ * 1000.0 / kSampleRate;

    // Drift: read one sample more (too deep) or less (too shallow) per 100.
    int slip = 0;
    double const error = depth_ - target_;
    if (flowing && std::fabs(error) > (syncTo ? kSyncThreshold : kSlipThreshold))
    {
        slip = error > 0 ? std::max(1, frames / 100) : -std::max(1, frames / 100);
    }
    if (syncTo && flowing && error < -kCatchUpSamples)
    {
        // Far too early for the picture: stay on a silent block, which plays once more.
        fill(play_ + frames);
        auto const block = static_cast<std::ptrdiff_t>(std::min(pcm_.size(), static_cast<std::size_t>(frames * kChannels)));
        if (peakOf(pcm_.begin(), pcm_.begin() + block) < kSilentPeak)
        {
            depth_ += frames;
            stats_.slips += static_cast<std::uint64_t>(frames);
            return true;
        }
    }
    // Decode enough for both outcomes: the slip may be dropped below (loud audio), and then the
    // block plays `frames` samples even when it planned fewer.
    int const inFrames = frames + std::max(slip, 0);
    fill(play_ + inFrames);
    block_.assign(pcm_.begin(), pcm_.begin() + static_cast<std::ptrdiff_t>(std::min(pcm_.size(), static_cast<std::size_t>(inFrames * kChannels))));
    block_.resize(static_cast<std::size_t>(inFrames * kChannels), 0.0F);
    if (slip != 0)
    {
        auto const level = measure(block_.data(), block_.size());
        quietWaitSamples_ += frames;
        if (level.rmsDb > kQuietDb && quietWaitSamples_ < kQuietWaitMax)
        {
            // Loud: wait for a quiet block (up to 2 s) and play this one at normal speed.
            slip = 0;
            block_.resize(static_cast<std::size_t>(frames * kChannels));
        }
        else
        {
            stats_.slips += static_cast<std::uint64_t>(std::abs(slip));
        }
    }
    else
    {
        // Back on target: the next correction waits for a quiet block again.
        quietWaitSamples_ = 0;
    }
    // Far too deep (the target dropped, a burst arrived) and silent: drop a whole silent block.
    // Nothing audible is lost; the 1-in-100 rule above is for audio that can be heard.
    int const used = frames + slip; // samples this block takes from pcm_ (pcm_ holds at least that)
    if (flowing && error > kCatchUpSamples && slip >= 0)
    {
        std::int64_t const extra = std::min<std::int64_t>(frames, static_cast<std::int64_t>(error) - kSlipThreshold);
        fill(play_ + used + extra);
        auto const from = std::min(pcm_.size(), static_cast<std::size_t>(used * kChannels));
        auto const to = std::min(pcm_.size(), from + static_cast<std::size_t>(extra * kChannels));
        auto const begin = pcm_.begin() + static_cast<std::ptrdiff_t>(from);
        auto const end = pcm_.begin() + static_cast<std::ptrdiff_t>(to);
        if (peakOf(pcm_.begin(), end) < kSilentPeak && to - from == static_cast<std::size_t>(extra * kChannels))
        {
            pcm_.erase(begin, end);
            play_ += extra;
            depth_ -= static_cast<double>(extra);
            stats_.slips += static_cast<std::uint64_t>(extra);
        }
    }
    if (slip == 0)
    {
        for (int i = 0; i < frames * kChannels; ++i)
        {
            mix[i] += gain * block_[static_cast<std::size_t>(i)];
        }
    }
    else
    {
        // Resample `used` input samples onto `frames` output samples, linearly.
        double const step = static_cast<double>(used - 1) / static_cast<double>(std::max(1, frames - 1));
        for (int i = 0; i < frames; ++i)
        {
            double const pos = i * step;
            int const a = static_cast<int>(pos);
            int const b = std::min(a + 1, used - 1);
            float const t = static_cast<float>(pos - a);
            for (int c = 0; c < kChannels; ++c)
            {
                float const va = block_[static_cast<std::size_t>(a * kChannels + c)];
                float const vb = block_[static_cast<std::size_t>(b * kChannels + c)];
                mix[i * kChannels + c] += gain * (va + t * (vb - va));
            }
        }
    }
    // Never erase past the end (that corrupts the deque); a shortfall plays as silence above and
    // the time line still moves on by `used`.
    auto const take = std::min(pcm_.size(), static_cast<std::size_t>(used * kChannels));
    pcm_.erase(pcm_.begin(), pcm_.begin() + static_cast<std::ptrdiff_t>(take));
    play_ += used;
    return true;
}
} // namespace ttb
