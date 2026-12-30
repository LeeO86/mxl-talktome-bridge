#pragma once

#include <cstdint>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace ttb
{
struct RtpHeader
{
    bool marker = false;
    int payloadType = 0;
    std::uint16_t sequence = 0;
    std::uint32_t timestamp = 0;
    std::uint32_t ssrc = 0;
};

// Writes a 12-byte RTP header (version 2, no CSRC, no extension) followed by `payload`.
std::vector<std::uint8_t> buildRtp(RtpHeader const& header, std::uint8_t const* payload, std::size_t size);
// Parses an RTP packet; skips CSRCs, a header extension and padding. Nothing for RTCP (PT 200–204
// with the marker bit counted in) or a malformed packet.
std::optional<RtpHeader> parseRtp(std::uint8_t const* data, std::size_t size, std::uint8_t const** payload, std::size_t* payloadSize);
// True for an RTCP packet in a muxed stream (RFC 5761: second byte 192–223).
bool isRtcp(std::uint8_t const* data, std::size_t size);
// The first byte of the header extension `id` (RFC 8285, one-byte and two-byte form). Nothing when the
// packet does not have it.
std::optional<std::uint8_t> rtpExtension(std::uint8_t const* data, std::size_t size, int id);
// An empty RTCP receiver report (RC = 0) from `ssrc`: the RTP handshake and keepalive packet.
std::vector<std::uint8_t> buildRtcpReceiverReport(std::uint32_t ssrc);
// The same with a picture loss indication for `media` (RFC 4585, PT 206, FMT 1): asks for a key frame.
std::vector<std::uint8_t> buildRtcpPli(std::uint32_t ssrc, std::uint32_t media);
// The same with a generic NACK (RFC 4585, PT 205, FMT 1) for `missing`, ascending sequence numbers.
std::vector<std::uint8_t> buildRtcpNack(std::uint32_t ssrc, std::uint32_t media, std::vector<std::uint16_t> const& missing);

// What an RTCP sender report says: the media with RTP time `rtp` belongs to the wall clock time `ntpNs`
// (nanoseconds since 1900 on the sender's clock).
struct SenderReport
{
    std::int64_t ntpNs = 0;
    std::uint32_t rtp = 0;
};
// The sender report of `ssrc` in a compound RTCP packet.
std::optional<SenderReport> parseSenderReport(std::uint8_t const* data, std::size_t size, std::uint32_t ssrc);

// A non-blocking UDP socket.
class UdpSocket
{
public:
    UdpSocket() = default;
    ~UdpSocket();
    UdpSocket(UdpSocket const&) = delete;
    UdpSocket& operator=(UdpSocket const&) = delete;
    UdpSocket(UdpSocket&& other) noexcept;
    UdpSocket& operator=(UdpSocket&& other) noexcept;

    // Binds 0.0.0.0:port (0 = any). False when the port is taken.
    bool bind(int port);
    void close();
    [[nodiscard]] bool isOpen() const { return fd_ >= 0; }
    [[nodiscard]] int localPort() const;
    bool sendTo(std::string const& ip, int port, std::uint8_t const* data, std::size_t size);
    // One datagram, or -1 when none is waiting.
    long receive(std::uint8_t* buffer, std::size_t size);
    // Waits until a datagram is there, at most `ms`.
    void wait(int ms) const;

private:
    int fd_ = -1;
};

// The local UDP receive ports (RTP_PORT_MIN..RTP_PORT_MAX), one per consumed producer.
class PortPool
{
public:
    PortPool(int min, int max);
    // Binds a free port of the pool into `socket`; false when all are in use or taken.
    bool acquire(UdpSocket& socket);
    void release(int port);
    [[nodiscard]] int inUse() const;
    [[nodiscard]] int size() const { return max_ - min_ + 1; }

private:
    int min_;
    int max_;
    int next_;
    mutable std::mutex mu_;
    std::set<int> used_;
};
} // namespace ttb
