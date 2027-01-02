#pragma once

#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <utility>

namespace ttb
{
// The words used here, all in nanoseconds:
//   media time      the RTP time of a stream, as nanoseconds from any origin
//   playout offset  MXL (TAI) time at which a piece of media is shown or heard, minus its media time. It
//                   stays the same while a stream plays without a repeat or a jump
//   clock offset    the sender's wall clock minus the media time, from the RTCP sender reports. It is what
//                   makes the media times of two streams comparable

// The clock offset of one RTP stream, from its sender reports: the middle one of the last nine, so that a
// single wrong one does not move the picture.
class SenderClock
{
public:
    void add(std::int64_t ntpNs, std::int64_t mediaNs);
    [[nodiscard]] std::optional<std::int64_t> offset() const;

private:
    std::deque<std::int64_t> offsets_;
};

// The playout offset a video stream needs so that its pictures are there in time: nearly the latest of
// the last 10 s, with 2 % left out (a stall must not delay the picture for 10 s). At the start of a stream
// it looks back less, 2 s: the first pictures come late and say nothing about the rest.
class ArrivalWindow
{
public:
    // `readyOffsetNs`: when the picture was ready (TAI) minus its media time.
    void add(std::int64_t nowNs, std::int64_t readyOffsetNs);
    [[nodiscard]] std::optional<std::int64_t> need() const { return need_; }

private:
    void compute();
    std::deque<std::pair<std::int64_t, std::int64_t>> arrivals_;
    std::optional<std::int64_t> need_;
    std::int64_t startNs_ = 0;
    std::int64_t computedNs_ = 0;
};

struct AvSyncStatus
{
    bool synced = false;       // both streams play, with sender reports
    bool limited = false;      // they are too far apart: kMaxDelayNs reached
    double audioDelayMs = 0;   // how much later the audio plays because of the video
    double videoDelayMs = 0;   // how much later the picture comes because of the audio
    double errorMs = 0;        // audio minus video on the MXL time line: above 0 the sound is late
};

// Lip sync between the feed video and the feed audio of one channel. Both sides say which playout offset
// they need; both get one that puts media of the same moment at the same MXL time: the later side sets
// it, the other one waits. The video thread and the audio engine call it from their threads.
class AvSync
{
public:
    // The most that one side waits for the other.
    static constexpr std::int64_t kMaxDelayNs = 400'000'000;

    // The video side, for every picture. Returns the playout offset to use.
    std::int64_t video(std::int64_t nowNs, std::int64_t needNs, std::optional<std::int64_t> clockNs);
    // The offset at which a new picture really was shown. Pictures go to whole grains, up to half a frame off;
    // the sound follows the mean of that.
    void shown(std::int64_t offsetNs);
    // The audio side, for every block. `playsNs`: the offset it has now. Returns the offset it should have,
    // nothing while there is no video or no sender report yet.
    std::optional<std::int64_t> audio(std::int64_t nowNs, std::int64_t needNs, std::int64_t playsNs, std::optional<std::int64_t> clockNs);
    // Another video stream starts, or none.
    void resetVideo();
    [[nodiscard]] AvSyncStatus status(std::int64_t nowNs) const;

private:
    struct Side
    {
        std::int64_t atNs = 0; // 0 = not there
        std::int64_t needNs = 0;
        std::int64_t playsNs = 0;
        std::optional<std::int64_t> clockNs;
    };
    [[nodiscard]] std::int64_t videoShown() const { return shownNs_.value_or(video_.playsNs); }
    [[nodiscard]] static bool alive(Side const& side, std::int64_t nowNs);

    mutable std::mutex mu_;
    Side video_;
    Side audio_;
    std::optional<std::int64_t> shownNs_;
    std::int64_t lowerSinceNs_ = 0;
};
} // namespace ttb
