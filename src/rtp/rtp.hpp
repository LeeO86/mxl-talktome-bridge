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
// An empty RTCP receiver report (RC = 0) from `ssrc`: the RTP handshake and keepalive packet.
std::vector<std::uint8_t> buildRtcpReceiverReport(std::uint32_t ssrc);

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
