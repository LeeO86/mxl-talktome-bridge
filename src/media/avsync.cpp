#include "media/avsync.hpp"

#include <algorithm>
#include <cstdlib>
#include <vector>

namespace ttb
{
namespace
{
constexpr std::int64_t kMs = 1'000'000;
constexpr std::size_t kReports = 9;
constexpr std::int64_t kClockJumpNs = 1000 * kMs; // farther apart: the sender's clock or stream started again
constexpr std::int64_t kWindowNs = 10'000 * kMs;
constexpr std::int64_t kFirstWindowNs = 2000 * kMs;
constexpr std::int64_t kComputeEveryNs = 500 * kMs;
constexpr std::int64_t kSideTimeoutNs = 2000 * kMs;
// A later playout is taken at once, an earlier one only when it is worth a jump and holds for a while.
constexpr std::int64_t kLowerNs = 12 * kMs;
constexpr std::int64_t kLowerAfterNs = 5000 * kMs;
constexpr std::int64_t kFarNs = 50 * kMs; // more than a frame at 24 fps: not a matter of whole grains
} // namespace

void SenderClock::add(std::int64_t ntpNs, std::int64_t mediaNs)
{
    auto const offset = ntpNs - mediaNs;
    if (!offsets_.empty() && std::llabs(offset - offsets_.back()) > kClockJumpNs)
    {
        offsets_.clear();
    }
    offsets_.push_back(offset);
    if (offsets_.size() > kReports)
    {
        offsets_.pop_front();
    }
}

std::optional<std::int64_t> SenderClock::offset() const
{
    if (offsets_.empty())
    {
        return std::nullopt;
    }
    std::vector<std::int64_t> sorted(offsets_.begin(), offsets_.end());
    auto const middle = sorted.begin() + static_cast<std::ptrdiff_t>(sorted.size() / 2);
    std::nth_element(sorted.begin(), middle, sorted.end());
    return *middle;
}

void ArrivalWindow::add(std::int64_t nowNs, std::int64_t readyOffsetNs)
{
    if (!arrivals_.empty() && std::llabs(readyOffsetNs - arrivals_.back().second) > 2 * kClockJumpNs)
    {
        arrivals_.clear(); // the sender's media time jumped
        need_.reset();
    }
    startNs_ = arrivals_.empty() ? nowNs : startNs_;
    arrivals_.emplace_back(nowNs, readyOffsetNs);
    auto const window = std::clamp((nowNs - startNs_) / 2, kFirstWindowNs, kWindowNs);
    while (nowNs - arrivals_.front().first > window)
    {
        arrivals_.pop_front();
    }
    // In the first second every picture counts, then twice a second is enough.
    if (!need_ || arrivals_.size() < 30 || nowNs - computedNs_ >= kComputeEveryNs)
    {
        computedNs_ = nowNs;
        compute();
    }
}

void ArrivalWindow::compute()
{
    std::vector<std::int64_t> sorted;
    sorted.reserve(arrivals_.size());
    for (auto const& entry : arrivals_)
    {
        sorted.push_back(entry.second);
    }
    auto const rank = sorted.begin() + static_cast<std::ptrdiff_t>(sorted.size() - 1 - sorted.size() / 50);
    std::nth_element(sorted.begin(), rank, sorted.end());
    need_ = *rank;
}

bool AvSync::alive(Side const& side, std::int64_t nowNs)
{
    return side.atNs != 0 && nowNs - side.atNs < kSideTimeoutNs;
}

std::int64_t AvSync::video(std::int64_t nowNs, std::int64_t needNs, std::optional<std::int64_t> clockNs)
{
    std::lock_guard const lock(mu_);
    std::int64_t want = needNs;
    if (alive(audio_, nowNs) && audio_.clockNs && clockNs)
    {
        // The offset at which the picture meets the sound that plays as early as it can.
        want = std::clamp(audio_.needNs - *audio_.clockNs + *clockNs, needNs, needNs + kMaxDelayNs);
    }
    bool const running = alive(video_, nowNs) && std::llabs(want - video_.playsNs) < 2 * kMaxDelayNs;
    std::int64_t plays = running ? video_.playsNs : want;
    if (want >= plays)
    {
        plays = want;
        lowerSinceNs_ = 0;
    }
    else if (plays - want < kLowerNs)
    {
        lowerSinceNs_ = 0;
    }
    else if (lowerSinceNs_ == 0)
    {
        lowerSinceNs_ = nowNs;
    }
    else if (nowNs - lowerSinceNs_ >= kLowerAfterNs)
    {
        plays = want;
        lowerSinceNs_ = 0;
    }
    if (plays != video_.playsNs && shownNs_)
    {
        *shownNs_ += plays - video_.playsNs;
    }
    video_ = {nowNs, needNs, plays, clockNs};
    return plays;
}

void AvSync::shown(std::int64_t offsetNs)
{
    std::lock_guard const lock(mu_);
    if (video_.atNs == 0 || std::llabs(offsetNs - video_.playsNs) > kFarNs)
    {
        shownNs_.reset(); // of the source before, or a picture that came late
        return;
    }
    auto const mean = videoShown();
    shownNs_ = std::llabs(offsetNs - mean) > kFarNs ? offsetNs : mean + (offsetNs - mean) / 32;
}

std::optional<std::int64_t> AvSync::audio(std::int64_t nowNs, std::int64_t needNs, std::int64_t playsNs, std::optional<std::int64_t> clockNs)
{
    std::lock_guard const lock(mu_);
    audio_ = {nowNs, needNs, playsNs, clockNs};
    if (!clockNs || !alive(video_, nowNs) || !video_.clockNs)
    {
        return std::nullopt;
    }
    return std::clamp(videoShown() - *video_.clockNs + *clockNs, needNs, needNs + kMaxDelayNs);
}

void AvSync::resetVideo()
{
    std::lock_guard const lock(mu_);
    video_ = {};
    shownNs_.reset();
    lowerSinceNs_ = 0;
}

AvSyncStatus AvSync::status(std::int64_t nowNs) const
{
    std::lock_guard const lock(mu_);
    AvSyncStatus s;
    if (!alive(video_, nowNs) || !alive(audio_, nowNs) || !video_.clockNs || !audio_.clockNs)
    {
        return s;
    }
    auto const ms = [](std::int64_t ns) { return static_cast<double>(ns) / kMs; };
    s.synced = true;
    s.audioDelayMs = ms(audio_.playsNs - audio_.needNs);
    s.videoDelayMs = ms(video_.playsNs - video_.needNs);
    s.errorMs = ms((audio_.playsNs - *audio_.clockNs) - (videoShown() - *video_.clockNs));
    auto const apart = (video_.needNs - *video_.clockNs) - (audio_.needNs - *audio_.clockNs);
    s.limited = std::llabs(apart) > kMaxDelayNs;
    return s;
}
} // namespace ttb
