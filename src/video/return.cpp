#include "video/return.hpp"

#include "mxl/domain.hpp"
#include "util/heartbeat.hpp"
#include "util/logging.hpp"
#include "util/net.hpp"
#include "video/picture.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <optional>
#include <thread>

#ifndef TTB_WITH_VIDEO
#define TTB_WITH_VIDEO 0
#endif

#if TTB_WITH_VIDEO
extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavutil/log.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
}
#endif

namespace ttb
{
namespace
{
// Without a new picture for this long the output goes to black.
constexpr int kHoldMs = 1500;
// Pictures that wait for their grain: as long as the lip sync may ask for, and 100 ms for the network, at up
// to 60 fps. Each takes the memory of a grain, but only as many exist as wait at the same time (2 to 5 as a
// rule). If that is not enough, every second one goes: half the rate for twice the time. Dropping the oldest
// would push out every picture before its time, and none would be shown.
constexpr std::size_t kMaxQueue = (AvSync::kMaxDelayNs + 100'000'000) * 60 / 1'000'000'000;
constexpr int kKeyFrameEveryMs = 500;
// When the decoder cannot follow, pictures are skipped, but not for longer than this.
constexpr int kShowEveryMs = 200;
constexpr int kLogSlowEveryMs = 60'000;
constexpr std::int64_t kMargin = 3'000'000; // ns, for the wake-up of the write thread
constexpr int kMaxPixels = 4096 * 2304;

std::int64_t taiNs()
{
    return static_cast<std::int64_t>(taiNowNs());
}

std::int64_t videoTimeNs(std::int64_t timestamp)
{
    return timestamp * 100'000 / 9; // 90 kHz
}

// One converted picture.
struct Picture
{
    std::vector<std::uint8_t> v210;
    std::int64_t mediaNs = 0;
    std::uint64_t source = 0; // the connection it came from
};
} // namespace

struct VideoReturn::Impl
{
    EnvConfig env;
    int channel;
    MxlDomain* output;
    VideoFormat format;
    std::shared_ptr<AvSync> sync = std::make_shared<AvSync>();
    std::atomic<bool> running{false};
    mutable std::mutex mu;
    std::condition_variable cv; // a thread ended, or the flow or the source changed
    int threads = 0;

    // The flow (mu).
    std::string label;
    std::string flowId;
    bool on = true;
    std::uint64_t flowChange = 0;
    bool missing = true; // on, and not there (yet)
    bool open = false;   // the flow is there and is written

    // The port and the source (mu).
    std::string port;
    std::shared_ptr<VideoReturnSource> source; // the receive thread uses it without the lock
    std::uint64_t sourceNumber = 0;            // counts the connections
    std::string noteState = "no_port";
    std::string noteReason;
    std::vector<std::pair<int, std::string>> feeds;
    bool sourceShown = false; // a picture of this source was on the output

    // The pictures between the threads (mu).
    std::deque<std::shared_ptr<Picture>> queue;
    std::vector<std::shared_ptr<Picture>> spare;
    std::int64_t playoutNs = 0; // the playout offset of the current source
    std::int64_t lastPictureMs = 0;
    VideoReturnStats stats; // the counters

    Heartbeat receiveBeat;
    Heartbeat writeBeat;

    Impl(EnvConfig const& e, int n, MxlDomain* out)
        : env(e), channel(n), output(out), format(e.videoReturnFormat), receiveBeat("feed video return receiver of channel " + std::to_string(n)),
          writeBeat("feed video return writer of channel " + std::to_string(n))
    {
    }
    void receiveLoop();
    void receiveFrom(VideoReturnSource& from, std::uint64_t number);
    void writeLoop();
    std::unique_ptr<MxlVideoWriter> openFlow(std::string const& id, std::string const& name);
    [[nodiscard]] bool current(std::uint64_t number) const
    {
        std::lock_guard const lock(mu);
        return sourceNumber == number;
    }
    std::shared_ptr<Picture> takeSpare()
    {
        {
            std::lock_guard const lock(mu);
            if (!spare.empty())
            {
                auto picture = std::move(spare.back());
                spare.pop_back();
                return picture;
            }
        }
        auto picture = std::make_shared<Picture>();
        picture->v210.resize(v210Stride(format.width) * static_cast<std::size_t>(format.height));
        return picture;
    }
    // mu held.
    void giveBack(std::shared_ptr<Picture> picture)
    {
        if (picture && spare.size() < 3)
        {
            spare.push_back(std::move(picture));
        }
    }
};

VideoReturn::VideoReturn(EnvConfig const& env, int channel, MxlDomain* output) : impl_(std::make_shared<Impl>(env, channel, output))
{
}

VideoReturn::~VideoReturn()
{
    requestStop();
}

bool VideoReturn::available()
{
    return TTB_WITH_VIDEO != 0;
}

void VideoReturn::start()
{
    impl_->running.store(true);
    impl_->threads = 2;
    auto const run = [this](void (Impl::*loop)()) {
        std::thread([impl = impl_, loop] {
            (impl.get()->*loop)();
            std::lock_guard const lock(impl->mu);
            --impl->threads;
            impl->cv.notify_all();
        }).detach();
    };
    run(&Impl::receiveLoop);
    run(&Impl::writeLoop);
}

void VideoReturn::requestStop()
{
    // Each thread ends its heartbeat itself: one that hangs stays visible on /livez.
    impl_->running.store(false);
    impl_->cv.notify_all();
}

bool VideoReturn::stop(int limitMs)
{
    requestStop();
    std::unique_lock lock(impl_->mu);
    if (!impl_->cv.wait_for(lock, std::chrono::milliseconds(limitMs), [this] { return impl_->threads == 0; }))
    {
        log::error("feed_video_return_hangs", {{"channel", std::to_string(impl_->channel)}});
        return false;
    }
    return true;
}

void VideoReturn::setFlow(std::string const& label, std::string const& flowId, bool on)
{
    {
        std::lock_guard const lock(impl_->mu);
        impl_->label = label;
        impl_->flowId = flowId;
        if (impl_->on != on)
        {
            impl_->on = on;
            impl_->missing = on;
        }
    }
    impl_->cv.notify_all();
}

bool VideoReturn::flowReady() const
{
    std::lock_guard const lock(impl_->mu);
    return !impl_->missing;
}

bool VideoReturn::writing() const
{
    std::lock_guard const lock(impl_->mu);
    return impl_->open;
}

bool VideoReturn::enabled() const
{
    std::lock_guard const lock(impl_->mu);
    return impl_->on;
}

bool VideoReturn::claim(std::string const& port)
{
    std::lock_guard const lock(impl_->mu);
    if (impl_->port.empty())
    {
        impl_->port = port;
    }
    return impl_->port == port;
}

void VideoReturn::release(std::string const& port)
{
    {
        std::lock_guard const lock(impl_->mu);
        if (impl_->port != port)
        {
            return;
        }
        impl_->port.clear();
        impl_->feeds.clear();
        impl_->noteState = "no_port";
        impl_->noteReason.clear();
    }
    disconnect();
}

void VideoReturn::note(std::string const& port, std::string const& state, std::string const& reason)
{
    std::lock_guard const lock(impl_->mu);
    if (impl_->port == port)
    {
        impl_->noteState = state;
        impl_->noteReason = reason;
    }
}

void VideoReturn::setFeeds(std::string const& port, std::vector<std::pair<int, std::string>> feeds)
{
    std::lock_guard const lock(impl_->mu);
    if (impl_->port == port)
    {
        impl_->feeds = std::move(feeds);
    }
}

void VideoReturn::connect(std::unique_ptr<VideoReturnSource> source)
{
    {
        std::lock_guard const lock(impl_->mu);
        impl_->source = std::move(source);
        ++impl_->sourceNumber;
        impl_->sourceShown = false;
    }
    impl_->cv.notify_all();
}

void VideoReturn::disconnect()
{
    {
        std::lock_guard const lock(impl_->mu);
        if (!impl_->source)
        {
            return;
        }
        impl_->source.reset();
        ++impl_->sourceNumber;
        impl_->sync->resetVideo(); // under the lock: the receive thread cannot bring the old source back
    }
    impl_->cv.notify_all();
}

std::shared_ptr<AvSync> VideoReturn::sync() const
{
    return impl_->sync;
}

VideoReturnStats VideoReturn::stats() const
{
    auto const sync = impl_->sync->status(taiNs());
    std::lock_guard const lock(impl_->mu);
    auto s = impl_->stats;
    s.port = impl_->port;
    s.feeds = impl_->feeds;
    s.sync = sync;
    if (!impl_->source)
    {
        s.state = impl_->noteState;
        s.reason = impl_->noteReason;
        s.fps = 0;
        s.delayMs = 0;
        s.decodeMs = 0;
        s.rotation = 0;
        s.source.clear();
        return s;
    }
    s.feedId = impl_->source->feedId;
    s.feedName = impl_->source->feedName;
    s.codec = impl_->source->codec == VideoCodec::Vp8 ? "VP8" : "H264";
    s.localPort = impl_->source->localPort;
    if (!impl_->sourceShown)
    {
        s.state = "connecting";
    }
    else
    {
        s.state = monoNowMs() - impl_->lastPictureMs < kHoldMs ? "running" : "no_picture";
    }
    if (s.state != "running")
    {
        s.fps = 0;
    }
    return s;
}

std::unique_ptr<MxlVideoWriter> VideoReturn::Impl::openFlow(std::string const& id, std::string const& name)
{
    try
    {
        return std::make_unique<MxlVideoWriter>(*output, id, name + " TalkToMe feed video return", name + ":Feed video return", format);
    }
    catch (std::exception const& ex)
    {
        log::error("feed_video_return_flow_failed", {{"channel", std::to_string(channel)}, {"error", ex.what()}});
        return nullptr;
    }
}

void VideoReturn::Impl::writeLoop()
{
    auto const black = blackV210(format.width, format.height);
    std::unique_ptr<MxlVideoWriter> writer;
    std::string writing; // the flow id of `writer`
    std::shared_ptr<Picture> shown;
    bool cleaned = false; // a flow that a killed run left was looked for
    std::int64_t retryMs = 0;
    std::uint64_t grain = 0;
    // Half a frame: a picture goes to the grain that is nearest to its time.
    auto const half = static_cast<std::int64_t>(grainTimeNs(format.rate, 1000) / 2000);
    while (running.load())
    {
        writeBeat.beat();
        std::string id;
        std::string name;
        bool wanted = false;
        {
            std::lock_guard const lock(mu);
            id = flowId;
            name = label;
            wanted = on;
        }
        if (writer && (!wanted || writing != id))
        {
            writer.reset(); // takes the flow from the disk
            shown.reset();
            std::lock_guard const lock(mu);
            open = false;
            queue.clear(); // old pictures when the sender comes back
            spare.clear();
        }
        if (!wanted && !cleaned && !id.empty())
        {
            cleaned = true;
            if (removeDeadFlow(output->path(), id))
            {
                log::info("return_flow_left_removed", {{"channel", std::to_string(channel)}, {"flow", id}});
            }
        }
        if (!writer && wanted && !id.empty() && monoNowMs() >= retryMs)
        {
            writer = openFlow(id, name);
            writing = id;
            cleaned = true;
            retryMs = monoNowMs() + 5000;
            grain = grainIndexNow(format.rate) + 1;
            std::lock_guard const lock(mu);
            missing = on && !writer;
            open = writer != nullptr;
        }
        if (!writer)
        {
            std::unique_lock lock(mu);
            retryMs = on ? retryMs : 0;
            cv.wait_for(lock, std::chrono::milliseconds(100));
            continue;
        }
        auto const due = static_cast<std::int64_t>(grainTimeNs(format.rate, grain));
        auto const now = taiNs();
        if (due > now)
        {
            std::this_thread::sleep_for(std::chrono::nanoseconds(std::min<std::int64_t>(due - now, 20'000'000)));
            continue;
        }
        if (auto const head = grainIndexNow(format.rate); head > grain + 3 || head + 3 < grain)
        {
            // Fell behind (a stall), or the clock was set: go on at now.
            std::lock_guard const lock(mu);
            stats.grainsMissed += head > grain ? head - grain : 0;
            grain = head;
            continue;
        }
        bool picture = false;
        std::optional<std::int64_t> offset; // of a new picture
        {
            std::lock_guard const lock(mu);
            while (!queue.empty() && queue.front()->mediaNs + playoutNs <= due + half)
            {
                giveBack(std::move(shown));
                shown = std::move(queue.front());
                queue.pop_front();
                lastPictureMs = monoNowMs();
                sourceShown = sourceShown || shown->source == sourceNumber;
                offset = shown->source == sourceNumber ? std::optional(due - shown->mediaNs) : std::nullopt;
            }
            if (shown && monoNowMs() - lastPictureMs >= kHoldMs)
            {
                giveBack(std::move(shown));
                shown.reset();
            }
            picture = shown != nullptr;
        }
        if (offset)
        {
            sync->shown(*offset);
        }
        auto const& data = picture ? shown->v210 : black;
        bool const written = writer->write(grain, data.data(), data.size(), false);
        ++grain;
        std::lock_guard const lock(mu);
        if (!written)
        {
            ++stats.grainsMissed;
        }
        else
        {
            ++(picture ? stats.grainsPicture : stats.grainsBlack);
        }
    }
    writer.reset();
    writeBeat.end();
}

void VideoReturn::Impl::receiveLoop()
{
    while (running.load())
    {
        receiveBeat.beat();
        std::shared_ptr<VideoReturnSource> from;
        std::uint64_t number = 0;
        {
            std::unique_lock lock(mu);
            if (!source)
            {
                cv.wait_for(lock, std::chrono::milliseconds(200));
            }
            from = source;
            number = sourceNumber;
        }
        if (from)
        {
            receiveFrom(*from, number);
        }
    }
    receiveBeat.end();
}

#if !TTB_WITH_VIDEO
void VideoReturn::Impl::receiveFrom(VideoReturnSource&, std::uint64_t)
{
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
}
#else
namespace
{
// Decodes frames and turns them into v210 pictures of the output format.
class PictureDecoder
{
public:
    PictureDecoder(VideoCodec codec, VideoFormat const& format) : codec_(codec), format_(format) { open(); }
    ~PictureDecoder()
    {
        sws_freeContext(sws_);
        avcodec_free_context(&context_);
        av_frame_free(&frame_);
        av_frame_free(&received_);
        av_packet_free(&packet_);
    }
    PictureDecoder(PictureDecoder const&) = delete;
    PictureDecoder& operator=(PictureDecoder const&) = delete;

    // False: the decoder cannot go on without a key frame. True without a frame() is possible.
    bool decode(EncodedFrame const& in)
    {
        have_ = false;
        if (context_ == nullptr || av_new_packet(packet_, static_cast<int>(in.data.size())) < 0)
        {
            return false;
        }
        std::memcpy(packet_->data, in.data.data(), in.data.size()); // with FFmpeg's padding after it
        packet_->flags = in.key ? AV_PKT_FLAG_KEY : 0;
        int const sent = avcodec_send_packet(context_, packet_);
        av_packet_unref(packet_);
        if (sent < 0)
        {
            return false;
        }
        // Asking once more clears the frame that is given, so it goes to frame_ first.
        while (avcodec_receive_frame(context_, received_) == 0)
        {
            av_frame_unref(frame_);
            av_frame_move_ref(frame_, received_);
            have_ = true;
            if ((frame_->flags & AV_FRAME_FLAG_CORRUPT) != 0 || frame_->decode_error_flags != 0)
            {
                have_ = false;
                return false;
            }
        }
        return true;
    }
    [[nodiscard]] bool havePicture() const { return have_; }
    [[nodiscard]] int width() const { return frame_->width; }
    [[nodiscard]] int height() const { return frame_->height; }

    // Scales the decoded picture and writes it as v210. False when its pixel format is not supported.
    bool convert(int rotation, std::uint8_t* out)
    {
        int width = frame_->width;
        int height = frame_->height;
        int sarNum = frame_->sample_aspect_ratio.num;
        int sarDen = frame_->sample_aspect_ratio.den;
        bool full = frame_->color_range == AVCOL_RANGE_JPEG;
        auto pixels = static_cast<AVPixelFormat>(frame_->format);
        // The full-range twins of the same layout. swscale would convert their range by itself.
        for (auto const& [twin, plain] : {std::pair{AV_PIX_FMT_YUVJ420P, AV_PIX_FMT_YUV420P}, std::pair{AV_PIX_FMT_YUVJ422P, AV_PIX_FMT_YUV422P},
                 std::pair{AV_PIX_FMT_YUVJ444P, AV_PIX_FMT_YUV444P}})
        {
            if (pixels == twin)
            {
                pixels = plain;
                full = true;
            }
        }
        std::uint8_t const* planes[4] = {frame_->data[0], frame_->data[1], frame_->data[2], nullptr};
        int strides[4] = {frame_->linesize[0], frame_->linesize[1], frame_->linesize[2], 0};
        if (rotation != 0 && pixels == AV_PIX_FMT_YUV420P)
        {
            turn(rotation, planes, strides);
            if (rotation != 180)
            {
                std::swap(width, height);
                std::swap(sarNum, sarDen);
            }
        }
        auto const place = fitPicture(width, height, sarNum, sarDen, format_.width, format_.height);
        if (sws_ == nullptr || width != swsWidth_ || height != swsHeight_ || pixels != swsPixels_ || place.width != place_.width || place.height != place_.height)
        {
            sws_freeContext(sws_);
            sws_ = sws_isSupportedInput(pixels) != 0
                       ? sws_getContext(width, height, pixels, place.width, place.height, AV_PIX_FMT_YUV422P10LE, SWS_BICUBIC, nullptr, nullptr, nullptr)
                       : nullptr;
            if (sws_ == nullptr)
            {
                return false;
            }
            // The same matrix and range on both sides: only scaling. ColourTransform does the colours.
            int const* table = sws_getCoefficients(SWS_CS_ITU709);
            sws_setColorspaceDetails(sws_, table, 0, table, 0, 0, 1 << 16, 1 << 16);
            swsWidth_ = width;
            swsHeight_ = height;
            swsPixels_ = pixels;
            place_ = place;
            auto const luma = static_cast<std::size_t>(place.width) * static_cast<std::size_t>(place.height);
            scaled_.resize(2 * luma + 64);
        }
        auto const w = static_cast<std::size_t>(place.width);
        auto const h = static_cast<std::size_t>(place.height);
        auto* y = scaled_.data();
        auto* cb = y + w * h;
        auto* cr = cb + w / 2 * h;
        std::uint8_t* const to[4] = {reinterpret_cast<std::uint8_t*>(y), reinterpret_cast<std::uint8_t*>(cb), reinterpret_cast<std::uint8_t*>(cr), nullptr};
        int const toStrides[4] = {place.width * 2, place.width, place.width, 0};
        sws_scale(sws_, planes, strides, 0, height, to, toStrides);
        writeV210({y, cb, cr, w, w / 2}, place, ColourTransform(matrix(), full), format_.width, format_.height, out);
        return true;
    }

private:
    void open()
    {
        auto const* codec = avcodec_find_decoder(codec_ == VideoCodec::Vp8 ? AV_CODEC_ID_VP8 : AV_CODEC_ID_H264);
        frame_ = av_frame_alloc();
        received_ = av_frame_alloc();
        packet_ = av_packet_alloc();
        context_ = codec == nullptr ? nullptr : avcodec_alloc_context3(codec);
        if (context_ == nullptr)
        {
            return;
        }
        context_->thread_count = 1; // more threads give the picture later
        context_->flags |= AV_CODEC_FLAG_LOW_DELAY;
        context_->max_pixels = kMaxPixels;
        if (avcodec_open2(context_, codec, nullptr) < 0)
        {
            avcodec_free_context(&context_);
        }
    }

    // How the picture's colours are coded. VP8 has only BT.601 (RFC 6386 9.2), limited range as every
    // browser sends it. FFmpeg reports the clamping bit of VP8 as the range, which it is not.
    // H.264 says it in the stream; if not, the usual rule holds: BT.709 from 720 lines on.
    [[nodiscard]] YuvMatrix matrix() const
    {
        if (codec_ == VideoCodec::Vp8)
        {
            return YuvMatrix::Bt601;
        }
        switch (frame_->colorspace)
        {
        case AVCOL_SPC_BT709:
            return YuvMatrix::Bt709;
        case AVCOL_SPC_BT470BG:
        case AVCOL_SPC_SMPTE170M:
        case AVCOL_SPC_FCC:
            return YuvMatrix::Bt601;
        case AVCOL_SPC_BT2020_NCL:
        case AVCOL_SPC_BT2020_CL:
            return YuvMatrix::Bt2020;
        default:
            return std::min(frame_->width, frame_->height) >= 720 ? YuvMatrix::Bt709 : YuvMatrix::Bt601;
        }
    }

    void turn(int rotation, std::uint8_t const* (&planes)[4], int (&strides)[4])
    {
        int const cw = (frame_->width + 1) / 2;
        int const ch = (frame_->height + 1) / 2;
        auto const luma = static_cast<std::size_t>(frame_->width) * static_cast<std::size_t>(frame_->height);
        auto const chroma = static_cast<std::size_t>(cw) * static_cast<std::size_t>(ch);
        turned_.resize(luma + 2 * chroma + 64);
        std::uint8_t* to[3] = {turned_.data(), turned_.data() + luma, turned_.data() + luma + chroma};
        for (int i = 0; i < 3; ++i)
        {
            int const w = i == 0 ? frame_->width : cw;
            int const h = i == 0 ? frame_->height : ch;
            turnPlane(planes[i], strides[i], w, h, rotation, to[i]);
            planes[i] = to[i];
            strides[i] = rotation == 180 ? w : h;
        }
    }

    VideoCodec codec_;
    VideoFormat format_;
    AVCodecContext* context_ = nullptr;
    AVFrame* frame_ = nullptr;    // the last picture
    AVFrame* received_ = nullptr;
    AVPacket* packet_ = nullptr;
    bool have_ = false;
    SwsContext* sws_ = nullptr;
    int swsWidth_ = 0;
    int swsHeight_ = 0;
    AVPixelFormat swsPixels_ = AV_PIX_FMT_NONE;
    Placement place_;
    std::vector<std::uint16_t> scaled_;
    std::vector<std::uint8_t> turned_;
};
} // namespace

// Receives one source until another one is connected or the bridge stops.
void VideoReturn::Impl::receiveFrom(VideoReturnSource& from, std::uint64_t number)
{
    // The decoders write a line per broken frame: not as JSON, and at the pace of the packet loss.
    av_log_set_level(AV_LOG_FATAL);
    PictureDecoder decoder(from.codec, format);
    VideoDepacketizer frames(from.codec);
    SenderClock clock;
    ArrivalWindow arrivals;
    auto const half = static_cast<std::int64_t>(grainTimeNs(format.rate, 1000) / 2000);
    std::uint8_t packet[2048];
    std::int64_t lastKeepaliveMs = 0;
    std::int64_t lastKeyFrameMs = 0;
    std::int64_t meanDelayNs = 0;
    std::int64_t meanWorkNs = 0;
    std::int64_t windowMs = monoNowMs();
    int windowPictures = 0;
    std::int64_t lastConvertedMs = 0;
    std::int64_t lastSlowMs = -kLogSlowEveryMs;
    std::uint64_t overflows = 0;
    VideoReturnStats const before = [this] {
        std::lock_guard const lock(mu);
        return stats;
    }();
    auto const send = [&](std::vector<std::uint8_t> const& data) { from.socket.sendTo(from.serverIp, from.serverPort, data.data(), data.size()); };

    while (running.load() && current(number))
    {
        receiveBeat.beat();
        from.socket.wait(frames.ready() > 0 ? 0 : 5);
        // 1. Every packet that is there.
        for (int i = 0; i < 1000; ++i)
        {
            auto const n = from.socket.receive(packet, sizeof(packet));
            if (n <= 0)
            {
                break;
            }
            auto const size = static_cast<std::size_t>(n);
            if (isRtcp(packet, size))
            {
                auto const report = parseSenderReport(packet, size, from.ssrc);
                if (auto const time = report ? frames.timeOf(report->rtp) : std::nullopt)
                {
                    clock.add(report->ntpNs, videoTimeNs(*time));
                }
                continue;
            }
            std::uint8_t const* payload = nullptr;
            std::size_t payloadSize = 0;
            auto header = parseRtp(packet, size, &payload, &payloadSize);
            if (!header)
            {
                continue;
            }
            if (from.rtxSsrc != 0 && header->ssrc == from.rtxSsrc && header->payloadType == from.rtxPayloadType && payloadSize > 2)
            {
                // Sent again (RFC 4588): the first two bytes are the number of the packet.
                header->sequence = static_cast<std::uint16_t>((payload[0] << 8) | payload[1]);
                header->ssrc = from.ssrc;
                header->payloadType = from.payloadType;
                payload += 2;
                payloadSize -= 2;
                std::lock_guard const lock(mu);
                ++stats.retransmitted;
            }
            if (header->ssrc != from.ssrc || header->payloadType != from.payloadType)
            {
                continue; // a bandwidth probe, or not from TalkToMe
            }
            int rotation = -1;
            if (from.orientationId > 0)
            {
                if (auto const turn = rtpExtension(packet, size, from.orientationId))
                {
                    rotation = (*turn & 3) * 90;
                }
            }
            frames.push(*header, payload, payloadSize, monoNowMs(), rotation);
        }
        auto const nowMs = monoNowMs();
        frames.poll(nowMs);

        // 2. What the server has to know: we are here (NAT), what is missing, a key frame.
        if (nowMs - lastKeepaliveMs >= 1000)
        {
            lastKeepaliveMs = nowMs;
            send(buildRtcpReceiverReport(from.localSsrc));
        }
        if (auto const missingPackets = frames.takeMissing(nowMs); !missingPackets.empty())
        {
            send(buildRtcpNack(from.localSsrc, from.ssrc, missingPackets));
        }
        if (frames.needKeyFrame() && nowMs - lastKeyFrameMs >= kKeyFrameEveryMs)
        {
            lastKeyFrameMs = nowMs;
            send(buildRtcpPli(from.localSsrc, from.ssrc));
            std::lock_guard const lock(mu);
            ++stats.keyFrameRequests;
        }

        // 3. One frame per turn, so that the socket is read in between.
        if (auto const frame = frames.pop())
        {
            auto const arrived = taiNs();
            if (!decoder.decode(*frame))
            {
                frames.requireKeyFrame();
                std::lock_guard const lock(mu);
                ++stats.decoderErrors;
            }
            else if (decoder.havePicture() && frames.ready() >= 2 && monoNowMs() - lastConvertedMs < kShowEveryMs)
            {
                // The computer is too slow or was held up: newer pictures wait, this one is not needed.
                std::lock_guard const lock(mu);
                ++stats.skipped;
            }
            else if (decoder.havePicture())
            {
                lastConvertedMs = monoNowMs();
                auto picture = takeSpare();
                if (decoder.convert(frame->rotation, picture->v210.data()))
                {
                    picture->mediaNs = videoTimeNs(frame->timestamp);
                    picture->source = number;
                    auto const ready = taiNs();
                    arrivals.add(ready, ready - picture->mediaNs + half + kMargin);
                    auto const need = *arrivals.need();
                    std::lock_guard const lock(mu);
                    if (sourceNumber != number)
                    {
                        break; // not this source any more
                    }
                    auto const plays = sync->video(ready, need, clock.offset());
                    auto const delay = picture->mediaNs + plays - arrived;
                    meanDelayNs += (delay - meanDelayNs) / (meanDelayNs == 0 ? 1 : 16);
                    meanWorkNs += (ready - arrived - meanWorkNs) / (meanWorkNs == 0 ? 1 : 16);
                    ++windowPictures;
                    // Pictures of the source before this one are not due any more.
                    while (!queue.empty() && queue.front()->source != number)
                    {
                        giveBack(std::move(queue.front()));
                        queue.pop_front();
                    }
                    if (queue.size() >= kMaxQueue)
                    {
                        std::size_t kept = 0;
                        for (std::size_t i = 0; i < queue.size(); i += 2)
                        {
                            queue[kept++] = std::move(queue[i]);
                        }
                        queue.resize(kept);
                    }
                    playoutNs = plays;
                    stats.late += picture->mediaNs + plays + half < ready ? 1 : 0;
                    ++stats.pictures;
                    stats.source = std::to_string(decoder.width()) + "x" + std::to_string(decoder.height());
                    stats.rotation = frame->rotation;
                    stats.delayMs = static_cast<double>(meanDelayNs) / 1e6;
                    stats.decodeMs = static_cast<double>(meanWorkNs) / 1e6;
                    queue.push_back(std::move(picture));
                }
                else
                {
                    std::lock_guard const lock(mu);
                    ++stats.decoderErrors;
                }
            }
        }
        auto const& now = frames.stats();
        if (now.overflows != overflows && nowMs - lastSlowMs >= kLogSlowEveryMs)
        {
            lastSlowMs = nowMs;
            log::warn("feed_video_return_too_slow", {{"channel", std::to_string(channel)}, {"detail", "decoding does not keep up with the feed: pictures are dropped"}});
        }
        overflows = now.overflows;
        std::lock_guard const lock(mu);
        stats.rtp.packets = before.rtp.packets + now.packets;
        stats.rtp.lost = before.rtp.lost + now.lost;
        stats.rtp.recovered = before.rtp.recovered + now.recovered;
        stats.rtp.late = before.rtp.late + now.late;
        stats.rtp.malformed = before.rtp.malformed + now.malformed;
        stats.rtp.frames = before.rtp.frames + now.frames;
        stats.rtp.dropped = before.rtp.dropped + now.dropped;
        stats.rtp.overflows = before.rtp.overflows + now.overflows;
        if (nowMs - windowMs >= 2000)
        {
            stats.fps = windowPictures * 1000.0 / static_cast<double>(nowMs - windowMs);
            windowPictures = 0;
            windowMs = nowMs;
        }
    }
}
#endif
} // namespace ttb
