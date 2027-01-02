#pragma once

#include "rtp/rtp.hpp"

#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <utility>
#include <vector>

namespace ttb
{
enum class VideoCodec
{
    Vp8,
    H264,
};

// One whole picture as the decoder takes it: a VP8 frame, or an H.264 access unit in Annex B form.
struct EncodedFrame
{
    std::int64_t timestamp = 0; // RTP time (90 kHz), counted on over the 32-bit wrap
    bool key = false;
    int rotation = 0; // clockwise turn for the display: 0, 90, 180 or 270
    std::vector<std::uint8_t> data;
};

struct DepacketizerStats
{
    std::uint64_t packets = 0;
    std::uint64_t lost = 0;       // given up after the wait
    std::uint64_t recovered = 0;  // came late (reordered or sent again), but in time
    std::uint64_t late = 0;       // came after they were given up, or twice
    std::uint64_t malformed = 0;  // payloads that break RFC 7741 or RFC 6184
    std::uint64_t frames = 0;     // whole frames given out
    std::uint64_t dropped = 0;    // frames not given out: incomplete, or without the key frame they need
    std::uint64_t overflows = 0;  // times that the whole queue of frames was dropped: the decoder is too slow
};

// RTP packets of one video stream in, whole frames in order out: VP8 (RFC 7741) and H.264 (RFC 6184:
// single NAL unit, STAP-A, FU-A). It parses data from the network: every length is checked.
//
// Packets are put in order by their sequence number. A missing one is waited for (`waitMs` from the first
// packet after it, enough for a packet that TalkToMe sends again); then it counts as lost. The waits of
// several gaps run at the same time, so the delay never gets longer than one of them. A frame with a lost packet is dropped, and so
// is every frame after it up to the next key frame, because they build on it: the caller shows the last
// good picture and asks for a key frame while needKeyFrame() is true. So a broken picture is never shown.
//
// The whole frames wait for pop(). When the decoder is slower than the sender they would pile up: above 30
// frames or 16 MB all of them are dropped, and the next key frame starts again.
class VideoDepacketizer
{
public:
    explicit VideoDepacketizer(VideoCodec codec, int waitMs = 100);

    // `rotation`: from the packet's video orientation extension, -1 without one.
    void push(RtpHeader const& header, std::uint8_t const* payload, std::size_t size, std::int64_t nowMs, int rotation = -1);
    // Gives up packets that were waited for long enough. Call it regularly.
    void poll(std::int64_t nowMs);
    std::optional<EncodedFrame> pop();
    // Whole frames that wait for pop().
    [[nodiscard]] std::size_t ready() const { return frames_.size(); }
    // The missing packets to ask for now; each one at most every 30 ms and four times.
    std::vector<std::uint16_t> takeMissing(std::int64_t nowMs);
    [[nodiscard]] bool needKeyFrame() const { return needKey_; }
    // The decoder failed or cannot follow: drops everything up to the next key frame.
    void requireKeyFrame();
    // The RTP time `ts` counted on in the same way as in the frames; nothing before the first frame.
    [[nodiscard]] std::optional<std::int64_t> timeOf(std::uint32_t ts) const;
    [[nodiscard]] DepacketizerStats const& stats() const { return stats_; }

private:
    struct Packet
    {
        RtpHeader header;
        int rotation = -1;
        std::int64_t atMs = 0;
        std::vector<std::uint8_t> payload;
    };
    void advance();
    void consume(Packet const& packet);
    void consumeVp8(Packet const& packet);
    void consumeH264(Packet const& packet);
    void addNal(std::uint8_t const* data, std::size_t size);
    void begin(std::uint32_t timestamp);
    void finish();
    void abandon();
    void malformed();

    VideoCodec codec_;
    int waitMs_;
    // Reordering: sequence numbers counted on over the 16-bit wrap.
    bool started_ = false;
    std::int64_t next_ = 0; // the next packet to consume
    std::map<std::int64_t, Packet> waiting_;
    std::int64_t gapSinceMs_ = -1; // when the gap at next_ was first seen, -1 = not looked up
    struct Request
    {
        std::int64_t lastMs = 0;
        int count = 0;
    };
    std::map<std::int64_t, Request> requests_;
    // The frame that is being put together.
    bool open_ = false;
    std::uint32_t openTs_ = 0;
    EncodedFrame frame_;
    bool pictureSeen_ = false;  // H.264: a slice is in it
    bool startsPicture_ = false; // H.264: its first slice is the first of the picture
    bool hasSps_ = false;
    std::vector<std::uint8_t> fragment_; // H.264: the NAL unit of an unfinished FU-A
    bool inFragment_ = false;
    // H.264 parameter sets by kind and id, for a key frame that comes without them.
    std::map<std::pair<int, unsigned>, std::vector<std::uint8_t>> parameters_;
    bool haveTs_ = false;
    std::int64_t lastTs_ = 0;
    int rotation_ = 0;
    bool needKey_ = true;
    std::deque<EncodedFrame> frames_;
    std::size_t frameBytes_ = 0;
    DepacketizerStats stats_;
};
} // namespace ttb
