#pragma once

#include <atomic>
#include <functional>
#include <string>
#include <vector>

namespace ttb
{
// TLS and proxy settings shared by every request. libcurl reads HTTPS_PROXY, HTTP_PROXY and
// NO_PROXY from the environment itself.
struct HttpOptions
{
    // PEM text of the CA bundle to trust; empty = libcurl's default (the system CAs).
    std::string caPem;
    bool verify = true;
    int timeoutMs = 5000;
};

struct HttpResult
{
    // 0 when the request did not complete (connect error, timeout); `error` says why.
    int status = 0;
    std::string body;
    std::string error;
    [[nodiscard]] bool ok() const { return status >= 200 && status < 300; }
};

// One blocking HTTP request. `headers` are "Name: value" lines.
HttpResult httpRequest(HttpOptions const& options, std::string const& method, std::string const& url, std::string const& body,
    std::vector<std::string> const& headers);

// A long-lived GET that hands every received chunk to `onData`. Returns when the server closes the
// stream, on an error, or soon after `stop` becomes true. `firstByteTimeoutMs` ends a stream that
// sends nothing at all within that time (a buffering proxy); the result's error then says so.
HttpResult httpStream(HttpOptions const& options, std::string const& url, std::vector<std::string> const& headers,
    std::function<void(char const*, std::size_t)> const& onData, std::atomic<bool> const& stop, int firstByteTimeoutMs);

// The system CA bundle plus the PEM file at `extraCaFile` (TALKTOME_CA_FILE adds a CA, for a
// TLS-intercepting proxy, without dropping the system ones). Empty `extraCaFile` gives "".
// False with `error` when a file cannot be read.
bool buildCaBundle(std::string const& extraCaFile, std::string* pem, std::string* error);

// curl_global_init / cleanup; call once at start and exit.
void httpGlobalInit();
void httpGlobalCleanup();
} // namespace ttb
