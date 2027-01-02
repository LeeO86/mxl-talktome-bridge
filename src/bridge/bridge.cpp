#include "bridge/bridge.hpp"

#include "mxl/domain.hpp"

#include "util/jsonutil.hpp"
#include "util/logging.hpp"
#include "util/net.hpp"
#include "version.hpp"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <iomanip>
#include <sstream>

#include <unistd.h>

namespace ttb
{
namespace
{
constexpr int kConfigPollMs = 2000;
constexpr int kStatusMs = 3000;
constexpr int kMaxBackoffMs = 30'000;
constexpr std::int64_t kDropWindowMs = 10 * 60 * 1000;
constexpr std::int64_t kDropBurstMs = 5000;

std::vector<int> versionParts(std::string const& text)
{
    std::vector<int> parts;
    std::size_t i = (!text.empty() && (text[0] == 'v' || text[0] == 'V')) ? 1 : 0;
    while (i < text.size() && parts.size() < 3)
    {
        std::size_t j = i;
        while (j < text.size() && std::isdigit(static_cast<unsigned char>(text[j])) != 0)
        {
            ++j;
        }
        if (j == i)
        {
            break;
        }
        parts.push_back(std::stoi(text.substr(i, j - i)));
        if (j >= text.size() || text[j] != '.')
        {
            break;
        }
        i = j + 1;
    }
    while (parts.size() < 3)
    {
        parts.push_back(0);
    }
    return parts;
}

std::string esc(std::string const& text)
{
    // Prometheus label values: backslash, quote and newline escaped.
    std::string out;
    for (char c : text)
    {
        if (c == '\\' || c == '"')
        {
            out.push_back('\\');
            out.push_back(c);
        }
        else if (c == '\n')
        {
            out += "\\n";
        }
        else
        {
            out.push_back(c);
        }
    }
    return out;
}

picojson::value targetsValue(std::vector<TalkTarget> const& targets)
{
    picojson::array list;
    for (auto const& t : targets)
    {
        picojson::object o;
        o["type"] = picojson::value(t.type);
        o["id"] = picojson::value(static_cast<double>(t.id));
        o["name"] = picojson::value(t.name);
        list.emplace_back(o);
    }
    return picojson::value(list);
}

// The "video_return" of a channel in /api/v1/status.
picojson::object videoReturnValue(VideoReturnStats const& s)
{
    auto const number = [](auto v) { return picojson::value(static_cast<double>(v)); };
    picojson::object o;
    o["state"] = picojson::value(s.state);
    o["reason"] = picojson::value(s.reason);
    o["port"] = picojson::value(s.port);
    o["feed_id"] = number(s.feedId);
    o["feed"] = picojson::value(s.feedName);
    picojson::array feeds;
    for (auto const& [id, name] : s.feeds)
    {
        picojson::object f;
        f["id"] = number(id);
        f["name"] = picojson::value(name);
        feeds.emplace_back(f);
    }
    o["feeds"] = picojson::value(feeds);
    o["codec"] = picojson::value(s.codec);
    o["source"] = picojson::value(s.source);
    o["rotation"] = number(s.rotation);
    o["local_port"] = number(s.localPort);
    o["fps"] = picojson::value(s.fps);
    o["delay_ms"] = picojson::value(s.delayMs);
    o["decode_ms"] = picojson::value(s.decodeMs);
    o["pictures"] = number(s.pictures);
    o["pictures_late"] = number(s.late);
    o["pictures_skipped"] = number(s.skipped);
    o["grains_picture"] = number(s.grainsPicture);
    o["grains_black"] = number(s.grainsBlack);
    o["grains_missed"] = number(s.grainsMissed);
    o["packets"] = number(s.rtp.packets);
    o["packets_lost"] = number(s.rtp.lost);
    o["packets_recovered"] = number(s.rtp.recovered);
    o["packets_retransmitted"] = number(s.retransmitted);
    o["packets_malformed"] = number(s.rtp.malformed);
    o["frames_dropped"] = number(s.rtp.dropped);
    o["overflows"] = number(s.rtp.overflows);
    o["keyframe_requests"] = number(s.keyFrameRequests);
    o["decoder_errors"] = number(s.decoderErrors);
    picojson::object sync;
    sync["active"] = picojson::value(s.sync.synced);
    sync["limited"] = picojson::value(s.sync.limited);
    sync["audio_delay_ms"] = picojson::value(s.sync.audioDelayMs);
    sync["video_delay_ms"] = picojson::value(s.sync.videoDelayMs);
    sync["error_ms"] = picojson::value(s.sync.errorMs);
    o["sync"] = picojson::value(sync);
    return o;
}
} // namespace

bool newerThanTested(std::string const& version)
{
    if (version.empty())
    {
        return false;
    }
    return versionParts(version) > versionParts(kTestedTalkToMe);
}

Bridge::Bridge(EnvConfig const& env, SettingsStore& store, MxlDomain* output, NmosIds ids)
    : env_(env), store_(store), output_(output), ids_(std::move(ids)), mode_(env.eventsMode == EventsMode::Poll ? EventsMode::Poll : env.eventsMode)
{
    HttpOptions options;
    options.verify = env.talktomeTlsVerify;
    std::string error;
    if (!buildCaBundle(env.talktomeCaFile, &options.caPem, &error))
    {
        log::error("talktome_ca_file", {{"error", error}});
    }
    auto key = env.talktomeApiKey.empty() ? store.storedApiKey() : env.talktomeApiKey;
    api_ = std::make_unique<TtmApi>(env.talktomeUrl, key, options);
    api_->setToken(store.token());
    pool_ = std::make_unique<PortPool>(env.rtpPortMin, env.rtpPortMax);
    engine_ = std::make_unique<MediaEngine>(env, output, store.get().excludeOwnPorts);

    for (int const n : env.videoReturnChannels)
    {
        videoReturns_[n] = std::make_unique<VideoReturn>(env, n, output);
    }

    ctx_.api = api_.get();
    ctx_.env = env;
    ctx_.pool = pool_.get();
    ctx_.engine = engine_.get();
    ctx_.bridgeId = [this] { return store_.get().bridgeId; };
    ctx_.eventsMode = [this] { return mode_.load(); };
    ctx_.authLost = [this] {
        reannounce_.store(true);
        cv_.notify_all();
    };
    ctx_.sseDropped = [this](std::string const& reason) { sseDropped(reason); };
    ctx_.ownUserIds = [this] { return ownUserIds(); };
    ctx_.channelOfVideoSource = [this](std::string const& id) {
        auto const settings = store_.get();
        for (auto const& c : settings.channels)
        {
            if (!id.empty() && videoSourceId(settings.bridgeId, c.number) == id)
            {
                return c.number;
            }
        }
        return 0;
    };
    ctx_.videoFlow = [this](int n) {
        for (auto const& c : store_.get().channels)
        {
            if (c.number == n)
            {
                return std::make_pair(c.videoDomainId, c.videoFlowId);
            }
        }
        return std::make_pair(std::string(), std::string());
    };
    ctx_.videoReturn = [this](int n) {
        auto const it = videoReturns_.find(n);
        return it == videoReturns_.end() ? nullptr : it->second.get();
    };
    ctx_.videoReturnFeed = [this](int n) {
        for (auto const& c : store_.get().channels)
        {
            if (c.number == n)
            {
                return c.videoReturnFeedId;
            }
        }
        return 0;
    };
    ctx_.pauseWithoutInput = [this](int n) {
        for (auto const& c : store_.get().channels)
        {
            if (c.number == n)
            {
                return c.noInput == NoInputMode::Pause;
            }
        }
        return false;
    };
    ctx_.sessionRecreated = [this](std::string const& reason) {
        std::lock_guard const lock(mu_);
        ++sessionRecreated_[reason];
    };
}

Bridge::~Bridge()
{
    stop();
}

void Bridge::start()
{
    settingsChanged();
    engine_->start();
    // A killed run with another VIDEO_RETURN_FORMAT or VIDEO_RETURN_CHANNELS can have left its flows.
    for (int n = 1; n <= env_.channels; ++n)
    {
        for (auto const& format : videoReturnFormats())
        {
            auto const flow = ids_.videoReturnFlow(n, format);
            bool const used = videoReturns_.count(n) != 0 && format.signature() == env_.videoReturnFormat.signature();
            if (!used && removeDeadFlow(output_->path(), flow))
            {
                log::info("return_flow_left_removed", {{"channel", std::to_string(n)}, {"flow", flow}});
            }
        }
    }
    for (auto const& [n, video] : videoReturns_)
    {
        video->start();
    }
    running_.store(true);
    thread_ = std::thread([this] { run(); });
}

bool Bridge::flowsReady() const
{
    return engine_->flowsReady() && std::all_of(videoReturns_.begin(), videoReturns_.end(), [](auto const& item) { return item.second->flowReady(); });
}

bool Bridge::stopMedia()
{
    for (auto const& [n, video] : videoReturns_)
    {
        video->requestStop();
    }
    engine_->stop();
    if (ctx_.stopping.exchange(true))
    {
        return true;
    }
    std::vector<std::shared_ptr<FeedVideo>> videos;
    {
        std::lock_guard const lock(mu_);
        for (auto const& [id, port] : ports_)
        {
            if (auto video = port->video())
            {
                videos.push_back(std::move(video));
            }
        }
    }
    for (auto const& video : videos)
    {
        video->requestStop();
    }
    // One time limit for all of them: the NMOS DELETE waits for this.
    auto const end = monoNowMs() + 1000;
    bool released = !videos.empty();
    for (auto const& video : videos)
    {
        released = video->stop(static_cast<int>(std::max<std::int64_t>(end - monoNowMs(), 0))) && released;
    }
    if (released)
    {
        log::info("feed_video_released");
    }
    bool ended = true;
    for (auto const& [n, video] : videoReturns_)
    {
        ended = video->stop(static_cast<int>(std::max<std::int64_t>(end - monoNowMs(), 0))) && ended;
    }
    return ended;
}

void Bridge::stop()
{
    stopMedia();
    if (!running_.exchange(false))
    {
        return;
    }
    cv_.notify_all();
    if (thread_.joinable())
    {
        thread_.join();
    }
    std::map<std::string, std::unique_ptr<Port>> ports;
    {
        std::lock_guard const lock(mu_);
        ports.swap(ports_);
    }
    for (auto& [id, port] : ports)
    {
        port->stop(true);
    }
    ports.clear();
    if (announced_.load())
    {
        api_->disconnect(store_.get().bridgeId);
        announced_.store(false);
    }
}

std::set<int> Bridge::ownUserIds() const
{
    std::lock_guard const lock(mu_);
    std::set<int> out;
    for (auto const& [id, port] : ports_)
    {
        auto const c = port->config();
        if (c.kind == "user")
        {
            out.insert(c.userId);
        }
    }
    return out;
}

std::vector<InventoryChannel> Bridge::inventory() const
{
    std::vector<InventoryChannel> out;
    auto const settings = store_.get();
    for (auto const& c : settings.channels)
    {
        out.push_back({c.number, c.label, videoSourceId(settings.bridgeId, c.number)});
    }
    return out;
}

void Bridge::settingsChanged()
{
    // The web API and IS-05 call this from their own threads: the newest state must win.
    std::lock_guard const lock(settingsMu_);
    auto const settings = store_.get();
    std::vector<MediaEngine::ChannelFlows> flows;
    for (auto const& c : settings.channels)
    {
        MediaEngine::ChannelFlows f;
        f.number = c.number;
        f.label = channelName(c);
        f.returnFlowId = ids_.returnFlow(c.number);
        f.returnOn = c.returnEnabled;
        f.audioChannels = c.audioChannels;
        f.audioDomainId = c.audioDomainId;
        f.audioFlowId = c.audioFlowId;
        flows.push_back(f);
        if (auto const it = videoReturns_.find(c.number); it != videoReturns_.end())
        {
            it->second->setFlow(channelName(c), ids_.videoReturnFlow(c.number, env_.videoReturnFormat), c.videoReturnEnabled);
        }
    }
    engine_->setChannels(flows);
    engine_->setExcludeOwnPorts(settings.excludeOwnPorts);
    tally_.setMappings(settings.tally, settings.tallyProductionId);
    cv_.notify_all();
}

void Bridge::setApiKey(std::string const& key)
{
    api_->setApiKey(key);
    reannounce_.store(true);
    cv_.notify_all();
}

bool Bridge::hasApiKey() const
{
    return api_->hasApiKey();
}

void Bridge::onTsl(TslMessage const& message)
{
    tally_.apply(message);
    cv_.notify_all();
}

void Bridge::sseDropped(std::string const& reason)
{
    counters_.sseDisconnects.fetch_add(1);
    if (env_.eventsMode != EventsMode::Auto || mode_.load() == EventsMode::Poll || !running_.load())
    {
        return;
    }
    auto const now = monoNowMs();
    bool fallback = false;
    std::string why;
    {
        std::lock_guard const lock(mu_);
        // One TalkToMe restart ends every port's stream at once: drops within 5 s count as one.
        if (!sseDrops_.empty() && now - sseDrops_.back() < kDropBurstMs && reason != "first_byte_timeout")
        {
            return;
        }
        sseDrops_.push_back(now);
        while (!sseDrops_.empty() && now - sseDrops_.front() > kDropWindowMs)
        {
            sseDrops_.pop_front();
        }
        if (reason == "first_byte_timeout")
        {
            fallback = true;
            why = "first_byte_timeout";
        }
        else if (sseDrops_.size() > 2)
        {
            fallback = true;
            why = "stream_drops";
        }
        if (fallback)
        {
            modeReason_ = why;
        }
    }
    if (fallback)
    {
        // Every drop closes the sessions (§3): poll until restart (F10).
        mode_.store(EventsMode::Poll);
        log::warn("events_mode_fallback", {{"from", "sse"}, {"to", "poll"}, {"reason", why}});
    }
}

bool Bridge::doAnnounce()
{
    auto const settings = store_.get();
    if (env_.talktomeUrl.empty())
    {
        std::lock_guard const lock(mu_);
        lastError_ = "TALKTOME_URL is not set";
        return false;
    }
    if (api_->token().empty() && !api_->hasApiKey())
    {
        std::lock_guard const lock(mu_);
        lastError_ = "no TalkToMe API key (TALKTOME_API_KEY, TALKTOME_API_KEY_FILE or the settings page)";
        return false;
    }
    auto const r = api_->announce(settings.bridgeId, env_.bridgeName, kVersion, inventory());
    reachable_.store(r.status > 0);
    counters_.announces.fetch_add(1);
    if (!r.ok())
    {
        counters_.announceFailures.fetch_add(1);
        std::lock_guard const lock(mu_);
        lastError_ = "announce: " + r.error + (r.status > 0 ? " (HTTP " + std::to_string(r.status) + ")" : "");
        log::warn("talktome_announce_failed", {{"status", std::to_string(r.status)}, {"error", r.error}});
        return false;
    }
    store_.setToken(r.value->token);
    auto version = r.value->appVersion;
    if (version.empty())
    {
        auto const health = api_->health();
        if (health.ok())
        {
            version = *health.value;
        }
    }
    {
        std::lock_guard const lock(mu_);
        appVersion_ = version;
        lastError_.clear();
    }
    announced_.store(true);
    log::info("talktome_announced", {{"bridge_id", settings.bridgeId}, {"talktome_version", version}, {"ports", std::to_string(r.value->config.ports.size())},
                                        {"events", toName(mode_.load())}, {"untested", newerThanTested(version) ? "true" : "false"}});
    // After every announce: the sessions start again, and both tally buses are sent again.
    {
        std::lock_guard const lock(mu_);
        for (auto& [id, port] : ports_)
        {
            port->resetSession("reannounce");
        }
    }
    tally_.resendAll();
    applyConfig(r.value->config);
    return true;
}

// Creates, updates and removes ports so they match TalkToMe's assignments (F2).
void Bridge::applyConfig(TtmConfig const& config)
{
    std::vector<std::unique_ptr<Port>> removed;
    std::vector<Port*> started;
    {
        std::lock_guard const lock(mu_);
        revision_ = config.revision;
        std::set<std::string> wanted;
        for (auto const& p : config.ports)
        {
            wanted.insert(p.id);
            auto const it = ports_.find(p.id);
            if (it != ports_.end() && it->second->config().sessionKey() != p.sessionKey())
            {
                removed.push_back(std::move(it->second));
                ports_.erase(it);
            }
            auto const again = ports_.find(p.id);
            if (again == ports_.end())
            {
                auto port = std::make_unique<Port>(ctx_, p);
                started.push_back(port.get());
                ports_[p.id] = std::move(port);
                log::info("port_assigned", {{"port", p.id}, {"kind", p.kind}, {"input", p.inputDevice}, {"output", p.outputDevice}, {"trigger", p.triggerMode}});
            }
            else
            {
                again->second->update(p);
            }
        }
        for (auto it = ports_.begin(); it != ports_.end();)
        {
            if (wanted.count(it->first) == 0)
            {
                log::info("port_removed", {{"port", it->first}});
                removed.push_back(std::move(it->second));
                it = ports_.erase(it);
            }
            else
            {
                ++it;
            }
        }
    }
    for (auto& port : removed)
    {
        port->stop(true);
    }
    for (auto* port : started)
    {
        port->start();
    }
}

void Bridge::postStatus()
{
    picojson::object ports;
    {
        std::lock_guard const lock(mu_);
        for (auto const& [id, port] : ports_)
        {
            auto const c = port->config();
            auto const key = c.kind + ":" + std::to_string(c.kind == "user" ? c.userId : c.feedId);
            ports[key] = port->report();
        }
    }
    auto const r = api_->status(store_.get().bridgeId, ports);
    if (!r.ok() && (r.status == 404 || r.status == 410 || r.status == 401 || r.status == 403))
    {
        reannounce_.store(true);
    }
}

void Bridge::sendTally()
{
    auto const now = monoNowMs();
    for (auto const& send : tally_.pending(now))
    {
        auto const r = api_->cutCamera(send.user, send.bus, send.productionId);
        std::string reason;
        if (!r.ok())
        {
            reason = tallyRefusalReason(r.status, r.error);
            log::warn("tally_refused", {{"bus", send.bus}, {"user", send.user}, {"reason", reason}, {"status", std::to_string(r.status)}});
        }
        else
        {
            log::info("tally_set", {{"bus", send.bus}, {"user", send.user.empty() ? "(none)" : send.user}, {"production", std::to_string(send.productionId)}});
        }
        tally_.sent(send, reason, now);
    }
}

void Bridge::run()
{
    int backoff = 1000;
    std::int64_t nextAnnounce = 0;
    std::int64_t lastConfig = 0;
    std::int64_t lastStatus = 0;
    EventsMode lastMode = mode_.load();
    while (running_.load())
    {
        auto const now = monoNowMs();
        if (reannounce_.load() && now >= nextAnnounce)
        {
            reannounce_.store(false);
            if (doAnnounce())
            {
                backoff = 1000;
                lastConfig = lastStatus = now;
            }
            else
            {
                // Re-announce with backoff 1–30 s (F10).
                announced_.store(false);
                reannounce_.store(true);
                nextAnnounce = now + backoff;
                backoff = std::min(backoff * 2, kMaxBackoffMs);
            }
        }
        if (announced_.load())
        {
            if (now - lastConfig >= kConfigPollMs)
            {
                lastConfig = now;
                auto const r = api_->config(store_.get().bridgeId);
                reachable_.store(r.status > 0);
                if (r.ok())
                {
                    applyConfig(*r.value);
                }
                else if (r.status == 404 || r.status == 410 || r.status == 401 || r.status == 403)
                {
                    log::warn("talktome_config_refused", {{"status", std::to_string(r.status)}});
                    reannounce_.store(true);
                }
            }
            if (now - lastStatus >= kStatusMs)
            {
                lastStatus = now;
                postStatus();
            }
            sendTally();
        }
        auto const mode = mode_.load();
        if (mode != lastMode)
        {
            // The event mode changed: every session starts again in the new mode.
            lastMode = mode;
            std::lock_guard const lock(mu_);
            for (auto& [id, port] : ports_)
            {
                port->resetSession("events_mode");
            }
        }
        std::unique_lock lock(mu_);
        cv_.wait_for(lock, std::chrono::milliseconds(100), [this] { return !running_.load(); });
    }
}

bool Bridge::portsReady() const
{
    if (!announced_.load())
    {
        return false;
    }
    std::lock_guard const lock(mu_);
    return std::all_of(ports_.begin(), ports_.end(), [](auto const& item) { return item.second->hasSession(); });
}

int Bridge::talk(std::string const& key, RestTalk action)
{
    std::lock_guard const lock(mu_);
    Port* found = nullptr;
    auto const it = ports_.find(key);
    if (it != ports_.end())
    {
        found = it->second.get();
    }
    else if (!key.empty() && key.size() <= 3 && key.find_first_not_of("0123456789") == std::string::npos)
    {
        int const n = std::stoi(key);
        for (auto const& [id, port] : ports_)
        {
            auto const c = port->config();
            if (c.kind == "user" && channelOfDevice(c.inputDevice, "in") == n)
            {
                found = port.get();
                break;
            }
        }
    }
    if (found == nullptr)
    {
        return 404;
    }
    return found->restTalk(action) ? 200 : 409;
}

std::string Bridge::statusJson() const
{
    auto const settings = store_.get();
    picojson::object root;
    root["version"] = picojson::value(std::string(kVersion));
    root["bridge_id"] = picojson::value(settings.bridgeId);
    root["bridge_name"] = picojson::value(env_.bridgeName);
    root["talktome_url"] = picojson::value(env_.talktomeUrl);
    root["announced"] = picojson::value(announced_.load());
    root["talktome_reachable"] = picojson::value(reachable_.load());
    root["api_key_set"] = picojson::value(api_->hasApiKey());
    root["token_set"] = picojson::value(!api_->token().empty());
    root["events_mode"] = picojson::value(std::string(toName(mode_.load())));
    root["events_mode_setting"] = picojson::value(std::string(toName(env_.eventsMode)));
    root["rtp_ports_in_use"] = picojson::value(static_cast<double>(pool_->inUse()));
    root["rtp_ports_pool"] = picojson::value(static_cast<double>(pool_->size()));
    {
        std::lock_guard const lock(mu_);
        root["talktome_version"] = picojson::value(appVersion_);
        root["talktome_untested"] = picojson::value(newerThanTested(appVersion_));
        root["tested_against"] = picojson::value(std::string("1.6.8–") + kTestedTalkToMe);
        root["config_revision"] = picojson::value(revision_);
        root["error"] = picojson::value(lastError_);
        root["events_mode_reason"] = picojson::value(modeReason_);
    }
    picojson::array ports;
    std::vector<PortStatus> statuses;
    {
        std::lock_guard const lock(mu_);
        for (auto const& [id, port] : ports_)
        {
            statuses.push_back(port->status());
        }
    }
    for (auto const& s : statuses)
    {
        picojson::object o;
        o["id"] = picojson::value(s.id);
        o["kind"] = picojson::value(s.kind);
        o["label"] = picojson::value(s.label);
        o["user_id"] = picojson::value(static_cast<double>(s.userId));
        o["feed_id"] = picojson::value(static_cast<double>(s.feedId));
        o["input_channel"] = picojson::value(static_cast<double>(s.inChannel));
        o["output_channel"] = picojson::value(static_cast<double>(s.outChannel));
        o["state"] = picojson::value(s.state);
        o["error"] = picojson::value(s.error);
        o["talking"] = picojson::value(s.talking);
        o["locked"] = picojson::value(s.locked);
        o["talk_sources"] = picojson::value(s.talkSources);
        o["trigger_mode"] = picojson::value(s.triggerMode);
        o["targets"] = targetsValue(s.targets);
        o["addressed_by"] = json::stringList(s.addressedBy);
        o["input_db"] = picojson::value(s.inputDb);
        o["output_db"] = picojson::value(s.outputDb);
        o["input_missing"] = picojson::value(s.inputMissing);
        o["rtp_sent"] = picojson::value(static_cast<double>(s.rtpSent));
        o["rtp_received"] = picojson::value(static_cast<double>(s.rtpReceived));
        o["encoder_errors"] = picojson::value(static_cast<double>(s.encoderErrors));
        o["sessions_created"] = picojson::value(static_cast<double>(s.sessionsCreated));
        picojson::array consumers;
        for (auto const& c : s.consumers)
        {
            picojson::object co;
            co["speaker"] = picojson::value(c.speakerName);
            co["speaker_user_id"] = picojson::value(static_cast<double>(c.speakerUserId));
            co["via"] = picojson::value(c.via);
            co["own_port"] = picojson::value(c.own);
            co["active"] = picojson::value(c.jitter.active);
            co["local_port"] = picojson::value(static_cast<double>(c.localPort));
            co["gain"] = picojson::value(static_cast<double>(c.gain));
            co["jitter_ms"] = picojson::value(c.jitter.depthMs);
            co["target_ms"] = picojson::value(c.jitter.targetMs);
            co["packets"] = picojson::value(static_cast<double>(c.jitter.packets));
            co["late"] = picojson::value(static_cast<double>(c.jitter.late));
            co["lost"] = picojson::value(static_cast<double>(c.jitter.lost));
            co["concealed"] = picojson::value(static_cast<double>(c.jitter.concealed));
            co["sync_delay_ms"] = picojson::value(c.jitter.syncDelayMs);
            consumers.emplace_back(co);
        }
        o["consumers"] = picojson::value(consumers);
        if (s.kind == "feed")
        {
            picojson::object video;
            video["channel"] = picojson::value(static_cast<double>(s.videoChannel));
            video["active"] = picojson::value(s.videoActive);
            video["state"] = picojson::value(s.video.state);
            video["encoder"] = picojson::value(s.video.encoder);
            video["source"] = picojson::value(s.video.source);
            video["error"] = picojson::value(s.video.error);
            video["frames"] = picojson::value(static_cast<double>(s.video.frames));
            video["slate_frames"] = picojson::value(static_cast<double>(s.video.slateFrames));
            video["missed_grains"] = picojson::value(static_cast<double>(s.video.missedGrains));
            video["fps"] = picojson::value(s.video.fps);
            video["keyframe_requests"] = picojson::value(static_cast<double>(s.video.keyframeRequests));
            o["video"] = picojson::value(video);
        }
        ports.emplace_back(o);
    }
    root["ports"] = picojson::value(ports);
    picojson::array channels;
    for (auto const& c : settings.channels)
    {
        picojson::object o;
        o["number"] = picojson::value(static_cast<double>(c.number));
        o["label"] = picojson::value(c.label);
        o["audio_channels"] = json::intList(c.audioChannels);
        o["no_input"] = picojson::value(std::string(toName(c.noInput)));
        o["audio_flow_id"] = picojson::value(c.audioFlowId);
        o["video_flow_id"] = picojson::value(c.videoFlowId);
        o["return_flow_id"] = picojson::value(ids_.returnFlow(c.number));
        o["return_enabled"] = picojson::value(c.returnEnabled);
        o["video_source_id"] = picojson::value(videoSourceId(settings.bridgeId, c.number));
        if (auto const* st = engine_->channelStats(c.number))
        {
            o["input_open"] = picojson::value(st->inputOpen.load());
            o["late_in"] = picojson::value(static_cast<double>(st->lateIn.load()));
            o["late_out"] = picojson::value(static_cast<double>(st->lateOut.load()));
            o["return_blocks"] = picojson::value(static_cast<double>(st->blocksOut.load()));
            o["return_db"] = picojson::value(st->returnDb.load());
        }
        if (auto const it = videoReturns_.find(c.number); it != videoReturns_.end())
        {
            auto video = videoReturnValue(it->second->stats());
            video["flow_id"] = picojson::value(ids_.videoReturnFlow(c.number, env_.videoReturnFormat));
            video["format"] = picojson::value(env_.videoReturnFormat.label());
            video["enabled"] = picojson::value(c.videoReturnEnabled);
            video["wanted_feed_id"] = picojson::value(static_cast<double>(c.videoReturnFeedId));
            o["video_return"] = picojson::value(video);
        }
        channels.emplace_back(o);
    }
    root["channels"] = picojson::value(channels);
    auto const t = tally_.snapshot();
    picojson::object tally;
    tally["production_id"] = picojson::value(static_cast<double>(t.productionId));
    tally["pgm_user"] = picojson::value(t.wanted.pgm);
    tally["prv_user"] = picojson::value(t.wanted.prv);
    tally["pgm_confirmed"] = picojson::value(t.confirmed.pgm);
    tally["prv_confirmed"] = picojson::value(t.confirmed.prv);
    tally["messages"] = picojson::value(static_cast<double>(t.messages));
    picojson::array maps;
    for (auto const& m : t.mappings)
    {
        picojson::object o;
        o["index"] = picojson::value(static_cast<double>(m.index));
        o["user"] = picojson::value(m.user);
        auto const it = t.state.find(m.index);
        o["pgm"] = picojson::value(it != t.state.end() && it->second.pgm);
        o["prv"] = picojson::value(it != t.state.end() && it->second.prv);
        maps.emplace_back(o);
    }
    tally["mappings"] = picojson::value(maps);
    picojson::object refused;
    for (auto const& [reason, n] : t.refused)
    {
        refused[reason] = picojson::value(static_cast<double>(n));
    }
    tally["refused"] = picojson::value(refused);
    root["tally"] = picojson::value(tally);
    root["media_ticks_late"] = picojson::value(static_cast<double>(engine_->lateTicks()));
    return picojson::value(root).serialize();
}

std::string Bridge::metricsText() const
{
    std::ostringstream m;
    auto const p = std::string("mxl_talktome_bridge_");
    std::string version;
    std::map<std::string, std::uint64_t> recreated;
    std::vector<PortStatus> statuses;
    {
        std::lock_guard const lock(mu_);
        version = appVersion_;
        recreated = sessionRecreated_;
        for (auto const& [id, port] : ports_)
        {
            statuses.push_back(port->status());
        }
    }
    {
        // Process: resident memory and CPU time (from /proc/self), threads.
        std::ifstream statm("/proc/self/statm");
        long pages = 0;
        long resident = 0;
        statm >> pages >> resident;
        std::ifstream statFile("/proc/self/stat");
        std::string stat((std::istreambuf_iterator<char>(statFile)), std::istreambuf_iterator<char>());
        double cpu = 0;
        long threads = 0;
        auto const close = stat.rfind(')');
        if (close != std::string::npos)
        {
            std::istringstream fields(stat.substr(close + 2));
            std::vector<std::string> f;
            for (std::string x; fields >> x;)
            {
                f.push_back(x);
            }
            // Fields after "comm": state(0) … utime(11) stime(12) … num_threads(17).
            if (f.size() > 17)
            {
                cpu = (std::stod(f[11]) + std::stod(f[12])) / static_cast<double>(::sysconf(_SC_CLK_TCK));
                threads = std::stol(f[17]);
            }
        }
        m << "# HELP " << p << "process_resident_memory_bytes Resident memory.\n# TYPE " << p << "process_resident_memory_bytes gauge\n";
        m << p << "process_resident_memory_bytes " << resident * ::sysconf(_SC_PAGESIZE) << "\n";
        m << "# HELP " << p << "process_cpu_seconds_total CPU time (user + system).\n# TYPE " << p << "process_cpu_seconds_total counter\n";
        m << p << "process_cpu_seconds_total " << std::fixed << std::setprecision(2) << cpu << std::defaultfloat << std::setprecision(6) << "\n";
        m << "# TYPE " << p << "process_threads gauge\n" << p << "process_threads " << threads << "\n";
    }
    m << "# HELP " << p << "announced 1 while the bridge is announced to TalkToMe.\n# TYPE " << p << "announced gauge\n";
    m << p << "announced " << (announced_.load() ? 1 : 0) << "\n";
    m << "# HELP " << p << "talktome_reachable 1 while TalkToMe answers the bridge's calls.\n# TYPE " << p << "talktome_reachable gauge\n";
    m << p << "talktome_reachable " << (reachable_.load() ? 1 : 0) << "\n";
    m << "# TYPE " << p << "talktome_info gauge\n" << p << "talktome_info{version=\"" << esc(version) << "\",tested=\"" << kTestedTalkToMe << "\"} 1\n";
    m << "# HELP " << p << "talktome_untested 1 when TalkToMe is newer than the tested version.\n# TYPE " << p << "talktome_untested gauge\n";
    m << p << "talktome_untested " << (newerThanTested(version) ? 1 : 0) << "\n";
    m << "# TYPE " << p << "events_mode gauge\n";
    for (auto const mode : {EventsMode::Sse, EventsMode::Poll})
    {
        bool const on = mode_.load() == mode || (mode == EventsMode::Sse && mode_.load() == EventsMode::Auto);
        m << p << "events_mode{mode=\"" << toName(mode) << "\"} " << (on ? 1 : 0) << "\n";
    }
    m << "# TYPE " << p << "sse_disconnects_total counter\n" << p << "sse_disconnects_total " << counters_.sseDisconnects.load() << "\n";
    m << "# TYPE " << p << "announces_total counter\n" << p << "announces_total " << counters_.announces.load() << "\n";
    m << "# TYPE " << p << "announce_failures_total counter\n" << p << "announce_failures_total " << counters_.announceFailures.load() << "\n";
    m << "# TYPE " << p << "session_recreated_total counter\n";
    for (auto const& [reason, n] : recreated)
    {
        m << p << "session_recreated_total{reason=\"" << esc(reason) << "\"} " << n << "\n";
    }
    m << "# TYPE " << p << "rtp_ports_in_use gauge\n" << p << "rtp_ports_in_use " << pool_->inUse() << "\n";
    m << "# TYPE " << p << "media_ticks_late_total counter\n" << p << "media_ticks_late_total " << engine_->lateTicks() << "\n";

    m << "# HELP " << p << "port_session_state 1 when the port has a TalkToMe session with its media set up.\n# TYPE " << p << "port_session_state gauge\n";
    for (auto const& s : statuses)
    {
        m << p << "port_session_state{port=\"" << esc(s.id) << "\",state=\"" << esc(s.state) << "\"} " << (s.state == "ready" ? 1 : 0) << "\n";
    }
    m << "# TYPE " << p << "port_talk_state gauge\n";
    for (auto const& s : statuses)
    {
        m << p << "port_talk_state{port=\"" << esc(s.id) << "\"} " << (s.talking ? 1 : 0) << "\n";
    }
    m << "# TYPE " << p << "port_consumers gauge\n";
    for (auto const& s : statuses)
    {
        m << p << "port_consumers{port=\"" << esc(s.id) << "\"} " << s.consumers.size() << "\n";
    }
    m << "# HELP " << p << "port_jitter_buffer_seconds Deepest jitter buffer of the port's active sources.\n# TYPE " << p << "port_jitter_buffer_seconds gauge\n";
    for (auto const& s : statuses)
    {
        double deepest = 0;
        for (auto const& c : s.consumers)
        {
            deepest = std::max(deepest, c.jitter.active ? c.jitter.depthMs / 1000.0 : 0.0);
        }
        m << p << "port_jitter_buffer_seconds{port=\"" << esc(s.id) << "\"} " << deepest << "\n";
    }
    // Per-source counters summed over the port's current consumers: they restart when a consumer
    // is created again, like any counter after a target restart.
    auto sum = [&](std::string const& name, std::string const& help, auto field) {
        m << "# HELP " << p << name << " " << help << "\n# TYPE " << p << name << " counter\n";
        for (auto const& s : statuses)
        {
            std::uint64_t total = 0;
            for (auto const& c : s.consumers)
            {
                total += field(c.jitter);
            }
            m << p << name << "{port=\"" << esc(s.id) << "\"} " << total << "\n";
        }
    };
    sum("port_packets_lost_total", "RTP packets that never arrived (current consumers).", [](JitterStats const& j) { return j.lost; });
    sum("port_packets_late_total", "RTP packets that arrived after their time (current consumers).", [](JitterStats const& j) { return j.late; });
    sum("port_concealed_frames_total", "Opus frames of packet-loss concealment (current consumers).", [](JitterStats const& j) { return j.concealed; });
    m << "# TYPE " << p << "port_rtp_packets_total counter\n";
    for (auto const& s : statuses)
    {
        m << p << "port_rtp_packets_total{port=\"" << esc(s.id) << "\",direction=\"sent\"} " << s.rtpSent << "\n";
        m << p << "port_rtp_packets_total{port=\"" << esc(s.id) << "\",direction=\"received\"} " << s.rtpReceived << "\n";
    }
    m << "# TYPE " << p << "port_encoder_errors_total counter\n";
    for (auto const& s : statuses)
    {
        m << p << "port_encoder_errors_total{port=\"" << esc(s.id) << "\"} " << s.encoderErrors << "\n";
    }
    m << "# TYPE " << p << "feed_video_frames_total counter\n";
    for (auto const& s : statuses)
    {
        if (s.kind == "feed")
        {
            m << p << "feed_video_frames_total{port=\"" << esc(s.id) << "\",kind=\"picture\"} " << s.video.frames << "\n";
            m << p << "feed_video_frames_total{port=\"" << esc(s.id) << "\",kind=\"slate\"} " << s.video.slateFrames << "\n";
        }
    }
    m << "# HELP " << p << "feed_video_missed_grains_total Grains of the feed's MXL video that were not there in time or marked invalid.\n# TYPE " << p
      << "feed_video_missed_grains_total counter\n";
    for (auto const& s : statuses)
    {
        if (s.kind == "feed")
        {
            m << p << "feed_video_missed_grains_total{port=\"" << esc(s.id) << "\"} " << s.video.missedGrains << "\n";
        }
    }
    m << "# HELP " << p << "mxl_late_total MXL blocks not read (in: talk input) or not written (out: return) in time.\n# TYPE " << p << "mxl_late_total counter\n";
    for (auto const& c : store_.get().channels)
    {
        if (auto const* st = engine_->channelStats(c.number))
        {
            m << p << "mxl_late_total{channel=\"" << c.number << "\",direction=\"in\"} " << st->lateIn.load() << "\n";
            m << p << "mxl_late_total{channel=\"" << c.number << "\",direction=\"out\"} " << st->lateOut.load() << "\n";
        }
    }
    m << "# HELP " << p << "sender_enabled 0 when IS-05 switched the NMOS sender off (its flow is not written), else 1.\n# TYPE " << p << "sender_enabled gauge\n";
    for (auto const& c : store_.get().channels)
    {
        m << p << "sender_enabled{channel=\"" << c.number << "\",sender=\"return\"} " << (c.returnEnabled ? 1 : 0) << "\n";
        if (videoReturns_.count(c.number) != 0)
        {
            m << p << "sender_enabled{channel=\"" << c.number << "\",sender=\"video_return\"} " << (c.videoReturnEnabled ? 1 : 0) << "\n";
        }
    }
    if (!videoReturns_.empty())
    {
        std::map<int, VideoReturnStats> videos;
        for (auto const& [n, video] : videoReturns_)
        {
            videos[n] = video->stats();
        }
        auto const family = [&](std::string const& name, std::string const& type, std::string const& help, auto const& lines) {
            m << "# HELP " << p << "video_return_" << name << " " << help << "\n# TYPE " << p << "video_return_" << name << " " << type << "\n";
            for (auto const& [n, s] : videos)
            {
                for (auto const& [label, value] : lines(s))
                {
                    m << p << "video_return_" << name << "{channel=\"" << n << "\"" << label << "} " << value << "\n";
                }
            }
        };
        using Lines = std::vector<std::pair<std::string, double>>;
        family("up", "gauge", "1 while pictures of a feed are written.", [](VideoReturnStats const& s) { return Lines{{"", s.state == "running" ? 1.0 : 0.0}}; });
        family("grains_total", "counter", "Grains of the feed video return: with a picture, black, or not written in time.", [](VideoReturnStats const& s) {
            return Lines{{",kind=\"picture\"", static_cast<double>(s.grainsPicture)}, {",kind=\"black\"", static_cast<double>(s.grainsBlack)},
                {",kind=\"missed\"", static_cast<double>(s.grainsMissed)}};
        });
        family("pictures_total", "counter", "Pictures from TalkToMe: converted, late for their grain, skipped (too slow), dropped (incomplete).",
            [](VideoReturnStats const& s) {
                return Lines{{",kind=\"converted\"", static_cast<double>(s.pictures)}, {",kind=\"late\"", static_cast<double>(s.late)},
                    {",kind=\"skipped\"", static_cast<double>(s.skipped)}, {",kind=\"dropped\"", static_cast<double>(s.rtp.dropped)}};
            });
        family("packets_total", "counter", "RTP packets of the feed video: received, lost, malformed, and sent again on request.", [](VideoReturnStats const& s) {
            return Lines{{",kind=\"received\"", static_cast<double>(s.rtp.packets)}, {",kind=\"lost\"", static_cast<double>(s.rtp.lost)},
                {",kind=\"malformed\"", static_cast<double>(s.rtp.malformed)}, {",kind=\"retransmitted\"", static_cast<double>(s.retransmitted)}};
        });
        family("keyframe_requests_total", "counter", "Key frames asked for (RTCP PLI).", [](VideoReturnStats const& s) { return Lines{{"", static_cast<double>(s.keyFrameRequests)}}; });
        family("decoder_errors_total", "counter", "Frames that the decoder refused.", [](VideoReturnStats const& s) { return Lines{{"", static_cast<double>(s.decoderErrors)}}; });
        family("overflows_total", "counter", "Times that all waiting frames were dropped because the decoder is too slow.",
            [](VideoReturnStats const& s) { return Lines{{"", static_cast<double>(s.rtp.overflows)}}; });
        family("delay_seconds", "gauge", "From the last packet of a picture to its MXL time (mean).", [](VideoReturnStats const& s) { return Lines{{"", s.delayMs / 1000}}; });
        family("audio_delay_seconds", "gauge", "How much later the feed's audio plays so that it fits the video.", [](VideoReturnStats const& s) { return Lines{{"", s.sync.audioDelayMs / 1000}}; });
        family("sync_error_seconds", "gauge", "Audio minus video of the feed on the MXL time line; above 0 the sound is late.", [](VideoReturnStats const& s) { return Lines{{"", s.sync.errorMs / 1000}}; });
    }
    auto const t = tally_.snapshot();
    m << "# TYPE " << p << "tally_refused_total counter\n";
    for (auto const& [reason, n] : t.refused)
    {
        m << p << "tally_refused_total{reason=\"" << esc(reason) << "\"} " << n << "\n";
    }
    m << "# HELP " << p << "tally_on_air 1 for the mapping whose user TalkToMe shows on that bus.\n# TYPE " << p << "tally_on_air gauge\n";
    for (auto const& map : t.mappings)
    {
        m << p << "tally_on_air{index=\"" << map.index << "\",user=\"" << esc(map.user) << "\",bus=\"pgm\"} " << (t.wanted.pgm == map.user ? 1 : 0) << "\n";
        m << p << "tally_on_air{index=\"" << map.index << "\",user=\"" << esc(map.user) << "\",bus=\"prv\"} " << (t.wanted.prv == map.user ? 1 : 0) << "\n";
    }
    return m.str();
}

std::string Bridge::directoryJson(int productionId)
{
    picojson::object o;
    auto list = [](std::vector<NamedId> const& items) {
        picojson::array a;
        for (auto const& n : items)
        {
            picojson::object e;
            e["id"] = picojson::value(static_cast<double>(n.id));
            e["name"] = picojson::value(n.name);
            a.emplace_back(e);
        }
        return picojson::value(a);
    };
    auto unavailable = [&](std::string const& reason, std::string const& error) {
        o["available"] = picojson::value(false);
        o["reason"] = picojson::value(reason);
        o["error"] = picojson::value(error);
        return picojson::value(o).serialize();
    };
    if (env_.talktomeUrl.empty())
    {
        return unavailable("no_talktome_url", "TALKTOME_URL is not set");
    }
    if (!api_->hasApiKey())
    {
        return unavailable("no_api_key", "the lists need TalkToMe's companion API key");
    }
    auto const productions = api_->productions();
    if (!productions.ok())
    {
        return unavailable("talktome", "productions: " + productions.error);
    }
    auto const users = api_->users(productionId);
    if (!users.ok())
    {
        return unavailable("talktome", "users: " + users.error);
    }
    o["available"] = picojson::value(true);
    o["productions"] = list(*productions.value);
    o["users"] = list(*users.value);
    return picojson::value(o).serialize();
}
} // namespace ttb
