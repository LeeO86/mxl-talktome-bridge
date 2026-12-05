#include "ttm/sse.hpp"

namespace ttb
{
std::vector<SseEvent> SseParser::feed(char const* data, std::size_t size)
{
    std::vector<SseEvent> out;
    if (size > 0)
    {
        started_ = true;
    }
    for (std::size_t i = 0; i < size; ++i)
    {
        char const c = data[i];
        if (c == '\n' && lastWasCr_)
        {
            // The LF of a CR LF pair: the CR already ended the line.
            lastWasCr_ = false;
            continue;
        }
        lastWasCr_ = c == '\r';
        if (c == '\n' || c == '\r')
        {
            line(buffer_, out);
            buffer_.clear();
            continue;
        }
        buffer_.push_back(c);
        if (buffer_.size() > 1 << 20)
        {
            // A line over 1 MiB is not an event of this API: drop it rather than grow forever.
            buffer_.clear();
        }
    }
    return out;
}

void SseParser::line(std::string const& text, std::vector<SseEvent>& out)
{
    if (text.empty())
    {
        if (hasData_)
        {
            if (!current_.data.empty() && current_.data.back() == '\n')
            {
                current_.data.pop_back();
            }
            out.push_back(current_);
        }
        // The id persists between events (last event id); the rest is reset.
        std::string const lastId = current_.id;
        current_ = SseEvent{};
        current_.id = lastId;
        hasData_ = false;
        return;
    }
    if (text[0] == ':')
    {
        return;
    }
    auto const colon = text.find(':');
    std::string field = colon == std::string::npos ? text : text.substr(0, colon);
    std::string value = colon == std::string::npos ? std::string() : text.substr(colon + 1);
    if (!value.empty() && value[0] == ' ')
    {
        value.erase(0, 1);
    }
    if (field == "data")
    {
        current_.data += value + "\n";
        hasData_ = true;
    }
    else if (field == "event")
    {
        current_.event = value.empty() ? "message" : value;
    }
    else if (field == "id")
    {
        if (value.find('\0') == std::string::npos)
        {
            current_.id = value;
        }
    }
}
} // namespace ttb
