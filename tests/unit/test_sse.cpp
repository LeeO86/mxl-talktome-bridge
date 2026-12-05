#include "ttm/sse.hpp"

#include <doctest/doctest.h>

#include <string>

using namespace ttb;

TEST_CASE("SSE events across chunks, comments and CRLF")
{
    SseParser p;
    std::string const stream = "retry: 1000\r\n\r\n: heartbeat\n\nevent: bridge-event\ndata: {\"id\":\"1\",\r\ndata: \"event\":\"x\"}\n\nevent: bridge-event\ndata:{\"id\":\"2\"}\r\r";
    std::vector<SseEvent> all;
    for (char c : stream)
    {
        auto const out = p.feed(&c, 1);
        all.insert(all.end(), out.begin(), out.end());
    }
    REQUIRE(all.size() == 2);
    CHECK(all[0].event == "bridge-event");
    CHECK(all[0].data == "{\"id\":\"1\",\n\"event\":\"x\"}");
    CHECK(all[1].data == "{\"id\":\"2\"}");
    CHECK(p.started());
}

TEST_CASE("SSE: a comment alone dispatches nothing")
{
    SseParser p;
    std::string const s = ": heartbeat\n\n";
    CHECK(p.feed(s.data(), s.size()).empty());
    CHECK(p.started());
}
