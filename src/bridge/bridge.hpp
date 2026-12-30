#pragma once

#include "bridge/media.hpp"
#include "bridge/port.hpp"
#include "config/store.hpp"
#include "nmos/ids.hpp"
#include "tally/talktome_tally.hpp"
#include "ttm/api.hpp"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace ttb
{
class MxlDomain;

// TalkToMe's version the bridge was tested against (SPECIFICATION.md §3).
inline constexpr char kTestedTalkToMe[] = "1.6.10";
// True when `version` (e.g. "1.6.11", "v1.7.0-dev.3") is newer than kTestedTalkToMe.
bool newerThanTested(std::string const& version);

struct BridgeCounters
{
    std::atomic<std::uint64_t> announces{0};
    std::atomic<std::uint64_t> announceFailures{0};
    std::atomic<std::uint64_t> sseDisconnects{0};
    std::map<std::string, std::uint64_t> sessionRecreated; // reason → count (mu_)
};

// One TalkToMe bridge (F1): announce, config poll, status, the ports, tally sending, and the event
// mode (F10). Runs its own thread; ports run theirs.
class Bridge
{
public:
    Bridge(EnvConfig const& env, SettingsStore& store, MxlDomain* output, NmosIds ids);
    ~Bridge();

    void start();
    // Stops the media and releases its MXL readers and writers (§11.4 step 1). False when a thread that
    // writes into the own domain hangs: the domain must stay then.
    bool stopMedia();
    // Closes the sessions and disconnects from TalkToMe; takes long when TalkToMe does not answer.
    void stop();

    [[nodiscard]] bool announced() const { return announced_.load(); }
    // The return flows exist (part of /readyz).
    [[nodiscard]] bool flowsReady() const;
    // TalkToMe answered the last announce or config call.
    [[nodiscard]] bool reachable() const { return reachable_.load(); }
    // Announced and every assigned port has a session (shown in /readyz).
    [[nodiscard]] bool portsReady() const;
    [[nodiscard]] std::string statusJson() const;
    [[nodiscard]] std::string metricsText() const;
    // POST /api/v1/ports/{n}/talk: `key` is a port id ("user-12") or a channel number.
    // Returns 200, 404 (no such port) or 409 (a feed port).
    int talk(std::string const& key, RestTalk action);
    void onTsl(TslMessage const& message);
    // Settings changed (API, import, IS-05): push them to the engine and the tally.
    void settingsChanged();
    void setApiKey(std::string const& key);
    // TalkToMe's productions and the users of one production, for the tally pickers in the web UI.
    // {"available", "reason", "error", "productions": [{id, name}], "users": [{id, name}]}.
    [[nodiscard]] std::string directoryJson(int productionId);
    [[nodiscard]] bool hasApiKey() const;
    [[nodiscard]] EventsMode eventsMode() const { return mode_.load(); }

private:
    void run();
    bool doAnnounce();
    void applyConfig(TtmConfig const& config);
    void postStatus();
    void sendTally();
    void sseDropped(std::string const& reason);
    std::set<int> ownUserIds() const;
    std::vector<InventoryChannel> inventory() const;

    EnvConfig env_;
    SettingsStore& store_;
    MxlDomain* output_;
    NmosIds ids_;
    std::unique_ptr<TtmApi> api_;
    std::unique_ptr<PortPool> pool_;
    std::unique_ptr<MediaEngine> engine_;
    std::map<int, std::unique_ptr<VideoReturn>> videoReturns_; // by channel, fixed from the start (F13)
    BridgeContext ctx_;
    TalkToMeTally tally_;

    std::mutex settingsMu_; // over settingsChanged()
    mutable std::mutex mu_;
    std::condition_variable cv_;
    std::map<std::string, std::unique_ptr<Port>> ports_;
    std::string revision_;
    std::string appVersion_;
    std::string lastError_;
    std::atomic<bool> announced_{false};
    std::atomic<bool> reachable_{false};
    std::atomic<bool> reannounce_{true};
    std::atomic<bool> running_{false};
    std::atomic<EventsMode> mode_;
    std::string modeReason_;
    std::deque<std::int64_t> sseDrops_;
    std::thread thread_;
    BridgeCounters counters_;
    std::map<std::string, std::uint64_t> sessionRecreated_;
};
} // namespace ttb
