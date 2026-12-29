#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "util/net.hpp"

namespace ttb
{
// A media thread that must keep moving calls beat() in every turn of its loop; /livez asks stalled().
class Heartbeat
{
public:
    explicit Heartbeat(std::string name) : name_(std::move(name))
    {
        std::lock_guard const lock(mu());
        all().push_back(this);
    }
    ~Heartbeat()
    {
        std::lock_guard const lock(mu());
        all().erase(std::find(all().begin(), all().end(), this));
    }
    Heartbeat(Heartbeat const&) = delete;
    Heartbeat& operator=(Heartbeat const&) = delete;

    void beat() { last_.store(monoNowMs()); }
    // Not watched any more (the loop ended, or is told to end) until the next beat().
    void end() { last_.store(kIdle); }

    // The names of the threads that have not moved for `limitMs`, separated by commas ("" = none).
    static std::string stalled(std::int64_t limitMs = 10'000)
    {
        std::string names;
        std::lock_guard const lock(mu());
        for (auto const* heartbeat : all())
        {
            auto const last = heartbeat->last_.load();
            if (last != kIdle && monoNowMs() - last > limitMs)
            {
                names += (names.empty() ? "" : ", ") + heartbeat->name_;
            }
        }
        return names;
    }

private:
    static constexpr std::int64_t kIdle = -1;
    static std::mutex& mu()
    {
        static std::mutex mutex;
        return mutex;
    }
    static std::vector<Heartbeat*>& all()
    {
        static std::vector<Heartbeat*> list;
        return list;
    }
    std::string name_;
    std::atomic<std::int64_t> last_{kIdle};
};
} // namespace ttb
