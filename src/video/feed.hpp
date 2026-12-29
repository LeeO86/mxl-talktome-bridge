#pragma once

#include "config/config.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

namespace ttb
{
struct FeedVideoStats
{
    std::string state = "idle"; // idle, slate, running, error
    std::string encoder;        // "h264_nvenc", "libopenh264" or ""
    std::string source;         // "1920x1080p50" or ""
    std::string error;
    std::uint64_t frames = 0;
    std::uint64_t slateFrames = 0;
    std::uint64_t missedGrains = 0; // not there in time, or marked invalid
    std::uint64_t encoderErrors = 0;
    std::uint64_t keyframeRequests = 0;
    std::uint64_t rtpPackets = 0;
    double fps = 0;
};

// Feed video, MXL → TalkToMe (SPECIFICATION.md F5, F11): reads a v210 flow, keeps 25 frames per
// second from 50p (or one field per frame of 1080i25), scales to 1280×720, encodes H.264
// Constrained Baseline (NVENC, else OpenH264 on the CPU), and sends RTP (packetization-mode 1, 90
// kHz, PT from the transport) to the feed's video send transport. Without input, or when no picture
// came for a second, it sends a black slate at 1 fps so the stream stays alive. On a picture loss
// indication (RTCP PLI) the next frame is a keyframe. Runs on its own thread.
class FeedVideo
{
public:
    struct Target
    {
        std::string ip;
        int port = 0;
        int payloadType = 102;
        std::uint32_t ssrc = 0;
    };
    // `source` returns the channel's IS-05 video connection: {domain id, flow id} ("" = none).
    using SourceFn = std::function<std::pair<std::string, std::string>()>;

    // `port` names the thread for /livez.
    FeedVideo(EnvConfig const& env, std::string const& port, SourceFn source);
    ~FeedVideo();
    FeedVideo(FeedVideo const&) = delete;
    FeedVideo& operator=(FeedVideo const&) = delete;

    // Once per object.
    void start(Target const& target);
    // Tells the thread to end; does not wait.
    void requestStop();
    // The same and waits until the thread has ended and closed its MXL reader, at most `limitMs`. False:
    // it hangs. It then ends by itself when it can and stays on /livez until then. Never call it with a
    // lock held that the status or the shutdown needs. Several threads may call it.
    bool stop(int limitMs = 1000);
    [[nodiscard]] FeedVideoStats stats() const;
    // True when this build has FFmpeg (video support).
    static bool available();

private:
    struct Impl;
    std::shared_ptr<Impl> impl_; // shared with the thread, which can outlive this object when it hangs
};
} // namespace ttb
