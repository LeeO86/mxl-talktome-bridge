#include "rtp/rtp.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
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
