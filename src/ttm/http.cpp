#include "ttm/http.hpp"

#include <curl/curl.h>

#include <chrono>
#include <fstream>
#include <sstream>

namespace ttb
{
namespace
{
std::size_t collect(char* data, std::size_t size, std::size_t count, void* user)
{
    static_cast<std::string*>(user)->append(data, size * count);
    return size * count;
}

struct StreamState
{
    std::function<void(char const*, std::size_t)> const* onData = nullptr;
    std::atomic<bool> const* stop = nullptr;
    bool gotData = false;
    std::chrono::steady_clock::time_point start;
    int firstByteTimeoutMs = 0;
    bool firstByteTimedOut = false;
};

std::size_t streamWrite(char* data, std::size_t size, std::size_t count, void* user)
{
    auto* state = static_cast<StreamState*>(user);
    if (state->stop->load())
    {
        return 0; // ends the transfer
    }
    state->gotData = true;
    (*state->onData)(data, size * count);
    return size * count;
}

// Called about once a second while the transfer runs: lets stop and the first-byte timeout end it.
int streamProgress(void* user, curl_off_t, curl_off_t, curl_off_t, curl_off_t)
{
    auto* state = static_cast<StreamState*>(user);
    if (state->stop->load())
    {
        return 1;
    }
    if (!state->gotData && state->firstByteTimeoutMs > 0)
    {
        auto const waited = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - state->start).count();
        if (waited > state->firstByteTimeoutMs)
        {
            state->firstByteTimedOut = true;
            return 1;
        }
    }
    return 0;
}

curl_slist* headerList(std::vector<std::string> const& headers)
{
    curl_slist* list = nullptr;
    for (auto const& h : headers)
    {
        list = curl_slist_append(list, h.c_str());
    }
    return list;
}

void applyTls(CURL* curl, HttpOptions const& options)
{
    if (!options.caPem.empty())
    {
        // A blob replaces the default bundle, so caPem already holds the system CAs too.
        curl_blob blob{const_cast<char*>(options.caPem.data()), options.caPem.size(), CURL_BLOB_NOCOPY};
        curl_easy_setopt(curl, CURLOPT_CAINFO_BLOB, &blob);
    }
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, options.verify ? 1L : 0L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, options.verify ? 2L : 0L);
}
} // namespace

bool buildCaBundle(std::string const& extraCaFile, std::string* pem, std::string* error)
{
    pem->clear();
    if (extraCaFile.empty())
    {
        return true;
    }
    auto readAll = [](std::string const& path, std::string* out) {
        std::ifstream in(path, std::ios::binary);
        if (!in)
        {
            return false;
        }
        std::stringstream buffer;
        buffer << in.rdbuf();
        *out = buffer.str();
        return true;
    };
    std::string extra;
    if (!readAll(extraCaFile, &extra) || extra.find("-----BEGIN CERTIFICATE-----") == std::string::npos)
    {
        *error = "TALKTOME_CA_FILE: cannot read a PEM certificate from " + extraCaFile;
        return false;
    }
    std::string system;
    for (char const* path : {"/etc/ssl/certs/ca-certificates.crt", "/etc/pki/tls/certs/ca-bundle.crt"})
    {
        if (readAll(path, &system))
        {
            break;
        }
    }
    *pem = system + "\n" + extra + "\n";
    return true;
}

void httpGlobalInit()
{
    curl_global_init(CURL_GLOBAL_DEFAULT);
}

void httpGlobalCleanup()
{
    curl_global_cleanup();
}

HttpResult httpRequest(HttpOptions const& options, std::string const& method, std::string const& url, std::string const& body,
    std::vector<std::string> const& headers)
{
    HttpResult result;
    CURL* curl = curl_easy_init();
    if (curl == nullptr)
    {
        result.error = "curl_easy_init failed";
        return result;
    }
    auto all = headers;
    if (!body.empty() || method == "POST" || method == "PUT")
    {
        all.emplace_back("Content-Type: application/json");
    }
    all.emplace_back("Accept: application/json");
    auto* list = headerList(all);
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, method.c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, list);
    if (!body.empty() || method == "POST" || method == "PUT")
    {
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.c_str());
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(body.size()));
    }
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, collect);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &result.body);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, static_cast<long>(options.timeoutMs));
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, static_cast<long>(options.timeoutMs));
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    applyTls(curl, options);
    auto const code = curl_easy_perform(curl);
    if (code == CURLE_OK)
    {
        long status = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
        result.status = static_cast<int>(status);
    }
    else
    {
        result.error = curl_easy_strerror(code);
    }
    curl_slist_free_all(list);
    curl_easy_cleanup(curl);
    return result;
}

HttpResult httpStream(HttpOptions const& options, std::string const& url, std::vector<std::string> const& headers,
    std::function<void(char const*, std::size_t)> const& onData, std::atomic<bool> const& stop, int firstByteTimeoutMs)
{
    HttpResult result;
    CURL* curl = curl_easy_init();
    if (curl == nullptr)
    {
        result.error = "curl_easy_init failed";
        return result;
    }
    auto all = headers;
    all.emplace_back("Accept: text/event-stream");
    all.emplace_back("Cache-Control: no-cache");
    auto* list = headerList(all);
    StreamState state;
    state.onData = &onData;
    state.stop = &stop;
    state.start = std::chrono::steady_clock::now();
    state.firstByteTimeoutMs = firstByteTimeoutMs;
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, list);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, streamWrite);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &state);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, streamProgress);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &state);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, static_cast<long>(options.timeoutMs));
    // The server sends a heartbeat every 25 s: 60 s without a byte means the stream is dead.
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 60L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_TCP_KEEPALIVE, 1L);
    applyTls(curl, options);
    auto const code = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    result.status = static_cast<int>(status);
    if (state.firstByteTimedOut)
    {
        result.error = "first_byte_timeout";
    }
    else if (code != CURLE_OK && !stop.load())
    {
        result.error = curl_easy_strerror(code);
    }
    curl_slist_free_all(list);
    curl_easy_cleanup(curl);
    return result;
}
} // namespace ttb
