#include "video/feed.hpp"

#include "mxl/domain.hpp"
#include "rtp/h264.hpp"
#include "rtp/rtp.hpp"
#include "util/heartbeat.hpp"
#include "util/logging.hpp"
#include "util/net.hpp"

#include <chrono>
#include <condition_variable>
#include <cstring>
#include <map>
#include <thread>
#include <vector>

#ifndef TTB_WITH_VIDEO
#define TTB_WITH_VIDEO 0
#endif

#if TTB_WITH_VIDEO
extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavutil/imgutils.h>
#include <libavutil/opt.h>
#include <libswscale/swscale.h>
}
#endif

namespace ttb
{
namespace
{
constexpr int kOutWidth = 1280;
constexpr int kOutHeight = 720;
// Without a new picture for this long the slate replaces the last one.
constexpr int kPictureTimeoutMs = 1000;
} // namespace

struct FeedVideo::Impl
{
    EnvConfig env;
    SourceFn source;
    Target target;
    std::atomic<bool> running{false};
    std::atomic<bool> keyframe{true};
    mutable std::mutex mu;
    std::condition_variable endedCv;
    bool ended = true; // the thread is gone (mu)
    std::string port;
    FeedVideoStats stats;
    Heartbeat beat;
    explicit Impl(std::string const& name) : port(name), beat("feed video of " + name) {}
    void run();
};

FeedVideo::FeedVideo(EnvConfig const& env, std::string const& port, SourceFn source) : impl_(std::make_shared<Impl>(port))
{
    impl_->env = env;
    impl_->source = std::move(source);
}

FeedVideo::~FeedVideo()
{
    requestStop();
}

bool FeedVideo::available()
{
    return TTB_WITH_VIDEO != 0;
}

void FeedVideo::start(Target const& target)
{
    impl_->target = target;
    impl_->running.store(true);
    impl_->ended = false;
    std::thread([impl = impl_] {
        impl->run();
        std::lock_guard const lock(impl->mu);
        impl->ended = true;
        impl->endedCv.notify_all();
    }).detach();
}

void FeedVideo::requestStop()
{
    // The thread ends its heartbeat itself: one that hangs stays visible on /livez.
    impl_->running.store(false);
}

bool FeedVideo::stop(int limitMs)
{
    requestStop();
    std::unique_lock lock(impl_->mu);
    if (!impl_->endedCv.wait_for(lock, std::chrono::milliseconds(limitMs), [this] { return impl_->ended; }))
    {
        log::error("feed_video_hangs", {{"port", impl_->port}});
        return false;
    }
    impl_->stats.state = "idle";
    return true;
}

FeedVideoStats FeedVideo::stats() const
{
    std::lock_guard const lock(impl_->mu);
    return impl_->stats;
}

#if !TTB_WITH_VIDEO
void FeedVideo::Impl::run()
{
    std::lock_guard const lock(mu);
    stats.state = "error";
    stats.error = "built without FFmpeg: no feed video";
}
#else
namespace
{
// v210 (10-bit 4:2:2, 6 pixels in 16 bytes) to 8-bit planar 4:2:2: Y w×h, Cb and Cr (w/2)×h.
void v210ToYuv422p8(std::uint8_t const* src, int width, int height, std::uint8_t* y, std::uint8_t* u, std::uint8_t* v)
{
    std::size_t const stride = static_cast<std::size_t>((width + 47) / 48) * 128;
    for (int row = 0; row < height; ++row)
    {
        auto const* line = src + static_cast<std::size_t>(row) * stride;
        std::uint8_t* yo = y + static_cast<std::size_t>(row) * width;
        std::uint8_t* uo = u + static_cast<std::size_t>(row) * (width / 2);
        std::uint8_t* vo = v + static_cast<std::size_t>(row) * (width / 2);
        int x = 0;
        for (int block = 0; x + 6 <= width; ++block, x += 6)
        {
            std::uint32_t w[4];
            for (int k = 0; k < 4; ++k)
            {
                auto const* p = line + block * 16 + k * 4;
                w[k] = static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) | (static_cast<std::uint32_t>(p[2]) << 16) |
                       (static_cast<std::uint32_t>(p[3]) << 24);
            }
            auto c = [](std::uint32_t word, int shift) { return static_cast<std::uint8_t>(((word >> shift) & 0x3FF) >> 2); };
            uo[x / 2] = c(w[0], 0);
            yo[x] = c(w[0], 10);
            vo[x / 2] = c(w[0], 20);
            yo[x + 1] = c(w[1], 0);
            uo[x / 2 + 1] = c(w[1], 10);
            yo[x + 2] = c(w[1], 20);
            vo[x / 2 + 1] = c(w[2], 0);
            yo[x + 3] = c(w[2], 10);
            uo[x / 2 + 2] = c(w[2], 20);
            yo[x + 4] = c(w[3], 0);
            vo[x / 2 + 2] = c(w[3], 10);
            yo[x + 5] = c(w[3], 20);
        }
    }
}

struct Encoder
{
    AVCodecContext* ctx = nullptr;
    AVFrame* frame = nullptr;
    AVPacket* packet = nullptr;
    std::string name;
    int fps = 25;
    std::int64_t pts = 0;

    ~Encoder()
    {
        av_packet_free(&packet);
        av_frame_free(&frame);
        avcodec_free_context(&ctx);
    }

    bool open(std::string const& codecName, int framesPerSecond, int bitrateKbps)
    {
        AVCodec const* codec = avcodec_find_encoder_by_name(codecName.c_str());
        if (codec == nullptr)
        {
            return false;
        }
        ctx = avcodec_alloc_context3(codec);
        fps = framesPerSecond;
        ctx->width = kOutWidth;
        ctx->height = kOutHeight;
        ctx->time_base = AVRational{1, fps};
        ctx->framerate = AVRational{fps, 1};
        ctx->gop_size = fps; // a keyframe about every second (F5)
        ctx->max_b_frames = 0;
        ctx->bit_rate = static_cast<std::int64_t>(bitrateKbps) * 1000;
        ctx->rc_max_rate = ctx->bit_rate;
        ctx->rc_buffer_size = static_cast<int>(ctx->bit_rate / 2);
        ctx->level = 31;
        bool const nvenc = codecName == "h264_nvenc";
        ctx->pix_fmt = nvenc ? AV_PIX_FMT_NV12 : AV_PIX_FMT_YUV420P;
        if (nvenc)
        {
            av_opt_set(ctx->priv_data, "preset", "p2", 0);
            av_opt_set(ctx->priv_data, "tune", "ull", 0);
            av_opt_set(ctx->priv_data, "profile", "baseline", 0);
            av_opt_set(ctx->priv_data, "rc", "cbr", 0);
            av_opt_set_int(ctx->priv_data, "zerolatency", 1, 0);
            av_opt_set_int(ctx->priv_data, "forced-idr", 1, 0);
        }
        else
        {
            av_opt_set(ctx->priv_data, "profile", "constrained_baseline", 0);
            av_opt_set(ctx->priv_data, "rc_mode", "bitrate", 0);
            av_opt_set_int(ctx->priv_data, "allow_skip_frames", 0, 0);
        }
        if (avcodec_open2(ctx, codec, nullptr) < 0)
        {
            avcodec_free_context(&ctx);
            return false;
        }
        frame = av_frame_alloc();
        frame->format = ctx->pix_fmt;
        frame->width = kOutWidth;
        frame->height = kOutHeight;
        if (av_frame_get_buffer(frame, 32) < 0)
        {
            return false;
        }
        packet = av_packet_alloc();
        name = codecName;
        return true;
    }

    // Encodes `frame` (already filled); hands each Annex B access unit to `out`.
    bool encode(bool keyframe, std::function<void(std::uint8_t const*, std::size_t)> const& out)
    {
        frame->pts = pts++;
        frame->pict_type = keyframe ? AV_PICTURE_TYPE_I : AV_PICTURE_TYPE_NONE;
        if (keyframe)
        {
            frame->flags |= AV_FRAME_FLAG_KEY;
        }
        else
        {
            frame->flags &= ~AV_FRAME_FLAG_KEY;
        }
        if (avcodec_send_frame(ctx, frame) < 0)
        {
            return false;
        }
        while (avcodec_receive_packet(ctx, packet) == 0)
        {
            out(packet->data, static_cast<std::size_t>(packet->size));
            av_packet_unref(packet);
        }
        return true;
    }
};

void fillBlack(AVFrame* frame)
{
    av_frame_make_writable(frame);
    for (int row = 0; row < frame->height; ++row)
    {
        std::memset(frame->data[0] + static_cast<std::ptrdiff_t>(row) * frame->linesize[0], 16, static_cast<std::size_t>(frame->width));
    }
    int const chromaRows = frame->height / 2;
    if (frame->format == AV_PIX_FMT_NV12)
    {
        for (int row = 0; row < chromaRows; ++row)
        {
            std::memset(frame->data[1] + static_cast<std::ptrdiff_t>(row) * frame->linesize[1], 128, static_cast<std::size_t>(frame->width));
        }
    }
    else
    {
        for (int plane = 1; plane <= 2; ++plane)
        {
            for (int row = 0; row < chromaRows; ++row)
            {
                std::memset(frame->data[plane] + static_cast<std::ptrdiff_t>(row) * frame->linesize[plane], 128, static_cast<std::size_t>(frame->width / 2));
            }
        }
    }
}
} // namespace

void FeedVideo::Impl::run()
{
    auto setState = [this](std::string const& state, std::string const& error = {}) {
        std::lock_guard const lock(mu);
        stats.state = state;
        stats.error = error;
    };
    UdpSocket socket;
    if (!socket.bind(0))
    {
        setState("error", "cannot open a UDP socket");
        return;
    }
    // Encoder: NVENC unless VIDEO_ENCODER=cpu, else OpenH264 (never libx264: GPL).
    Encoder encoder;
    bool opened = false;
    if (env.videoEncoder != "cpu")
    {
        opened = encoder.open("h264_nvenc", 25, env.videoBitrateKbps);
        if (!opened && env.videoEncoder == "nvenc")
        {
            setState("error", "NVENC is not available (VIDEO_ENCODER=nvenc)");
            return;
        }
    }
    if (!opened)
    {
        opened = encoder.open("libopenh264", 25, env.videoBitrateKbps);
    }
    if (!opened)
    {
        setState("error", "no H.264 encoder (h264_nvenc, libopenh264)");
        return;
    }
    {
        std::lock_guard const lock(mu);
        stats.encoder = encoder.name;
    }
    log::info("feed_video_encoder", {{"encoder", encoder.name}, {"target", target.ip + ":" + std::to_string(target.port)}});

    std::uint16_t sequence = 0;
    auto send = [&](std::uint8_t const* data, std::size_t size, std::uint32_t ts) {
        auto const payloads = packetizeH264(splitAnnexB(data, size));
        for (std::size_t i = 0; i < payloads.size(); ++i)
        {
            RtpHeader h;
            h.payloadType = target.payloadType;
            h.sequence = sequence++;
            h.timestamp = ts;
            h.ssrc = target.ssrc;
            h.marker = i + 1 == payloads.size();
            auto const packet = buildRtp(h, payloads[i].data(), payloads[i].size());
            socket.sendTo(target.ip, target.port, packet.data(), packet.size());
        }
        std::lock_guard const lock(mu);
        stats.rtpPackets += payloads.size();
    };
    // RTCP from the server: a picture loss indication (PT 206, FMT 1) asks for a keyframe.
    auto pollRtcp = [&] {
        std::uint8_t buf[1500];
        while (true)
        {
            auto const n = socket.receive(buf, sizeof(buf));
            if (n <= 0)
            {
                break;
            }
            if (n >= 8 && isRtcp(buf, static_cast<std::size_t>(n)) && buf[1] == 206 && (buf[0] & 0x1F) == 1)
            {
                keyframe.store(true);
                std::lock_guard const lock(mu);
                ++stats.keyframeRequests;
            }
        }
    };

    std::map<std::string, std::unique_ptr<MxlDomain>> domains;
    MxlVideoReader reader;
    std::string openDomain;
    std::string openFlow;
    std::string openPath;
    std::int64_t lastPictureMs = 0;
    std::int64_t lastOpenMs = 0;
    SwsContext* sws = nullptr;
    int swsW = 0;
    int swsH = 0;
    std::vector<std::uint8_t> y;
    std::vector<std::uint8_t> u;
    std::vector<std::uint8_t> v;
    std::uint64_t index = 0;
    std::int64_t lastSlateMs = 0;
    std::int64_t fpsWindowMs = monoNowMs();
    std::uint64_t fpsFrames = 0;
    Rate const rtpClock{90000, 1};

    while (running.load())
    {
        beat.beat();
        pollRtcp();
        auto const [domainId, flowId] = source();
        auto const now = monoNowMs();
        if (reader.isOpen() && (domainId != openDomain || flowId != openFlow || reader.replaced()))
        {
            reader.close();
        }
        if (reader.isOpen() && now - lastPictureMs >= kPictureTimeoutMs && now - lastOpenMs >= 1000)
        {
            // No picture: the live flow can be in another domain with the same id now.
            lastOpenMs = now;
            if (findFlowDomain(env.mxlDomainScanPath, domainId, flowId, openPath) != openPath)
            {
                reader.close();
                lastOpenMs = 0;
            }
        }
        if (!reader.isOpen() && !flowId.empty() && now - lastOpenMs >= 500)
        {
            lastOpenMs = now;
            auto const path = findFlowDomain(env.mxlDomainScanPath, domainId, flowId);
            if (!path.empty())
            {
                auto& domain = domains[path];
                if (!domain)
                {
                    try
                    {
                        domain = std::make_unique<MxlDomain>(path, domainId, env.mxlHistoryNs, false);
                    }
                    catch (std::exception const&)
                    {
                        domains.erase(path);
                    }
                }
                if (domain && reader.open(*domain, flowId))
                {
                    openDomain = domainId;
                    openFlow = flowId;
                    openPath = path;
                    lastPictureMs = now;
                    auto const f = reader.format();
                    index = 0;
                    keyframe.store(true);
                    std::lock_guard const lock(mu);
                    stats.source = formatLabel(f.width, f.height, f.interlaced, f.rate);
                    log::info("feed_video_input_open", {{"flow", flowId}, {"format", stats.source}});
                }
            }
        }

        if (!reader.isOpen() || now - lastPictureMs >= kPictureTimeoutMs)
        {
            // F11: no input (no flow, or its writer stands still): a black slate at 1 fps keeps
            // the feed alive and does not show an old picture as live.
            setState("slate");
            if (now - lastSlateMs >= 1000)
            {
                lastSlateMs = now;
                fillBlack(encoder.frame);
                auto const ts = static_cast<std::uint32_t>(grainIndexAt(rtpClock, taiNowNs()));
                if (!encoder.encode(true, [&](std::uint8_t const* d, std::size_t s) { send(d, s, ts); }))
                {
                    std::lock_guard const lock(mu);
                    ++stats.encoderErrors;
                }
                std::lock_guard const lock(mu);
                ++stats.slateFrames;
                keyframe.store(true);
            }
        }
        if (!reader.isOpen())
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(40));
            continue;
        }

        // MXL index rate: fields for interlaced flows (twice the frame rate), else frames.
        auto const format = reader.format();
        Rate indexRate = format.rate;
        if (format.interlaced)
        {
            indexRate.num *= 2;
        }
        double const frameHz = format.rate.hz();
        // Keep every grain up to 30 fps; every second one above (50p → 25, 59.94p → 29.97);
        // interlaced: the first field of each frame.
        int const step = format.interlaced ? 2 : (frameHz > 30.5 ? 2 : 1);
        int const lines = format.interlaced ? format.height / 2 : format.height;
        if (index == 0)
        {
            index = grainIndexNow(indexRate);
            index -= index % static_cast<std::uint64_t>(step);
        }
        // Read two grains behind the grain clock, so the writer has finished the grain.
        auto const due = grainTimeNs(indexRate, index + 2);
        auto const tai = taiNowNs();
        if (due > tai)
        {
            std::this_thread::sleep_for(std::chrono::nanoseconds(std::min<std::uint64_t>(due - tai, 20'000'000)));
            continue;
        }
        if (tai - due > 1'000'000'000ULL)
        {
            index = 0; // more than a second behind: start again at now
            continue;
        }
        std::uint8_t const* data = nullptr;
        std::size_t size = 0;
        bool invalid = false;
        std::uint64_t const grain = index;
        index += static_cast<std::uint64_t>(step);
        if (!reader.view(grain, 0, &data, &size, &invalid) || invalid)
        {
            std::lock_guard const lock(mu);
            ++stats.missedGrains;
            continue;
        }
        std::size_t const stride = static_cast<std::size_t>((format.width + 47) / 48) * 128;
        if (size < stride * static_cast<std::size_t>(lines))
        {
            setState("error", "grain smaller than the flow definition");
            continue;
        }
        if (sws == nullptr || swsW != format.width || swsH != lines)
        {
            sws_freeContext(sws);
            sws = sws_getContext(format.width, lines, AV_PIX_FMT_YUV422P, kOutWidth, kOutHeight, static_cast<AVPixelFormat>(encoder.frame->format),
                SWS_BILINEAR, nullptr, nullptr, nullptr);
            swsW = format.width;
            swsH = lines;
            y.resize(static_cast<std::size_t>(format.width) * lines);
            u.resize(static_cast<std::size_t>(format.width / 2) * lines);
            v.resize(u.size());
        }
        v210ToYuv422p8(data, format.width, lines, y.data(), u.data(), v.data());
        av_frame_make_writable(encoder.frame);
        std::uint8_t const* planes[3] = {y.data(), u.data(), v.data()};
        int const strides[3] = {format.width, format.width / 2, format.width / 2};
        sws_scale(sws, planes, strides, 0, lines, encoder.frame->data, encoder.frame->linesize);
        // RTP time = the grain's TAI time at 90 kHz (§5: lip sync with the port's audio).
        auto const ts = static_cast<std::uint32_t>(grainIndexAt(rtpClock, grainTimeNs(indexRate, grain)));
        bool const key = keyframe.exchange(false);
        if (!encoder.encode(key, [&](std::uint8_t const* d, std::size_t s) { send(d, s, ts); }))
        {
            std::lock_guard const lock(mu);
            ++stats.encoderErrors;
            continue;
        }
        lastPictureMs = now;
        ++fpsFrames;
        std::lock_guard const lock(mu);
        stats.state = "running";
        stats.error.clear();
        ++stats.frames;
        if (now - fpsWindowMs >= 2000)
        {
            stats.fps = static_cast<double>(fpsFrames) * 1000.0 / static_cast<double>(now - fpsWindowMs);
            fpsFrames = 0;
            fpsWindowMs = now;
        }
    }
    beat.end();
    sws_freeContext(sws);
}
#endif
} // namespace ttb
