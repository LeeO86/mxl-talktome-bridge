#include "rtp/rtp.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <utility>

namespace ttb
{
namespace
{
void put16(std::vector<std::uint8_t>& out, std::size_t at, std::uint16_t v)
{
    out[at] = static_cast<std::uint8_t>(v >> 8);
    out[at + 1] = static_cast<std::uint8_t>(v);
}

void put32(std::vector<std::uint8_t>& out, std::size_t at, std::uint32_t v)
{
    out[at] = static_cast<std::uint8_t>(v >> 24);
    out[at + 1] = static_cast<std::uint8_t>(v >> 16);
    out[at + 2] = static_cast<std::uint8_t>(v >> 8);
    out[at + 3] = static_cast<std::uint8_t>(v);
}

std::uint32_t get32(std::uint8_t const* p)
{
    return (std::uint32_t{p[0]} << 24) | (std::uint32_t{p[1]} << 16) | (std::uint32_t{p[2]} << 8) | p[3];
}
} // namespace

std::vector<std::uint8_t> buildRtp(RtpHeader const& h, std::uint8_t const* payload, std::size_t size)
{
    std::vector<std::uint8_t> out(12 + size);
    out[0] = 0x80;
    out[1] = static_cast<std::uint8_t>((h.marker ? 0x80 : 0) | (h.payloadType & 0x7f));
    put16(out, 2, h.sequence);
    put32(out, 4, h.timestamp);
    put32(out, 8, h.ssrc);
    if (size > 0)
    {
        std::copy(payload, payload + size, out.begin() + 12);
    }
    return out;
}

bool isRtcp(std::uint8_t const* data, std::size_t size)
{
    return size >= 2 && (data[0] >> 6) == 2 && data[1] >= 192 && data[1] <= 223;
}

std::optional<RtpHeader> parseRtp(std::uint8_t const* data, std::size_t size, std::uint8_t const** payload, std::size_t* payloadSize)
{
    if (size < 12 || (data[0] >> 6) != 2 || isRtcp(data, size))
    {
        return std::nullopt;
    }
    RtpHeader h;
    h.marker = (data[1] & 0x80) != 0;
    h.payloadType = data[1] & 0x7f;
    h.sequence = static_cast<std::uint16_t>((data[2] << 8) | data[3]);
    h.timestamp = get32(data + 4);
    h.ssrc = get32(data + 8);
    std::size_t offset = 12 + 4 * static_cast<std::size_t>(data[0] & 0x0f);
    if ((data[0] & 0x10) != 0)
    {
        if (offset + 4 > size)
        {
            return std::nullopt;
        }
        std::size_t const words = (static_cast<std::size_t>(data[offset + 2]) << 8) | data[offset + 3];
        offset += 4 + 4 * words;
    }
    std::size_t end = size;
    if ((data[0] & 0x20) != 0)
    {
        std::size_t const padding = data[size - 1];
        if (padding == 0 || padding > size)
        {
            return std::nullopt;
        }
        end -= padding;
    }
    if (offset > end)
    {
        return std::nullopt;
    }
    *payload = data + offset;
    *payloadSize = end - offset;
    return h;
}

std::optional<std::uint8_t> rtpExtension(std::uint8_t const* data, std::size_t size, int id)
{
    if (size < 12 || (data[0] & 0x10) == 0)
    {
        return std::nullopt;
    }
    std::size_t at = 12 + 4 * static_cast<std::size_t>(data[0] & 0x0f);
    if (at + 4 > size)
    {
        return std::nullopt;
    }
    int const profile = (data[at] << 8) | data[at + 1];
    std::size_t const words = (static_cast<std::size_t>(data[at + 2]) << 8) | data[at + 3];
    at += 4;
    std::size_t const end = at + 4 * words;
    bool const oneByte = profile == 0xBEDE;
    if (end > size || (!oneByte && (profile & 0xFFF0) != 0x1000))
    {
        return std::nullopt;
    }
    while (at < end)
    {
        if (data[at] == 0)
        {
            ++at; // padding
            continue;
        }
        int const element = oneByte ? data[at] >> 4 : data[at];
        if (oneByte && element == 15)
        {
            break;
        }
        if (!oneByte && at + 1 >= end)
        {
            break;
        }
        std::size_t const length = oneByte ? static_cast<std::size_t>(data[at] & 0x0f) + 1 : data[at + 1];
        at += oneByte ? 1 : 2;
        if (at + length > end)
        {
            break;
        }
        if (element == id && length > 0)
        {
            return data[at];
        }
        at += length;
    }
    return std::nullopt;
}

std::vector<std::uint8_t> buildRtcpPli(std::uint32_t ssrc, std::uint32_t media)
{
    auto out = buildRtcpReceiverReport(ssrc);
    out.resize(20);
    out[8] = 0x81;
    out[9] = 206;
    put16(out, 10, 2);
    put32(out, 12, ssrc);
    put32(out, 16, media);
    return out;
}

std::vector<std::uint8_t> buildRtcpNack(std::uint32_t ssrc, std::uint32_t media, std::vector<std::uint16_t> const& missing)
{
    // One entry: a lost packet and a bit mask of the 16 after it.
    std::vector<std::pair<std::uint16_t, std::uint16_t>> entries;
    for (auto const sequence : missing)
    {
        auto const step = entries.empty() ? 0 : static_cast<std::uint16_t>(sequence - entries.back().first);
        if (!entries.empty() && step >= 1 && step <= 16)
        {
            entries.back().second = static_cast<std::uint16_t>(entries.back().second | (1U << (step - 1)));
        }
        else if (entries.empty() || step != 0)
        {
            entries.emplace_back(sequence, std::uint16_t{0});
        }
    }
    auto out = buildRtcpReceiverReport(ssrc);
    out.resize(20 + 4 * entries.size());
    out[8] = 0x81;
    out[9] = 205;
    put16(out, 10, static_cast<std::uint16_t>(2 + entries.size()));
    put32(out, 12, ssrc);
    put32(out, 16, media);
    for (std::size_t i = 0; i < entries.size(); ++i)
    {
        put16(out, 20 + 4 * i, entries[i].first);
        put16(out, 22 + 4 * i, entries[i].second);
    }
    return out;
}

std::optional<SenderReport> parseSenderReport(std::uint8_t const* data, std::size_t size, std::uint32_t ssrc)
{
    std::size_t at = 0;
    while (at + 4 <= size && (data[at] >> 6) == 2)
    {
        std::size_t const length = 4 * (((static_cast<std::size_t>(data[at + 2]) << 8) | data[at + 3]) + 1);
        if (at + length > size)
        {
            break;
        }
        if (data[at + 1] == 200 && length >= 28 && get32(data + at + 4) == ssrc)
        {
            std::uint64_t const seconds = get32(data + at + 8);
            std::uint64_t const fraction = get32(data + at + 12);
            SenderReport report;
            report.ntpNs = static_cast<std::int64_t>(seconds * 1'000'000'000ULL + ((fraction * 1'000'000'000ULL) >> 32));
            report.rtp = get32(data + at + 16);
            return report;
        }
        at += length;
    }
    return std::nullopt;
}

std::vector<std::uint8_t> buildRtcpReceiverReport(std::uint32_t ssrc)
{
    // V=2, P=0, RC=0, PT=201 (RR), length = 1 (two 32-bit words minus one).
    std::vector<std::uint8_t> out(8);
    out[0] = 0x80;
    out[1] = 201;
    put16(out, 2, 1);
    put32(out, 4, ssrc);
    return out;
}

UdpSocket::~UdpSocket()
{
    close();
}

UdpSocket::UdpSocket(UdpSocket&& other) noexcept : fd_(std::exchange(other.fd_, -1))
{
}

UdpSocket& UdpSocket::operator=(UdpSocket&& other) noexcept
{
    if (this != &other)
    {
        close();
        fd_ = std::exchange(other.fd_, -1);
    }
    return *this;
}

bool UdpSocket::bind(int port)
{
    close();
    fd_ = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd_ < 0)
    {
        return false;
    }
    // A larger receive buffer rides out a slow media tick without drops.
    int const bytes = 1 << 20;
    ::setsockopt(fd_, SOL_SOCKET, SO_RCVBUF, &bytes, sizeof(bytes));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(static_cast<std::uint16_t>(port));
    if (::bind(fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0)
    {
        close();
        return false;
    }
    return true;
}

void UdpSocket::close()
{
    if (fd_ >= 0)
    {
        ::close(fd_);
        fd_ = -1;
    }
}

int UdpSocket::localPort() const
{
    sockaddr_in addr{};
    socklen_t len = sizeof(addr);
    if (fd_ < 0 || ::getsockname(fd_, reinterpret_cast<sockaddr*>(&addr), &len) != 0)
    {
        return 0;
    }
    return ntohs(addr.sin_port);
}

bool UdpSocket::sendTo(std::string const& ip, int port, std::uint8_t const* data, std::size_t size)
{
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<std::uint16_t>(port));
    if (fd_ < 0 || ::inet_pton(AF_INET, ip.c_str(), &addr.sin_addr) != 1)
    {
        return false;
    }
    return ::sendto(fd_, data, size, 0, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == static_cast<ssize_t>(size);
}

long UdpSocket::receive(std::uint8_t* buffer, std::size_t size)
{
    if (fd_ < 0)
    {
        return -1;
    }
    auto const n = ::recv(fd_, buffer, size, 0);
    return n < 0 ? -1 : static_cast<long>(n);
}

void UdpSocket::wait(int ms) const
{
    pollfd entry{fd_, POLLIN, 0};
    ::poll(&entry, 1, ms);
}

PortPool::PortPool(int min, int max) : min_(min), max_(max), next_(min)
{
}

bool PortPool::acquire(UdpSocket& socket)
{
    std::lock_guard const lock(mu_);
    int const count = max_ - min_ + 1;
    for (int i = 0; i < count; ++i)
    {
        int const port = next_;
        next_ = next_ >= max_ ? min_ : next_ + 1;
        if (used_.count(port) != 0)
        {
            continue;
        }
        if (socket.bind(port))
        {
            used_.insert(port);
            return true;
        }
    }
    return false;
}

void PortPool::release(int port)
{
    std::lock_guard const lock(mu_);
    used_.erase(port);
}

int PortPool::inUse() const
{
    std::lock_guard const lock(mu_);
    return static_cast<int>(used_.size());
}
} // namespace ttb
