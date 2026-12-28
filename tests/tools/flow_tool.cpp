// Test helper for the acceptance tests (SPECIFICATION.md §9): writes tone bursts into an MXL audio
// flow, or measures them on another flow.
//
//   ttb-flow-tool write <domain dir> <flow id> <seconds> [hz] [channels] [steady level dBFS]
//     Writes 48 kHz float32 (default: stereo): a tone during the first 300 ms of every TAI second,
//     silence otherwise; with a steady level the tone never stops. Creates the domain and the flow
//     if needed.
//   ttb-flow-tool write-video <domain dir> <flow id> <seconds> [WxH] [fps]
//     Writes v210 (default: 1080p50): grey with a white bar that moves one step per frame.
//     Both writers end cleanly on SIGTERM (MXL removes the flow); after SIGUSR1 the video writer
//     marks its grains as invalid.
//   ttb-flow-tool measure <domain dir> <flow id> <seconds> [threshold dBFS]
//     Reads the flow in 10 ms blocks for <seconds> and prints one JSON line: the seconds in which a
//     burst arrived, the median and max delay of its onset after the second boundary, the
//     longest gap in the flow, and the RMS level outside the bursts.
//   ttb-flow-tool lag <domain dir> <flow id> <seconds>
//     Looks every 0.5 ms how far the flow's head is behind now and prints one JSON line. A writer of
//     10 ms blocks gives up to 10 ms and a little; late_blocks counts how often it passed 20 ms.
#include "mxl/domain.hpp"
#include "util/net.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

using namespace ttb;

namespace
{
Rate const kRate{48000, 1};
constexpr int kBlock = 480;
volatile std::sig_atomic_t gStop = 0;
volatile std::sig_atomic_t gInvalid = 0;

void sleepUntilIndex(std::uint64_t index)
{
    auto const target = grainTimeNs(kRate, index);
    auto const now = taiNowNs();
    if (target > now)
    {
        std::this_thread::sleep_for(std::chrono::nanoseconds(target - now));
    }
}

// The id of an existing domain, else the folder name (the test makes /Volumes/mxl/<uuid>).
std::string idOf(std::string const& dir)
{
    auto const slash = dir.find_last_of('/');
    for (auto const& domain : scanDomains(slash == std::string::npos ? "." : dir.substr(0, slash)))
    {
        if (domain.path == dir)
        {
            return domain.id;
        }
    }
    return slash == std::string::npos ? dir : dir.substr(slash + 1);
}

int write(std::string const& dir, std::string const& flow, int seconds, double hz, int channels, double steadyDb)
{
    MxlDomain domain(dir, idOf(dir), 200'000'000, true);
    MxlAudioWriter writer(domain, flow, "ttb test tone", "ttb-test:Audio", channels);
    std::uint64_t index = (grainIndexNow(kRate) / kBlock + 1) * kBlock;
    std::uint64_t const end = index + static_cast<std::uint64_t>(seconds) * 48000;
    std::vector<float> buf(static_cast<std::size_t>(kBlock * channels));
    bool const steady = steadyDb <= 0;
    double const peak = steady ? std::sqrt(2.0) * std::pow(10.0, steadyDb / 20.0) : 0.25;
    while (index < end && gStop == 0)
    {
        sleepUntilIndex(index + kBlock);
        if (auto const now = grainIndexNow(kRate); now > index + 48000)
        {
            index = now / kBlock * kBlock; // was paused: go on at now
        }
        for (int i = 0; i < kBlock; ++i)
        {
            std::uint64_t const s = index + static_cast<std::uint64_t>(i);
            bool const on = steady || (s % 48000) < 14400; // 300 ms
            float const v = on ? static_cast<float>(peak * std::sin(2 * M_PI * hz * static_cast<double>(s % 48000) / 48000.0)) : 0.0F;
            std::fill_n(buf.begin() + i * channels, channels, v);
        }
        writer.write(index + kBlock, buf.data(), kBlock, channels);
        index += kBlock;
    }
    return 0;
}

int writeVideo(std::string const& dir, std::string const& flow, int seconds, int width, int height, int fps)
{
    MxlDomain domain(dir, idOf(dir), 200'000'000, true);
    VideoFormat format;
    format.width = width;
    format.height = height;
    format.rate.num = fps;
    format.rate.den = 1;
    MxlVideoWriter writer(domain, flow, "ttb test video", "ttb-test:Video", format);
    Rate const rate{fps, 1};
    std::size_t const stride = static_cast<std::size_t>((format.width + 47) / 48) * 128;
    std::vector<std::uint8_t> grain(stride * static_cast<std::size_t>(format.height));
    // One v210 block (6 pixels) of a grey level: Cb Y Cr / Y Cb Y / Cr Y Cb / Y Cr Y, 10 bit each.
    auto block = [](std::uint8_t* p, std::uint32_t y) {
        std::uint32_t const c = 512;
        std::uint32_t const w[4] = {c | (y << 10) | (c << 20), y | (c << 10) | (y << 20), c | (y << 10) | (c << 20), y | (c << 10) | (y << 20)};
        for (int k = 0; k < 4; ++k)
        {
            p[4 * k] = static_cast<std::uint8_t>(w[k]);
            p[4 * k + 1] = static_cast<std::uint8_t>(w[k] >> 8);
            p[4 * k + 2] = static_cast<std::uint8_t>(w[k] >> 16);
            p[4 * k + 3] = static_cast<std::uint8_t>(w[k] >> 24);
        }
    };
    std::uint64_t index = grainIndexNow(rate) + 1;
    std::uint64_t const end = index + static_cast<std::uint64_t>(seconds) * static_cast<std::uint64_t>(fps);
    while (index < end && gStop == 0)
    {
        auto const due = grainTimeNs(rate, index + 1);
        auto const now = taiNowNs();
        if (due > now)
        {
            std::this_thread::sleep_for(std::chrono::nanoseconds(due - now));
        }
        if (auto const head = grainIndexNow(rate); head > index + static_cast<std::uint64_t>(fps))
        {
            index = head; // was paused: go on at now
        }
        int const bar = static_cast<int>(index % 320);
        for (int row = 0; row < format.height; ++row)
        {
            auto* line = grain.data() + static_cast<std::size_t>(row) * stride;
            for (int b = 0; b < format.width / 6; ++b)
            {
                block(line + b * 16, (b >= bar && b < bar + 8) ? 940 : 300);
            }
        }
        writer.write(index, grain.data(), grain.size(), gInvalid != 0);
        ++index;
    }
    return 0;
}

int measure(std::string const& dir, std::string const& flow, int seconds, double thresholdDb)
{
    MxlDomain domain(dir, idOf(dir), 200'000'000, false);
    MxlAudioReader reader;
    for (int i = 0; i < 100 && !reader.open(domain, flow); ++i)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    if (!reader.isOpen())
    {
        std::printf("{\"error\":\"cannot open flow %s\"}\n", flow.c_str());
        return 2;
    }
    double const threshold = std::pow(10.0, thresholdDb / 20.0);
    std::uint64_t index = (grainIndexNow(kRate) / kBlock) * kBlock;
    std::uint64_t const end = index + static_cast<std::uint64_t>(seconds) * 48000;
    std::vector<float> buf;
    std::vector<double> delays;
    long lastSecond = -1;
    int missing = 0;
    int longestGap = 0;
    int gap = 0;
    double quietSum = 0;
    long quietCount = 0;
    while (index < end)
    {
        // Read 40 ms behind the head so the writer has finished the block.
        sleepUntilIndex(index + kBlock + 1920);
        if (!reader.read(index + kBlock, kBlock, 0, buf))
        {
            ++missing;
            ++gap;
            longestGap = std::max(longestGap, gap);
            index += kBlock;
            continue;
        }
        gap = 0;
        int const ch = reader.channels();
        long const second = static_cast<long>(index / 48000);
        for (int i = 0; i < kBlock; ++i)
        {
            float const v = buf[static_cast<std::size_t>(i * ch)];
            std::uint64_t const s = index + static_cast<std::uint64_t>(i);
            int const inSecondMs = static_cast<int>((s % 48000) / 48);
            if (std::fabs(v) > threshold && second != lastSecond && inSecondMs < 900)
            {
                delays.push_back(inSecondMs);
                lastSecond = second;
            }
            if (inSecondMs >= 600 && inSecondMs < 950)
            {
                quietSum += static_cast<double>(v) * v;
                ++quietCount;
            }
        }
        index += kBlock;
    }
    std::sort(delays.begin(), delays.end());
    double const median = delays.empty() ? -1 : delays[delays.size() / 2];
    double const maxDelay = delays.empty() ? -1 : delays.back();
    double const quietDb = quietCount == 0 || quietSum <= 0 ? -120 : 20 * std::log10(std::sqrt(quietSum / static_cast<double>(quietCount)));
    std::printf("{\"bursts\":%zu,\"seconds\":%d,\"median_delay_ms\":%.1f,\"max_delay_ms\":%.1f,\"missing_blocks\":%d,\"longest_gap_blocks\":%d,\"quiet_db\":%.1f}\n",
        delays.size(), seconds, median, maxDelay, missing, longestGap, quietDb);
    return 0;
}

int lag(std::string const& dir, std::string const& flow, int seconds)
{
    MxlDomain domain(dir, idOf(dir), 200'000'000, false);
    MxlAudioReader reader;
    if (!reader.open(domain, flow))
    {
        std::printf("{\"error\":\"cannot open flow %s\"}\n", flow.c_str());
        return 2;
    }
    double maxMs = 0;
    int late = 0;
    bool wasLate = false;
    auto const end = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    while (std::chrono::steady_clock::now() < end)
    {
        double const ms = (static_cast<double>(grainIndexNow(kRate)) - static_cast<double>(reader.head())) / 48.0;
        maxMs = std::max(maxMs, ms);
        late += ms > 20 && !wasLate ? 1 : 0;
        wasLate = ms > 20;
        std::this_thread::sleep_for(std::chrono::microseconds(500));
    }
    std::printf("{\"seconds\":%d,\"max_lag_ms\":%.1f,\"late_blocks\":%d}\n", seconds, maxMs, late);
    return 0;
}
} // namespace

int main(int argc, char** argv)
{
    if (argc < 5)
    {
        std::fprintf(stderr, "usage: ttb-flow-tool write|write-video|measure|lag <domain dir> <flow id> <seconds> [hz|threshold]\n");
        return 64;
    }
    std::string const cmd = argv[1];
    std::signal(SIGTERM, [](int) { gStop = 1; });
    std::signal(SIGUSR1, [](int) { gInvalid = 1; });
    try
    {
        if (cmd == "write")
        {
            return write(argv[2], argv[3], std::atoi(argv[4]), argc > 5 ? std::atof(argv[5]) : 1000.0, argc > 6 ? std::atoi(argv[6]) : 2,
                argc > 7 ? std::atof(argv[7]) : 1.0);
        }
        if (cmd == "write-video")
        {
            int width = 1920;
            int height = 1080;
            if (argc > 5)
            {
                std::sscanf(argv[5], "%dx%d", &width, &height);
            }
            return writeVideo(argv[2], argv[3], std::atoi(argv[4]), width, height, argc > 6 ? std::atoi(argv[6]) : 50);
        }
        if (cmd == "measure")
        {
            return measure(argv[2], argv[3], std::atoi(argv[4]), argc > 5 ? std::atof(argv[5]) : -30.0);
        }
        if (cmd == "lag")
        {
            return lag(argv[2], argv[3], std::atoi(argv[4]));
        }
    }
    catch (std::exception const& ex)
    {
        std::fprintf(stderr, "ttb-flow-tool: %s\n", ex.what());
        return 1;
    }
    std::fprintf(stderr, "unknown command %s\n", cmd.c_str());
    return 64;
}
