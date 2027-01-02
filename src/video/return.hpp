#pragma once

#include "config/config.hpp"
#include "media/avsync.hpp"
#include "rtp/depacketizer.hpp"
#include "rtp/rtp.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace ttb
{
class MxlDomain;

// One consumed video producer of TalkToMe: where its RTP comes from and how it looks.
struct VideoReturnSource
{
    VideoReturnSource() = default;
    VideoReturnSource(VideoReturnSource const&) = delete;
    VideoReturnSource& operator=(VideoReturnSource const&) = delete;
    // Gives the local port back to the pool.
    ~VideoReturnSource()
    {
        socket.close();
        if (pool != nullptr && localPort > 0)
        {
            pool->release(localPort);
        }
    }
    int feedId = 0;
    std::string feedName;
    VideoCodec codec = VideoCodec::Vp8;
    int payloadType = 0;
    std::uint32_t ssrc = 0;
    int rtxPayloadType = 0;
    std::uint32_t rtxSsrc = 0;
    int orientationId = 0;
    UdpSocket socket;
    PortPool* pool = nullptr;
    int localPort = 0;
    std::string serverIp;
    int serverPort = 0;
    std::uint32_t localSsrc = 0;
};

struct VideoReturnStats
{
    // off: IS-05 switched the sender off. no_port: no user port plays into this channel. unsupported: TalkToMe is too old. waiting: no feed with
    // video. refused, error: see reason. connecting: a feed is there, no picture yet. running: pictures come.
    // no_picture: they stopped.
    std::string state = "no_port";
    std::string reason;
    std::string port; // the TalkToMe port that feeds the channel
    int feedId = 0;
    std::string feedName;
    std::vector<std::pair<int, std::string>> feeds; // every feed with video that the port gets now
    std::string codec;  // "VP8", "H264"
    std::string source; // "1280x720"
    int rotation = 0;
    int localPort = 0;
    double fps = 0;     // pictures per second that arrive
    double delayMs = 0; // from the arrival of the picture's last packet to its MXL time, mean
    double decodeMs = 0; // decoding, scaling and colour, mean per picture
    std::uint64_t pictures = 0;      // decoded and converted
    std::uint64_t late = 0;          // pictures that came after the grain they were for
    std::uint64_t skipped = 0;       // pictures not converted because newer ones waited
    std::uint64_t grainsPicture = 0; // grains written with a picture
    std::uint64_t grainsBlack = 0;
    std::uint64_t grainsMissed = 0;  // grains not written in time
    std::uint64_t keyFrameRequests = 0;
    std::uint64_t retransmitted = 0; // packets that came again after a request
    std::uint64_t decoderErrors = 0;
    DepacketizerStats rtp;
    AvSyncStatus sync;
};

// Feed video return, TalkToMe → MXL (SPECIFICATION.md F13), one per channel of VIDEO_RETURN_CHANNELS.
//
// - The receive thread takes RTP (VP8, H.264) from TalkToMe, decodes it with FFmpeg, scales the picture
//   into the format of the flow and converts it to v210, BT.709 limited range. It sends the requests for
//   lost packets and key frames.
// - The write thread writes one grain per frame of the TAI grid, whatever the receive thread does: the
//   newest picture that is due, and black when none came for a second and a half.
//
// Neither touches the audio engine; they meet only in the small AvSync object.
class VideoReturn
{
public:
    VideoReturn(EnvConfig const& env, int channel, MxlDomain* output);
    ~VideoReturn();
    VideoReturn(VideoReturn const&) = delete;
    VideoReturn& operator=(VideoReturn const&) = delete;

    void start();
    // Tells both threads to end; does not wait.
    void requestStop();
    // The same and waits until they have ended and the writer is released, at most `limitMs`. False: one
    // hangs; the output domain must then stay as it is.
    bool stop(int limitMs = 1000);

    // The IS-05 state and the name of the flow.
    void setFlow(std::string const& label, std::string const& flowId, bool on);
    // The flow exists, or its sender is off (part of /readyz).
    [[nodiscard]] bool flowReady() const;
    // The flow is written. While it is not, nobody gets a picture: the port takes none from TalkToMe, and
    // the sound does not wait for one.
    [[nodiscard]] bool writing() const;
    [[nodiscard]] bool enabled() const; // the sender is on

    // The TalkToMe port `port` wants to feed this channel. False when another port does.
    bool claim(std::string const& port);
    void release(std::string const& port);
    // The state as the port sees it, while no source is connected. For the port that has the channel.
    void note(std::string const& port, std::string const& state, std::string const& reason);
    void setFeeds(std::string const& port, std::vector<std::pair<int, std::string>> feeds);
    void connect(std::unique_ptr<VideoReturnSource> source);
    void disconnect();
    [[nodiscard]] std::shared_ptr<AvSync> sync() const;

    [[nodiscard]] VideoReturnStats stats() const;
    // True when this build has FFmpeg.
    static bool available();

private:
    struct Impl;
    std::shared_ptr<Impl> impl_; // shared with the threads, which can outlive this object when they hang
};
} // namespace ttb
