#pragma once

#include <string>
#include <vector>

namespace ttb
{
struct SseEvent
{
    std::string id;
    std::string event = "message";
    std::string data;
};

// Incremental server-sent events parser (WHATWG rules that matter here): lines end with LF, CR LF
// or CR; "field: value" with one optional space after the colon; lines starting with ':' are
// comments (TalkToMe's heartbeat); a blank line dispatches the event if it has data; `data` lines
// are joined with LF; `retry` is ignored (the bridge has its own backoff).
class SseParser
{
public:
    std::vector<SseEvent> feed(char const* data, std::size_t size);
    // True once any byte was fed (the stream is alive, also for comments).
    [[nodiscard]] bool started() const { return started_; }

private:
    void line(std::string const& text, std::vector<SseEvent>& out);

    std::string buffer_;
    bool lastWasCr_ = false;
    bool started_ = false;
    SseEvent current_;
    bool hasData_ = false;
};
} // namespace ttb
