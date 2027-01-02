#include "rtp/depacketizer.hpp"

#include <algorithm>
#include <iterator>

namespace ttb
{
namespace
{
constexpr std::size_t kMaxWaiting = 2048;             // packets; a key frame of 2 MB has about 1700
constexpr std::int64_t kSequenceJump = 3000;          // farther away: another numbering, not a loss
constexpr std::size_t kMaxFrameBytes = 8 * 1024 * 1024;
constexpr std::size_t kMaxReady = 30;                 // whole frames that wait for the decoder: 1 s at 30 fps
constexpr std::size_t kMaxReadyBytes = 16 * 1024 * 1024;
constexpr std::size_t kMaxParameterBytes = 4096;
constexpr std::int64_t kRequestEveryMs = 30;
constexpr int kMaxRequests = 4;
constexpr std::size_t kMaxRequested = 256;            // missing packets asked for at once

// Exp-Golomb ue(v) from `bit` on; nothing at the end of the data or above 16 bits.
std::optional<unsigned> readUe(std::uint8_t const* data, std::size_t size, std::size_t bit)
{
    auto const at = [&](std::size_t i) { return (data[i / 8] >> (7 - i % 8)) & 1; };
    std::size_t zeros = 0;
    while (bit < size * 8 && at(bit) == 0)
    {
        ++zeros;
        ++bit;
        if (zeros > 16)
        {
            return std::nullopt;
        }
    }
    if (bit + zeros >= size * 8)
    {
        return std::nullopt;
    }
    unsigned value = 0;
    for (std::size_t i = 0; i <= zeros; ++i)
    {
        value = (value << 1) | static_cast<unsigned>(at(bit + i));
    }
    return value - 1;
}
} // namespace

VideoDepacketizer::VideoDepacketizer(VideoCodec codec, int waitMs) : codec_(codec), waitMs_(waitMs)
{
}

void VideoDepacketizer::push(RtpHeader const& header, std::uint8_t const* payload, std::size_t size, std::int64_t nowMs, int rotation)
{
    ++stats_.packets;
    std::int64_t const sequence = started_ ? next_ + static_cast<std::int16_t>(static_cast<std::uint16_t>(header.sequence - static_cast<std::uint16_t>(next_)))
                                           : header.sequence;
    if (!started_)
    {
        started_ = true;
        next_ = sequence;
    }
    if (sequence > next_ + kSequenceJump || sequence < next_ - kSequenceJump)
    {
        // The sender numbers from somewhere else: start again here.
        waiting_.clear();
        requests_.clear();
        gapSinceMs_ = -1;
        next_ = sequence;
        abandon();
        needKey_ = true;
    }
    if (sequence < next_)
    {
        ++stats_.late;
        return;
    }
    bool const filled = !waiting_.empty() && sequence < std::prev(waiting_.end())->first;
    if (!waiting_.emplace(sequence, Packet{header, rotation, nowMs, std::vector<std::uint8_t>(payload, payload + size)}).second)
    {
        ++stats_.late;
        return;
    }
    if (filled)
    {
        ++stats_.recovered;
    }
    advance();
    poll(nowMs);
}

void VideoDepacketizer::advance()
{
    while (!waiting_.empty() && waiting_.begin()->first == next_)
    {
        auto const node = waiting_.extract(waiting_.begin());
        ++next_;
        gapSinceMs_ = -1;
        consume(node.mapped());
    }
}

void VideoDepacketizer::poll(std::int64_t nowMs)
{
    while (!waiting_.empty())
    {
        if (gapSinceMs_ < 0)
        {
            // The first packet that came after the missing one. It is not always the next in the order.
            auto const first = std::min_element(waiting_.begin(), waiting_.end(), [](auto const& a, auto const& b) { return a.second.atMs < b.second.atMs; });
            gapSinceMs_ = first->second.atMs;
        }
        if (nowMs - gapSinceMs_ < waitMs_ && waiting_.size() <= kMaxWaiting)
        {
            break;
        }
        stats_.lost += static_cast<std::uint64_t>(waiting_.begin()->first - next_);
        next_ = waiting_.begin()->first;
        abandon();
        needKey_ = true;
        advance();
    }
    requests_.erase(requests_.begin(), requests_.lower_bound(next_));
}

std::vector<std::uint16_t> VideoDepacketizer::takeMissing(std::int64_t nowMs)
{
    std::vector<std::uint16_t> out;
    std::int64_t sequence = next_;
    for (auto const& [have, packet] : waiting_)
    {
        for (; sequence < have && out.size() < kMaxRequested; ++sequence)
        {
            auto& request = requests_[sequence];
            if (request.count < kMaxRequests && (request.count == 0 || nowMs - request.lastMs >= kRequestEveryMs))
            {
                ++request.count;
                request.lastMs = nowMs;
                out.push_back(static_cast<std::uint16_t>(sequence));
            }
        }
        if (out.size() >= kMaxRequested)
        {
            break;
        }
        sequence = have + 1;
    }
    return out;
}

std::optional<EncodedFrame> VideoDepacketizer::pop()
{
    if (frames_.empty())
    {
        return std::nullopt;
    }
    auto frame = std::move(frames_.front());
    frames_.pop_front();
    frameBytes_ -= frame.data.size();
    return frame;
}

void VideoDepacketizer::requireKeyFrame()
{
    stats_.dropped += frames_.size();
    frames_.clear();
    frameBytes_ = 0;
    needKey_ = true;
}

std::optional<std::int64_t> VideoDepacketizer::timeOf(std::uint32_t ts) const
{
    return haveTs_ ? std::optional(lastTs_ + static_cast<std::int32_t>(ts - static_cast<std::uint32_t>(lastTs_))) : std::nullopt;
}

void VideoDepacketizer::malformed()
{
    ++stats_.malformed;
    abandon();
    needKey_ = true;
}

// Drops the unfinished frame.
void VideoDepacketizer::abandon()
{
    if (open_)
    {
        ++stats_.dropped;
    }
    open_ = false;
    inFragment_ = false;
    fragment_.clear();
    frame_ = {};
}

void VideoDepacketizer::begin(std::uint32_t timestamp)
{
    open_ = true;
    openTs_ = timestamp;
    frame_ = {};
    pictureSeen_ = false;
    startsPicture_ = false;
    hasSps_ = false;
    inFragment_ = false;
    fragment_.clear();
}

void VideoDepacketizer::consume(Packet const& packet)
{
    if (packet.rotation >= 0)
    {
        rotation_ = packet.rotation;
    }
    if (packet.payload.empty())
    {
        return; // padding: only its number counts
    }
    if (codec_ == VideoCodec::Vp8)
    {
        consumeVp8(packet);
    }
    else
    {
        consumeH264(packet);
    }
    if (frame_.data.size() + fragment_.size() > kMaxFrameBytes)
    {
        malformed();
    }
    if (open_ && packet.header.marker)
    {
        finish();
    }
}

void VideoDepacketizer::consumeVp8(Packet const& packet)
{
    // RFC 7741 4.2: X R N S R PID | I L T K | PictureID (1 or 2 bytes) | TL0PICIDX | TID Y KEYIDX
    auto const& p = packet.payload;
    std::size_t at = 1;
    if ((p[0] & 0x80) != 0)
    {
        if (p.size() < 2)
        {
            malformed();
            return;
        }
        std::uint8_t const extended = p[1];
        at = 2;
        if ((extended & 0x80) != 0)
        {
            at += at < p.size() && (p[at] & 0x80) != 0 ? 2 : 1;
        }
        at += (extended & 0x40) != 0 ? 1 : 0;
        at += (extended & 0x30) != 0 ? 1 : 0;
    }
    if (at >= p.size())
    {
        malformed();
        return;
    }
    bool const start = (p[0] & 0x10) != 0 && (p[0] & 0x07) == 0;
    if (start)
    {
        if (open_)
        {
            // The frame before it has no end although no packet is missing.
            abandon();
            needKey_ = true;
        }
        begin(packet.header.timestamp);
        // RFC 7741 4.3: bit 0 is 0 in a key frame, which goes on with the start code 9d 01 2a.
        frame_.key = (p[at] & 0x01) == 0;
        if (frame_.key && (p.size() < at + 10 || p[at + 3] != 0x9d || p[at + 4] != 0x01 || p[at + 5] != 0x2a))
        {
            malformed();
            return;
        }
    }
    else if (!open_)
    {
        return; // the rest of a frame that was dropped
    }
    else if (packet.header.timestamp != openTs_)
    {
        malformed();
        return;
    }
    frame_.data.insert(frame_.data.end(), p.begin() + static_cast<std::ptrdiff_t>(at), p.end());
}

void VideoDepacketizer::consumeH264(Packet const& packet)
{
    auto const& p = packet.payload;
    if (open_ && packet.header.timestamp != openTs_)
    {
        finish(); // no marker bit on the last packet
    }
    if (!open_)
    {
        begin(packet.header.timestamp);
    }
    int const type = p[0] & 0x1F;
    if (inFragment_ && type != 28)
    {
        malformed();
        return;
    }
    if (type >= 1 && type <= 23)
    {
        addNal(p.data(), p.size());
    }
    else if (type == 24)
    {
        // STAP-A: 16-bit size and NAL unit, again and again.
        std::size_t at = 1;
        while (at < p.size())
        {
            std::size_t const size = at + 2 <= p.size() ? (static_cast<std::size_t>(p[at]) << 8) | p[at + 1] : 0;
            at += 2;
            if (size == 0 || at + size > p.size())
            {
                malformed();
                return;
            }
            addNal(p.data() + at, size);
            at += size;
        }
    }
    else if (type == 28)
    {
        // FU-A: indicator (F, NRI, 28), header (S, E, R, type), a piece of the NAL unit.
        if (p.size() < 3)
        {
            malformed();
            return;
        }
        bool const start = (p[1] & 0x80) != 0;
        bool const end = (p[1] & 0x40) != 0;
        if (start == inFragment_ || (start && end))
        {
            malformed(); // no start, a second start, or both in one packet
            return;
        }
        if (start)
        {
            inFragment_ = true;
            fragment_.assign(1, static_cast<std::uint8_t>((p[0] & 0xE0) | (p[1] & 0x1F)));
        }
        fragment_.insert(fragment_.end(), p.begin() + 2, p.end());
        if (end)
        {
            inFragment_ = false;
            addNal(fragment_.data(), fragment_.size());
            fragment_.clear();
        }
    }
    else
    {
        malformed(); // not in packetization-mode 1 (STAP-B, MTAP, FU-B) or reserved
    }
}

void VideoDepacketizer::addNal(std::uint8_t const* data, std::size_t size)
{
    int const type = data[0] & 0x1F;
    if (type == 7 || type == 8)
    {
        // Kept by id: pic_parameter_set_id comes first, seq_parameter_set_id after profile and level.
        auto const id = readUe(data + 1, size - 1, type == 7 ? 24 : 0);
        if (!id || *id > (type == 7 ? 31U : 255U) || size > kMaxParameterBytes)
        {
            ++stats_.malformed;
            return;
        }
        parameters_[{type, *id}].assign(data, data + size);
        hasSps_ = hasSps_ || type == 7;
    }
    if (type == 1 || type == 5)
    {
        if (!pictureSeen_)
        {
            pictureSeen_ = true;
            // first_mb_in_slice, the first thing in a slice, is ue(v): 0 is a single 1 bit. Otherwise the
            // start of the picture is missing.
            startsPicture_ = size > 1 && (data[1] & 0x80) != 0;
            frame_.key = type == 5;
        }
    }
    static std::uint8_t const startCode[4] = {0, 0, 0, 1};
    frame_.data.insert(frame_.data.end(), startCode, startCode + 4);
    frame_.data.insert(frame_.data.end(), data, data + size);
}

// The open frame is whole: gives it out, unless it needs a key frame that was not there.
void VideoDepacketizer::finish()
{
    if (codec_ == VideoCodec::H264)
    {
        if (inFragment_)
        {
            malformed();
            return;
        }
        if (!pictureSeen_)
        {
            // Only parameter sets or SEI: the sets are kept, the next key frame gets them.
            open_ = false;
            return;
        }
        if (!startsPicture_)
        {
            malformed();
            return;
        }
        if (frame_.key && !hasSps_)
        {
            std::vector<std::uint8_t> sets;
            for (auto const& [key, nal] : parameters_)
            {
                sets.insert(sets.end(), {0, 0, 0, 1});
                sets.insert(sets.end(), nal.begin(), nal.end());
            }
            frame_.data.insert(frame_.data.begin(), sets.begin(), sets.end());
            if (parameters_.empty())
            {
                frame_.key = false; // nothing can be decoded without them
                needKey_ = true;
            }
        }
    }
    open_ = false;
    if (needKey_ && !frame_.key)
    {
        ++stats_.dropped;
        return;
    }
    needKey_ = false;
    // Counted on from the last frame, so the 32-bit wrap (every 13 hours) does not show.
    lastTs_ = timeOf(openTs_).value_or(openTs_);
    haveTs_ = true;
    frame_.timestamp = lastTs_;
    frame_.rotation = rotation_;
    frameBytes_ += frame_.data.size();
    frames_.push_back(std::move(frame_));
    frame_ = {};
    ++stats_.frames;
    if (frames_.size() > kMaxReady || frameBytes_ > kMaxReadyBytes)
    {
        ++stats_.overflows;
        requireKeyFrame();
    }
}
} // namespace ttb
