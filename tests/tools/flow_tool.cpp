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
//   ttb-flow-tool write-av <domain dir> <video flow id> <seconds> <audio flow id> [WxH] [fps] [busy]
//     Writes the test picture (colour bars, a white disc, a white field at the lower left) and a tone.
//     During the first 200 ms of every TAI second the field in the middle below is white and the tone is on.
//     "busy" fills the black part with a moving texture: work for the encoder and the decoder.
//   ttb-flow-tool measure-av <domain dir> <video flow id> <seconds> <audio flow id>
//     Prints one JSON line: grains read, missing, black and different from the one before; how long after
//     the second the white field and the tone begin; and the audio minus the video of each pair.
//   ttb-flow-tool snapshot <domain dir> <video flow id> 0
//     The newest grain as a picture on stdout (PPM, R'G'B' 8 bit full range, by BT.709).
//   ttb-flow-tool lag <domain dir> <flow id> <seconds>
//     Looks every 0.5 ms how far the flow's head is behind now and prints one JSON line. A writer of
//     10 ms blocks gives up to 10 ms and a little; late_blocks counts how often it passed 20 ms.
#include "mxl/domain.hpp"
#include "util/net.hpp"
#include "video/picture.hpp"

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

// The test picture as R'G'B', by the place in it (0..1). tests/integration/browser_sender.cjs draws the same.
struct Rgb
{
    double r;
    double g;
    double b;
};
Rgb patternAt(double x, double y, double aspect, bool flash)
{
    if (y < 0.5)
    {
        static Rgb const bars[8] = {{1, 1, 1}, {1, 1, 0}, {0, 1, 1}, {0, 1, 0}, {1, 0, 1}, {1, 0, 0}, {0, 0, 1}, {0.5, 0.5, 0.5}};
        return bars[std::min(7, static_cast<int>(x * 8))];
    }
    double const dx = (x - 0.8) * aspect;
    double const dy = y - 0.75;
    bool const disc = dx * dx + dy * dy < 0.15 * 0.15;
    bool const corner = x < 0.1 && y > 0.9;
    bool const middle = flash && x > 0.4 && x < 0.6 && y > 0.6 && y < 0.9;
    return disc || corner || middle ? Rgb{1, 1, 1} : Rgb{0, 0, 0};
}

std::vector<std::uint8_t> patternGrain(int width, int height, bool flash, int texture = 0)
{
    std::vector<std::uint16_t> y(static_cast<std::size_t>(width) * static_cast<std::size_t>(height));
    std::vector<std::uint16_t> cb(y.size() / 2);
    std::vector<std::uint16_t> cr(y.size() / 2);
    for (std::size_t i = 0; i < y.size(); ++i)
    {
        double const px = (static_cast<double>(i % static_cast<std::size_t>(width)) + 0.5) / width;
        double const py = (static_cast<double>(i / static_cast<std::size_t>(width)) + 0.5) / height;
        auto c = patternAt(px, py, static_cast<double>(width) / height, flash);
        if (texture > 0 && py > 0.5 && c.g == 0)
        {
            double const v = 0.5 + 0.25 * std::sin(px * 150 + texture) + 0.25 * std::sin(py * 170 + px * 60 - 2.0 * texture);
            c = {v, 1 - v, 0.5};
        }
        double const luma = 0.2126 * c.r + 0.7152 * c.g + 0.0722 * c.b;
        y[i] = static_cast<std::uint16_t>(std::lround(64 + 876 * luma));
        if (i % 2 == 0)
        {
            cb[i / 2] = static_cast<std::uint16_t>(std::lround(512 + 896 * (c.b - luma) / 1.8556));
            cr[i / 2] = static_cast<std::uint16_t>(std::lround(512 + 896 * (c.r - luma) / 1.5748));
        }
    }
    std::vector<std::uint8_t> out(v210Stride(width) * static_cast<std::size_t>(height));
    auto const w = static_cast<std::size_t>(width);
    writeV210({y.data(), cb.data(), cr.data(), w, w / 2}, {0, 0, width, height}, ColourTransform(YuvMatrix::Bt709, false), width, height, out.data());
    return out;
}

int writeAv(std::string const& dir, std::string const& videoFlow, std::string const& audioFlow, int seconds, int width, int height, int fps, bool busy)
{
    MxlDomain domain(dir, idOf(dir), 200'000'000, true);
    VideoFormat format;
    format.width = width;
    format.height = height;
    format.rate.num = fps;
    MxlVideoWriter video(domain, videoFlow, "ttb test picture", "ttb-av:Video", format);
    MxlAudioWriter audio(domain, audioFlow, "ttb test beep", "ttb-av:Audio", 2);
    std::vector<std::vector<std::uint8_t>> grains; // the plain picture, or 8 steps of the texture; each without and with the white field
    for (int i = 0; i < (busy ? 8 : 1); ++i)
    {
        grains.push_back(patternGrain(width, height, false, busy ? i + 1 : 0));
        grains.push_back(patternGrain(width, height, true, busy ? i + 1 : 0));
    }
    std::uint64_t index = (grainIndexNow(kRate) / kBlock + 1) * kBlock;
    std::uint64_t const end = index + static_cast<std::uint64_t>(seconds) * 48000;
    std::uint64_t grain = grainIndexNow(format.rate) + 1;
    std::vector<float> buf(kBlock * 2);
    for (; index < end && gStop == 0; index += kBlock)
    {
        sleepUntilIndex(index + kBlock);
        for (int i = 0; i < kBlock; ++i)
        {
            std::uint64_t const s = (index + static_cast<std::uint64_t>(i)) % 48000;
            buf[static_cast<std::size_t>(2 * i)] = buf[static_cast<std::size_t>(2 * i + 1)] =
                s < 9600 ? static_cast<float>(0.25 * std::sin(2 * M_PI * 1000 * static_cast<double>(s) / 48000)) : 0.0F;
        }
        audio.write(index + kBlock, buf.data(), kBlock, 2);
        for (; grainTimeNs(format.rate, grain) <= taiNowNs(); ++grain)
        {
            bool const flash = grain % static_cast<std::uint64_t>(fps) < static_cast<std::uint64_t>(fps) / 5;
            auto const& data = grains[grain / 2 % (grains.size() / 2) * 2 + (flash ? 1 : 0)];
            video.write(grain, data.data(), data.size(), false);
        }
    }
    return 0;
}

// The 10-bit Y of a v210 pixel.
int lumaAt(std::uint8_t const* v210, int width, int x, int row)
{
    int const index = 2 * x + 1; // of Cb Y Cr Y …
    auto const* p = v210 + static_cast<std::size_t>(row) * v210Stride(width) + index / 3 * 4;
    std::uint32_t const word = p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
    return static_cast<int>((word >> (10 * (index % 3))) & 0x3FF);
}

template <typename Reader>
bool openReader(Reader& reader, MxlDomain& domain, std::string const& flow)
{
    for (int i = 0; i < 100 && !reader.open(domain, flow); ++i)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    if (!reader.isOpen())
    {
        std::printf("{\"error\":\"cannot open flow %s\"}\n", flow.c_str());
    }
    return reader.isOpen();
}

int snapshot(std::string const& dir, std::string const& flow)
{
    MxlDomain domain(dir, idOf(dir), 200'000'000, false);
    MxlVideoReader reader;
    if (!openReader(reader, domain, flow))
    {
        return 2;
    }
    auto const format = reader.format();
    std::vector<std::uint8_t> grain;
    bool invalid = false;
    if (!reader.read(grainIndexNow(format.rate) - 2, 100'000'000, grain, &invalid) || invalid)
    {
        std::fprintf(stderr, "no grain\n");
        return 1;
    }
    std::printf("P6\n%d %d\n255\n", format.width, format.height);
    std::vector<unsigned char> line(static_cast<std::size_t>(format.width) * 3);
    for (int row = 0; row < format.height; ++row)
    {
        auto const* p = grain.data() + static_cast<std::size_t>(row) * v210Stride(format.width);
        auto const component = [&](int index) {
            auto const* w = p + index / 3 * 4;
            std::uint32_t const word = w[0] | (w[1] << 8) | (w[2] << 16) | (static_cast<std::uint32_t>(w[3]) << 24);
            return static_cast<int>((word >> (10 * (index % 3))) & 0x3FF);
        };
        for (int x = 0; x < format.width; ++x)
        {
            double const y = (component(2 * x + 1) - 64) / 876.0;
            double const pb = (component(x / 2 * 4) - 512) / 896.0;
            double const pr = (component(x / 2 * 4 + 2) - 512) / 896.0;
            double const r = y + 1.5748 * pr;
            double const b = y + 1.8556 * pb;
            double const g = (y - 0.2126 * r - 0.0722 * b) / 0.7152;
            int i = 0;
            for (double const v : {r, g, b})
            {
                line[static_cast<std::size_t>(3 * x + i++)] = static_cast<unsigned char>(std::lround(std::clamp(v, 0.0, 1.0) * 255));
            }
        }
        std::fwrite(line.data(), 1, line.size(), stdout);
    }
    return 0;
}

int measureAv(std::string const& dir, std::string const& videoFlow, std::string const& audioFlow, int seconds)
{
    MxlDomain domain(dir, idOf(dir), 200'000'000, false);
    MxlVideoReader video;
    MxlAudioReader audio;
    if (!openReader(video, domain, videoFlow) || !openReader(audio, domain, audioFlow))
    {
        return 2;
    }
    auto const format = video.format();
    std::uint64_t grain = grainIndexNow(format.rate);
    std::uint64_t index = grainIndexNow(kRate) / kBlock * kBlock;
    std::uint64_t const end = index + static_cast<std::uint64_t>(seconds) * 48000;
    long read = 0;
    long missing = 0;
    long black = 0;
    long changed = 0;
    std::vector<double> videoOn; // ms from the start
    std::vector<double> audioOn;
    double const startMs = static_cast<double>(grainTimeNs(kRate, index)) / 1e6;
    auto const msOf = [&](std::uint64_t ns) { return static_cast<double>(ns) / 1e6 - startMs; };
    bool lit = true;
    long quiet = 0;
    std::uint64_t last = 0;
    std::vector<float> buf;
    while (index < end && gStop == 0)
    {
        sleepUntilIndex(index + kBlock + 2880); // 60 ms behind, less than the history
        if (audio.read(index + kBlock, kBlock, 0, buf))
        {
            for (int i = 0; i < kBlock; ++i)
            {
                bool const loud = std::fabs(buf[static_cast<std::size_t>(i * audio.channels())]) > 0.03F;
                if (loud && quiet > 14'400) // after 300 ms of quiet
                {
                    audioOn.push_back(msOf(grainTimeNs(kRate, index + static_cast<std::uint64_t>(i))));
                }
                quiet = loud ? 0 : quiet + 1;
            }
        }
        index += kBlock;
        for (; grainTimeNs(format.rate, grain) <= grainTimeNs(kRate, index); ++grain)
        {
            std::uint8_t const* data = nullptr;
            std::size_t size = 0;
            bool invalid = false;
            if (!video.view(grain, 0, &data, &size, &invalid) || invalid)
            {
                ++missing;
                continue;
            }
            ++read;
            long field = 0;
            long all = 0;
            std::uint64_t sum = 1469598103934665603ULL;
            for (int i = 0; i < 400; ++i)
            {
                field += lumaAt(data, format.width, format.width * (45 + i % 20 / 2) / 100, format.height * (65 + i / 20) / 100);
                int const luma = lumaAt(data, format.width, format.width * (i % 20) / 20 + 7, format.height * (i / 20) / 20 + 7);
                all += luma;
                sum = (sum ^ static_cast<std::uint64_t>(luma)) * 1099511628211ULL;
            }
            for (int x = 0; x < format.width; x += 4)
            {
                // The line in which something moves in the picture of the browser.
                sum = (sum ^ static_cast<std::uint64_t>(lumaAt(data, format.width, x, format.height * 555 / 1000))) * 1099511628211ULL;
            }
            black += all / 400 <= 66 ? 1 : 0;
            changed += read > 1 && sum != last ? 1 : 0;
            last = sum;
            bool const on = field / 400 > 500;
            if (on && !lit)
            {
                videoOn.push_back(msOf(grainTimeNs(format.rate, grain)));
            }
            lit = on;
        }
    }
    std::vector<double> apart;
    for (double const v : videoOn)
    {
        auto const near = std::min_element(audioOn.begin(), audioOn.end(), [v](double a, double b) { return std::fabs(a - v) < std::fabs(b - v); });
        if (near != audioOn.end() && std::fabs(*near - v) < 500)
        {
            apart.push_back(*near - v);
        }
    }
    auto const summary = [](std::vector<double> values) {
        std::sort(values.begin(), values.end());
        char text[160];
        std::snprintf(text, sizeof(text), "{\"count\":%zu,\"min\":%.1f,\"median\":%.1f,\"max\":%.1f}", values.size(), values.empty() ? 0 : values.front(),
            values.empty() ? 0 : values[values.size() / 2], values.empty() ? 0 : values.back());
        return std::string(text);
    };
    auto const inSecond = [&](std::vector<double> values) {
        for (auto& v : values)
        {
            v = std::fmod(v + std::fmod(startMs, 1000.0), 1000.0);
        }
        return values;
    };
    std::printf("{\"format\":\"%s\",\"grains\":%ld,\"missing\":%ld,\"black\":%ld,\"changed\":%ld,\"video_ms\":%s,\"audio_ms\":%s,\"audio_minus_video_ms\":%s}\n",
        format.label().c_str(), read, missing, black, changed, summary(inSecond(videoOn)).c_str(), summary(inSecond(audioOn)).c_str(), summary(apart).c_str());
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
        std::fprintf(stderr, "usage: ttb-flow-tool write|write-video|write-av|measure|measure-av|snapshot|lag <domain dir> <flow id> <seconds> [hz|threshold]\n");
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
        if (cmd == "write-av" && argc > 5)
        {
            int width = 1920;
            int height = 1080;
            if (argc > 6)
            {
                std::sscanf(argv[6], "%dx%d", &width, &height);
            }
            return writeAv(argv[2], argv[3], argv[5], std::atoi(argv[4]), width, height, argc > 7 ? std::atoi(argv[7]) : 50,
                argc > 8 && std::string(argv[8]) == "busy");
        }
        if (cmd == "measure-av" && argc > 5)
        {
            return measureAv(argv[2], argv[3], argv[5], std::atoi(argv[4]));
        }
        if (cmd == "snapshot")
        {
            return snapshot(argv[2], argv[3]);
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
