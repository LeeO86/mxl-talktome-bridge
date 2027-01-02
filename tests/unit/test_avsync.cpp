#include "audio/jitter.hpp"
#include "media/avsync.hpp"

#include <doctest/doctest.h>

#include <cmath>
#include <vector>

using namespace ttb;

namespace
{
constexpr std::int64_t kMs = 1'000'000;
constexpr std::int64_t kTai = 1'800'000'000'000 * kMs;
constexpr std::int64_t kNtp = 4'000'000'000'000 * kMs;
} // namespace

TEST_CASE("clock offset: the middle of the last reports, a jump starts again")
{
    SenderClock c;
    CHECK_FALSE(c.offset());
    for (int i = 0; i < 9; ++i)
    {
        c.add(kNtp + i * 1000 * kMs + (i % 3) * kMs, i * 1000 * kMs);
    }
    CHECK(c.offset() == kNtp + kMs);
    c.add(kNtp + 9000 * kMs + 500 * kMs, 9000 * kMs); // one that is wrong
    CHECK(std::llabs(*c.offset() - kNtp) <= 2 * kMs);
    c.add(kNtp + 90'000 * kMs, 10'000 * kMs);
    CHECK(c.offset() == kNtp + 80'000 * kMs);
}

TEST_CASE("the video waits for nearly the latest picture")
{
    ArrivalWindow w;
    CHECK_FALSE(w.need());
    for (int i = 0; i < 500; ++i)
    {
        // 25 fps, 20 to 50 ms, and one stall of 300 ms.
        w.add(kTai + i * 40 * kMs, kTai + (i == 480 ? 300 : 20 + i % 31) * kMs);
    }
    CHECK(*w.need() >= kTai + 48 * kMs);
    CHECK(*w.need() <= kTai + 50 * kMs);
    // The first pictures come late.
    ArrivalWindow start;
    for (int i = 0; i < 80; ++i)
    {
        start.add(kTai + i * 40 * kMs, kTai + (i < 10 ? 400 - 30 * i : 20) * kMs);
        CHECK(*start.need() >= kTai + (i < 10 ? 130 : 20) * kMs);
    }
    CHECK(start.need() == kTai + 20 * kMs);
}

TEST_CASE("lip sync: the later side leads, within the limit")
{
    AvSync s;
    std::int64_t const videoClock = kNtp - 5000 * kMs; // the media times have other origins
    std::int64_t const audioClock = kNtp - 90'000 * kMs;
    // A need of d ms after the capture, as a playout offset. The TAI time of a capture is (NTP − kNtp) + kTai.
    auto const video = [&](std::int64_t now, std::int64_t d) { return s.video(kTai + now * kMs, videoClock - kNtp + kTai + d * kMs, videoClock) - (videoClock - kNtp + kTai); };
    auto const audio = [&](std::int64_t now, std::int64_t d, std::int64_t plays) {
        auto const wanted = s.audio(kTai + now * kMs, audioClock - kNtp + kTai + d * kMs, audioClock - kNtp + kTai + plays * kMs, audioClock);
        return wanted ? (*wanted - (audioClock - kNtp + kTai)) / kMs : -1;
    };
    CHECK(audio(0, 40, 40) == -1); // no video yet: nothing to do
    CHECK(video(1, 120) == 120 * kMs);
    CHECK(audio(2, 40, 40) == 120);
    CHECK(s.status(kTai + 3 * kMs).synced);
    CHECK(s.status(kTai + 3 * kMs).errorMs == doctest::Approx(-80));
    CHECK(audio(10, 40, 120) == 120);
    CHECK(s.status(kTai + 11 * kMs).errorMs == doctest::Approx(0));
    CHECK(s.status(kTai + 11 * kMs).audioDelayMs == doctest::Approx(80));
    // The video comes earlier: only after a while, then the audio too.
    CHECK(video(20, 60) == 120 * kMs);
    for (int t = 100; t < 5000; t += 100)
    {
        CHECK(video(t, 60) == 120 * kMs);
        audio(t, 40, 120);
    }
    CHECK(video(5200, 60) == 60 * kMs);
    CHECK(audio(5201, 40, 120) == 60);
    // The audio is later than the video: the picture waits.
    audio(5300, 150, 150);
    CHECK(video(5310, 60) == 150 * kMs);
    CHECK(s.status(kTai + 5311 * kMs).videoDelayMs == doctest::Approx(90));
    // Too far apart: as much as is allowed.
    CHECK(video(5400, 700) == 700 * kMs);
    CHECK(audio(5401, 100, 100) == 500);
    CHECK(s.status(kTai + 5402 * kMs).limited);
    // No picture any more: the audio goes its own way.
    CHECK(audio(8000, 40, 120) == -1);
    CHECK_FALSE(s.status(kTai + 8000 * kMs).synced);
}

TEST_CASE("lip sync: the sound follows the grains that the pictures got")
{
    AvSync s;
    s.shown(5); // no video yet
    CHECK(s.video(kTai, 100 * kMs, kNtp) == 100 * kMs);
    CHECK(s.audio(kTai, 0, 0, kNtp) == 100 * kMs);
    for (int i = 0; i < 300; ++i)
    {
        s.shown(92 * kMs); // always the grain 8 ms earlier
    }
    CHECK(std::llabs(*s.audio(kTai, 0, 0, kNtp) - 92 * kMs) < kMs);
    for (int i = 0; i < 300; ++i)
    {
        s.shown((90 + i % 21) * kMs); // all over the grid: the mean
    }
    CHECK(std::llabs(*s.audio(kTai, 0, 0, kNtp) - 100 * kMs) < 5 * kMs);
    s.shown(500 * kMs); // a late one does not count
    CHECK(s.audio(kTai, 0, 0, kNtp) == 100 * kMs);
}

TEST_CASE("lip sync without sender reports leaves both alone")
{
    AvSync s;
    CHECK(s.video(kTai, 500, std::nullopt) == 500);
    CHECK_FALSE(s.audio(kTai + 1, 100, 100, kNtp));
    CHECK(s.video(kTai + 2, 600, kNtp) == 100 - kNtp + kNtp + 500); // the audio needs less
    CHECK(s.audio(kTai + 3, 100, 100, kNtp) == 600);
}

namespace
{
// Plays `ms` of a stream through a jitter buffer that is told to be `delay` samples behind the sender.
// Returns the longest run without sound and how far behind it is at the end.
struct Played
{
    std::int64_t behind;
    int gap;
};
Played play(JitterBuffer& j, ttb::OpusEncoder& encoder, std::int64_t& now, int ms, std::int64_t delay, bool silent)
{
    std::vector<float> pcm(1920);
    std::vector<float> out(960);
    int gap = 0;
    int longest = 0;
    for (int t = 0; t < ms; t += 10, now += 480)
    {
        if (now % 960 == 0)
        {
            for (int i = 0; i < 960; ++i)
            {
                float const v = silent ? 0.0F : 0.3F * static_cast<float>(std::sin(2 * M_PI * 440 * static_cast<double>(now + i) / 48000));
                pcm[static_cast<std::size_t>(2 * i)] = pcm[static_cast<std::size_t>(2 * i + 1)] = v;
            }
            auto const packet = encoder.encode(pcm.data());
            j.push(static_cast<std::uint16_t>(now / 960), static_cast<std::uint32_t>(now), packet.data(), packet.size(), now + 960);
        }
        if (delay >= 0)
        {
            j.syncTo(now + 960 - delay);
        }
        std::fill(out.begin(), out.end(), 0.0F);
        j.pull(480, 1.0F, out.data());
        float peak = 0;
        for (float const v : out)
        {
            peak = std::max(peak, std::fabs(v));
        }
        gap = peak < 0.01F ? gap + 10 : 0;
        longest = std::max(longest, gap);
    }
    return {now + 960 - j.playPosition(), longest};
}
} // namespace

TEST_CASE("the jitter buffer follows the lip sync")
{
    ttb::OpusEncoder encoder(20, 96000);
    JitterBuffer j;
    std::int64_t now = 960;
    auto const natural = play(j, encoder, now, 1000, -1, false).behind;
    CHECK(natural < 48 * 60);
    CHECK(j.stats().syncDelayMs == 0);
    // In the first 3 s it moves at once.
    auto const early = play(j, encoder, now, 500, 48 * 150, false);
    CHECK(std::llabs(early.behind - 48 * 150) <= 48 * 6);
    CHECK(j.stats().syncDelayMs > 80);
    // Later it goes slowly, and nobody hears a gap.
    play(j, encoder, now, 3000, 48 * 150, false);
    auto const later = play(j, encoder, now, 14'000, 48 * 250, false);
    CHECK(std::llabs(later.behind - 48 * 250) <= 48 * 6);
    CHECK(later.gap == 0);
    // Without sound it is fast in both directions.
    CHECK(std::llabs(play(j, encoder, now, 500, 48 * 100, true).behind - 48 * 100) <= 48 * 41);
    CHECK(std::llabs(play(j, encoder, now, 500, 48 * 250, true).behind - 48 * 250) <= 48 * 41);
    // Never below what the network needs, never above the limit.
    CHECK(std::llabs(play(j, encoder, now, 12'000, 0, true).behind - natural) <= 48 * 20);
    CHECK(play(j, encoder, now, 12'000, 48 * 2000, true).behind <= 48 * 480);
    CHECK(j.stats().syncDelayMs == doctest::Approx(400));
    CHECK(j.stats().lost == 0);
}
