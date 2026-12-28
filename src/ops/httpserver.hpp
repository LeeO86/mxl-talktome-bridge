#pragma once

#include <atomic>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace ttb
{
struct HttpRequest
{
    std::string method;
    std::string path;
    std::string query;
    std::string body;
    std::vector<std::pair<std::string, std::string>> headers;
    [[nodiscard]] std::string header(std::string const& name) const;
};

struct HttpResponse
{
    int status = 200;
    std::string contentType = "application/json; charset=utf-8";
    std::string body;
    std::vector<std::pair<std::string, std::string>> headers;
};

using HttpHandler = std::function<HttpResponse(HttpRequest const&)>;

class HttpServer
{
public:
    HttpServer();
    ~HttpServer();

    void setHandler(HttpHandler handler);
    bool start(int port);
    void stop();
    [[nodiscard]] int port() const;
    void broadcast(std::string const& text);

private:
    struct WsClient;
    void acceptLoop();
    void handle(int fd);
    // Takes the socket out of requests_ (a stopped or evicted one is no longer in it) and closes it.
    void closeRequest(int fd);
    void serveWebSocket(WsClient& client);

    HttpHandler handler_;
    int port_ = 0;
    int listenFd_ = -1;
    std::atomic<bool> running_{false};
    std::thread thread_;
    std::mutex clientsMu_;
    std::vector<std::shared_ptr<WsClient>> clients_;
    std::mutex requestsMu_;
    std::deque<int> requests_; // open sockets of normal requests, the oldest first
    std::atomic<int> requestThreads_{0};
};
} // namespace ttb
