#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace ttb
{
std::string hostname();
std::string primaryIpv4();
// Dotted IPv4 that can be announced: not 0.0.0.0 and not 127.0.0.0/8.
bool isAnnounceIpv4(std::string const& text);
// Bind and release a UDP socket. Empty address means 0.0.0.0.
bool udpBindAvailable(std::string const& address, int port, std::string* error);
// HTTP/1.0 GET. Returns the status code, or -1 when the request does not complete.
int httpGetStatus(std::string const& host, int port, std::string const& path, int timeoutMs);
int httpDelete(std::string const& host, int port, std::string const& path, int timeoutMs);
bool ipv4InCidr(std::string_view ip, std::string_view cidr);
std::uint64_t taiNowNs();
std::int64_t monoNowMs();
// The wall clock (UTC) as ISO 8601 with milliseconds, e.g. 2026-01-31T12:00:00.250Z.
std::string utcNowIso();
// Bind and release a TCP socket on 0.0.0.0:port.
bool tcpBindAvailable(int port, std::string* error);
} // namespace ttb
