#include "bridge/port.hpp"

#include "util/jsonutil.hpp"
#include "util/logging.hpp"
#include "util/net.hpp"

#include <algorithm>
#include <chrono>
#include <random>
#include <utility>

namespace ttb
{
namespace
{
constexpr int kHeartbeatMs = 10'000;
constexpr int kReconcileMs = 30'000;
constexpr int kVoxReleaseMs = 300;
constexpr int kMaxBackoffMs = 30'000;
constexpr int kFirstByteTimeoutMs = 5'000;
constexpr int kVideoRetryMs = 3'000;

std::uint32_t randomSsrc()
{
    static std::mt19937 rng{std::random_device{}()};
    return rng();
}

std::string join(std::vector<std::string> const& parts)
{
    std::string out;
    for (auto const& p : parts)
    {
        out += (out.empty() ? "" : ",") + p;
    }
    return out;
}
} // namespace

Port::Port(BridgeContext& context, TtmPort config) : ctx_(context), config_(std::move(config))
{
    media_ = ctx_.engine->addPort(config_.id);
    applyControl();
}

Port::~Port()
{
    stop(false);
    ctx_.engine->removePort(config_.id, media_);
}

void Port::start()
{
    running_.store(true);
    thread_ = std::thread([this] { run(); });
}

void Port::stop(bool closeSession)
{
    if (running_.exchange(false))
    {
        cv_.notify_all();
        if (thread_.joinable())
        {
            thread_.join();
        }
    }
    teardown(closeSession, "bridge-stop");
}

std::shared_ptr<FeedVideo> Port::video() const
{
    std::lock_guard const lock(mu_);
    return video_;
}

void Port::update(TtmPort const& config)
{
    {
        std::lock_guard const lock(mu_);
        if (config.videoSource != config_.videoSource || config.videoAllowed != config_.videoAllowed)
        {
            videoDirty_ = true;
        }
        config_ = config;
    }
    applyControl();
    cv_.notify_all();
}

bool Port::restTalk(RestTalk action)
{
    {
        std::lock_guard const lock(mu_);
        if (config_.kind != "user")
        {
            return false;
        }
        rest_ = action;
    }
    cv_.notify_all();
    return true;
}

void Port::resetSession(std::string const& reason)
{
    {
        std::lock_guard const lock(mu_);
        if (sessionId_.empty())
        {
            return;
        }
        sessionLost_ = true;
        lostReason_ = reason;
    }
    cv_.notify_all();
}

bool Port::hasSession() const
{
    std::lock_guard const lock(mu_);
    return !sessionId_.empty() && sendReady_;
}

TtmPort Port::config() const
{
    std::lock_guard const lock(mu_);
    return config_;
}

void Port::waitFor(int ms)
{
    std::unique_lock lock(mu_);
    cv_.wait_for(lock, std::chrono::milliseconds(ms), [this] { return !running_.load() || sessionLost_ || !events_.empty(); });
}

// Pushes the control state to the media engine: devices, levels, tone and whether the talk path
// is open (F7: "unmute" comes first on talk-on, last on talk-off).
void Port::applyControl()
{
    PortControl c;
    {
        std::lock_guard const lock(mu_);
        c.feed = config_.kind == "feed";
        c.inChannel = channelOfDevice(config_.inputDevice, "in");
        c.inLeft = config_.inputLeft == 2 ? 2 : 1;
        c.inRight = config_.inputRight == 1 ? 1 : 2;
        c.outChannel = channelOfDevice(config_.outputDevice, "out");
        c.outLeft = config_.outputLeft == 2 ? 2 : 1;
        c.outRight = config_.outputRight == 1 ? 1 : 2;
        c.sendReady = sendReady_;
        c.send = send_;
        c.open = c.feed || open_;
        c.inGainDb = config_.inputLevel.gainDb;
        c.inMuted = config_.inputLevel.muted;
        c.outGainDb = config_.outputLevel.gainDb;
        c.outMuted = config_.outputLevel.muted;
        c.toneHz = config_.testToneHz;
    }
    media_->setControl(c);
}

bool Port::check(int status, std::string const& what, std::string const& error)
{
    if (status == 401 || status == 403)
    {
        log::warn("talktome_auth_refused", {{"port", config_.id}, {"call", what}, {"status", std::to_string(status)}});
        if (ctx_.authLost)
        {
            ctx_.authLost();
        }
        std::lock_guard const lock(mu_);
        sessionLost_ = true;
        lostReason_ = "auth";
        return false;
    }
    if (status == 404 || status == 410)
    {
        // The session is gone in TalkToMe (restart, expiry, admin): create it again (F10).
        std::lock_guard const lock(mu_);
        sessionLost_ = true;
        lostReason_ = "not_found";
        return false;
    }
    log::warn("talktome_call_failed", {{"port", config_.id}, {"call", what}, {"status", std::to_string(status)}, {"error", error}});
    return false;
}

void Port::run()
{
    std::int64_t lastHeartbeat = 0;
    std::int64_t lastReconcile = 0;
    std::int64_t lastPoll = 0;
    while (running_.load())
    {
        bool lost = false;
        std::string reason;
        bool haveSession = false;
        {
            std::lock_guard const lock(mu_);
            lost = sessionLost_;
            reason = lostReason_;
            haveSession = !sessionId_.empty();
        }
        if (lost)
        {
            teardown(reason != "not_found" && reason != "kicked" && reason != "stream_closed" && reason != "auth", reason);
            if (ctx_.sessionRecreated)
            {
                ctx_.sessionRecreated(reason);
            }
            std::lock_guard const lock(mu_);
            sessionLost_ = false;
            haveSession = false;
        }
        if (!haveSession)
        {
            if (!setup())
            {
                {
                    std::lock_guard const lock(mu_);
                    state_ = "error";
                }
                waitFor(backoffMs_);
                backoffMs_ = std::min(backoffMs_ * 2, kMaxBackoffMs);
                continue;
            }
            backoffMs_ = 1000;
            lastHeartbeat = lastReconcile = lastPoll = monoNowMs();
        }

        // Events: from the stream thread's queue, or polled.
        auto const mode = ctx_.eventsMode();
        auto const now = monoNowMs();
        std::string session;
        {
            std::lock_guard const lock(mu_);
            session = sessionId_;
        }
        if (mode == EventsMode::Poll && now - lastPoll >= ctx_.env.pollMs)
        {
            lastPoll = now;
            auto const r = ctx_.api->pollEvents(session);
            if (r.ok())
            {
                std::lock_guard const lock(mu_);
                for (auto const& e : *r.value)
                {
                    events_.push_back(e);
                }
            }
            else
            {
                check(r.status, "events", r.error);
            }
        }
        std::deque<BridgeEvent> events;
        {
            std::lock_guard const lock(mu_);
            events.swap(events_);
        }
        for (auto const& e : events)
        {
            handleEvent(e);
        }
        if (now - lastHeartbeat >= kHeartbeatMs)
        {
            lastHeartbeat = now;
            picojson::object diag;
            picojson::object input;
            input["rmsDb"] = picojson::value(media_->stats.inputDb.load());
            input["peakDb"] = picojson::value(media_->stats.inputPeakDb.load());
            diag["input"] = picojson::value(input);
            picojson::object output;
            output["rmsDb"] = picojson::value(media_->stats.outputDb.load());
            output["peakDb"] = picojson::value(media_->stats.outputPeakDb.load());
            diag["outputs"] = picojson::value(picojson::array{picojson::value(output)});
            picojson::object body;
            body["mediaDiagnostics"] = picojson::value(diag);
            auto const r = ctx_.api->heartbeat(session, body);
            if (!r.ok())
            {
                check(r.status, "heartbeat", r.error);
            }
        }
        if (now - lastReconcile >= kReconcileMs)
        {
            lastReconcile = now;
            reconcile();
        }
        evaluateVideoReturn();
        evaluateTalk();
        evaluateFeedPause();
        bool videoChanged = false;
        {
            std::lock_guard const lock(mu_);
            videoChanged = std::exchange(videoDirty_, false) && config_.kind == "feed";
        }
        if (videoChanged)
        {
            restartVideo(session);
        }
        int const waitMs = mode == EventsMode::Poll ? std::max(20, ctx_.env.pollMs / 2) : 100;
        waitFor(waitMs);
    }
}

bool Port::setup()
{
    TtmPort config;
    {
        std::lock_guard const lock(mu_);
        state_ = "connecting";
        config = config_;
        videoDirty_ = false; // the new session reads the current video settings
    }
    auto* const videoInto = videoReturn();
    auto const session = ctx_.api->createSession(ctx_.bridgeId(), config.id, videoInto != nullptr);
    if (!session.ok())
    {
        if (session.status == 401 || session.status == 403)
        {
            check(session.status, "session", session.error);
        }
        std::lock_guard const lock(mu_);
        error_ = "session: " + session.error;
        sessionLost_ = false;
        log::warn("talktome_session_failed", {{"port", config.id}, {"status", std::to_string(session.status)}, {"error", session.error}});
        return false;
    }
    std::uint64_t generation = 0;
    {
        std::lock_guard const lock(mu_);
        sessionId_ = session.value->id;
        generation = ++generation_;
        ++sessionsCreated_;
        volume_ = VolumeBook(config.userId);
        volume_.setPanelSettings(session.value->panelSettings);
        for (auto const& t : session.value->targetAudio)
        {
            volume_.set(t.type, t.id, t.volume, t.muted);
        }
        sources_.clear();
        seenIds_.clear();
        seenSet_.clear();
        events_.clear();
        failedProducers_.clear();
        videoReturnSupported_ = session.value->feedVideo;
        videoProducers_.clear();
        videoNextTryMs_.clear();
        error_.clear();
    }
    if (videoInto != nullptr && !session.value->feedVideo)
    {
        log::warn("feed_video_return_unsupported", {{"port", config.id}, {"detail", "this TalkToMe does not give feed video to bridges"}});
    }
    log::info("talktome_session", {{"port", config.id}, {"session", session.value->id}, {"events", toName(ctx_.eventsMode())}});
    if (ctx_.eventsMode() != EventsMode::Poll)
    {
        sseStop_.store(false);
        sse_ = std::thread([this, id = session.value->id, generation] { sseLoop(id, generation); });
    }

    // Talk path: the plain send transport, then the producer (user ports start paused).
    if (channelOfDevice(config.inputDevice, "in") > 0)
    {
        auto const transport = ctx_.api->plainSendTransport(session.value->id);
        if (!transport.ok())
        {
            check(transport.status, "plain-send-transport", transport.error);
            std::lock_guard const lock(mu_);
            error_ = "send transport: " + transport.error;
            sessionLost_ = true;
            lostReason_ = "setup";
            return true; // the loop tears down and retries
        }
        auto send = *transport.value;
        if (send.ssrc == 0)
        {
            send.ssrc = randomSsrc();
        }
        {
            std::lock_guard const lock(mu_);
            send_ = send;
            sendReady_ = true;
        }
        applyControl();
        auto const producer = ctx_.api->createProducer(session.value->id, send.payloadType, send.ssrc);
        if (!producer.ok())
        {
            check(producer.status, "producer", producer.error);
            std::lock_guard const lock(mu_);
            error_ = "producer: " + producer.error;
            sessionLost_ = true;
            lostReason_ = "setup";
            return true;
        }
        std::lock_guard const lock(mu_);
        producerId_ = *producer.value;
    }
    else
    {
        std::lock_guard const lock(mu_);
        sendReady_ = true; // nothing to send: the port only listens
    }
    if (config.kind == "user")
    {
        reconcile();
    }
    else
    {
        startVideo(session.value->id, config);
    }
    {
        std::lock_guard const lock(mu_);
        state_ = "ready";
        talking_ = false;
        open_ = false;
    }
    applyControl();
    return true;
}

// Feed video (F5): when TalkToMe's admin chose one of our video sources for this feed and allows
// feed video, open the video transport and producer, and start sending (slate until IS-05 connects).
void Port::startVideo(std::string const& session, TtmPort const& config)
{
    int const channel = ctx_.channelOfVideoSource ? ctx_.channelOfVideoSource(config.videoSource) : 0;
    if (channel == 0 || !config.videoAllowed || !FeedVideo::available())
    {
        if (!config.videoSource.empty() && channel > 0 && !FeedVideo::available())
        {
            log::warn("feed_video_unavailable", {{"port", config.id}, {"detail", "built without FFmpeg"}});
        }
        return;
    }
    auto const transport = ctx_.api->videoSendTransport(session);
    if (!transport.ok())
    {
        log::warn("feed_video_transport_failed", {{"port", config.id}, {"status", std::to_string(transport.status)}, {"error", transport.error}});
        return;
    }
    auto const producer = ctx_.api->createVideoProducer(session);
    if (!producer.ok())
    {
        log::warn("feed_video_producer_failed", {{"port", config.id}, {"status", std::to_string(producer.status)}, {"error", producer.error}});
        ctx_.api->deleteVideo(session);
        return;
    }
    // The context, not the port: a thread that hangs can outlive the port.
    auto video = std::make_shared<FeedVideo>(ctx_.env, config.id, [&context = ctx_, channel] { return context.videoFlow(channel); });
    {
        std::lock_guard const lock(mu_);
        if (ctx_.stopping.load())
        {
            return; // the session is deleted next
        }
        video->start({transport.value->ip, transport.value->port, transport.value->payloadType, transport.value->ssrc});
        video_ = std::move(video);
        videoChannel_ = channel;
    }
    // The producer starts paused: resume it once RTP flows (the transport learns our address from
    // the first packets, comedia).
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    auto const resumed = ctx_.api->resumeVideoProducer(session, *producer.value);
    if (!resumed.ok())
    {
        log::warn("feed_video_resume_failed", {{"port", config.id}, {"status", std::to_string(resumed.status)}, {"error", resumed.error}});
    }
    std::lock_guard const lock(mu_);
    videoActive_ = resumed.ok();
    log::info("feed_video", {{"port", config.id}, {"channel", std::to_string(channel)}});
}

// The video source or "Allow Feed-Video" changed during the session: stop the old video and
// start again with the new settings (startVideo does nothing when video is now off).
void Port::restartVideo(std::string const& session)
{
    auto const video = this->video();
    if (video)
    {
        video->stop(); // not under the lock: it can take its time limit
    }
    TtmPort config;
    {
        std::lock_guard const lock(mu_);
        video_.reset();
        videoActive_ = false;
        videoChannel_ = 0;
        config = config_;
    }
    if (video)
    {
        ctx_.api->deleteVideo(session);
        log::info("feed_video_stopped", {{"port", config.id}});
    }
    startVideo(session, config);
}

void Port::teardown(bool deleteSession, std::string const& reason)
{
    auto const video = this->video();
    if (video)
    {
        video->stop();
    }
    {
        std::lock_guard const lock(mu_);
        video_.reset();
        videoActive_ = false;
    }
    endVideoReturn({}); // the consumer goes with the session
    std::string session;
    {
        std::lock_guard const lock(mu_);
        session = sessionId_;
        videoProducers_.clear();
        sessionId_.clear();
        producerId_.clear();
        sendReady_ = false;
        talking_ = false;
        open_ = false;
        feedPaused_ = false;
        consumerByProducer_.clear();
        sources_.clear();
        addressedBy_.clear();
        state_ = running_.load() ? "connecting" : "idle";
    }
    sseStop_.store(true);
    media_->removeAllConsumers();
    applyControl();
    if (deleteSession && !session.empty())
    {
        if (video)
        {
            ctx_.api->deleteVideo(session);
        }
        ctx_.api->deleteSession(session, "mxl-talktome-bridge: " + reason);
    }
    if (sse_.joinable())
    {
        sse_.join();
    }
    if (!session.empty())
    {
        log::info("talktome_session_closed", {{"port", config_.id}, {"session", session}, {"reason", reason}});
    }
}

void Port::sseLoop(std::string sessionId, std::uint64_t generation)
{
    SseParser parser;
    auto const mode = ctx_.eventsMode();
    auto const result = ctx_.api->streamEvents(
        sessionId,
        [&](char const* data, std::size_t size) {
            auto const events = parser.feed(data, size);
            if (events.empty())
            {
                return;
            }
            std::lock_guard const lock(mu_);
            for (auto const& e : events)
            {
                if (e.event == "bridge-event")
                {
                    events_.push_back(parseEvent(e.data));
                }
            }
            cv_.notify_all();
        },
        sseStop_, mode == EventsMode::Auto ? kFirstByteTimeoutMs : 0);
    if (sseStop_.load())
    {
        return;
    }
    // TalkToMe closes the whole session when its last event stream closes (§3), so the session is
    // gone: recreate it (and let the bridge count the drop for the auto fallback, F10).
    std::string const reason = !result.error.empty() ? result.error : (result.status >= 400 ? "http_" + std::to_string(result.status) : "closed");
    log::warn("talktome_events_stream_ended", {{"port", config_.id}, {"reason", reason}, {"status", std::to_string(result.status)}});
    if (ctx_.sseDropped)
    {
        ctx_.sseDropped(reason);
    }
    std::lock_guard const lock(mu_);
    if (generation == generation_ && sessionId_ == sessionId)
    {
        sessionLost_ = true;
        lostReason_ = "stream_closed";
    }
    cv_.notify_all();
}

void Port::handleEvent(BridgeEvent const& event)
{
    {
        std::lock_guard const lock(mu_);
        if (!event.id.empty())
        {
            // De-duplication by event id (stream and reconnect may deliver one twice).
            if (seenSet_.count(event.id) != 0)
            {
                return;
            }
            seenSet_.insert(event.id);
            seenIds_.push_back(event.id);
            if (seenIds_.size() > 512)
            {
                seenSet_.erase(seenIds_.front());
                seenIds_.pop_front();
            }
        }
    }
    auto const& p = event.payload;
    if (event.event == "new-producer")
    {
        auto const producer = parseProducer(p);
        if (producer.video)
        {
            addVideoProducer(producer);
        }
        else
        {
            ensureConsumer(producer);
        }
    }
    else if (event.event == "producer-closed")
    {
        dropVideoProducer(json::fieldString(p, "producerId"));
        dropConsumerByProducer(json::fieldString(p, "producerId"));
    }
    else if (event.event == "consumer-closed")
    {
        auto const producer = json::fieldString(p, "producerId");
        auto const consumer = json::fieldString(p, "consumerId");
        dropVideoProducer(producer);
        std::lock_guard const lock(mu_);
        for (auto it = consumerByProducer_.begin(); it != consumerByProducer_.end(); ++it)
        {
            if (it->second == consumer || it->first == producer)
            {
                media_->removeConsumer(it->second);
                sources_.erase(it->first);
                consumerByProducer_.erase(it);
                break;
            }
        }
    }
    else if (event.event == "incoming-talk-state")
    {
        std::vector<std::string> who;
        if (auto const state = json::field(p, "state"))
        {
            if (auto const list = json::field(*state, "addressedNow"); list && list->is<picojson::array>())
            {
                for (auto const& entry : list->get<picojson::array>())
                {
                    who.push_back(json::fieldString(entry, "targetType") + " " + std::to_string(json::fieldInt(entry, "targetId", 0)));
                }
            }
        }
        std::lock_guard const lock(mu_);
        addressedBy_ = who;
    }
    else if (event.event == "api-talk-command" || (event.event == "panel-command" && json::fieldString(p, "kind") == "talk"))
    {
        auto const action = json::fieldString(p, "action");
        auto const commandId = json::fieldString(p, "commandId");
        bool ok = true;
        {
            std::lock_guard const lock(mu_);
            if (config_.kind != "user")
            {
                ok = false;
            }
            else if (action == "press")
            {
                extPressed_ = true;
                auto const type = json::fieldString(p, "targetType");
                int const id = json::fieldInt(p, "targetId", 0);
                if ((type == "user" || type == "conference") && id > 0)
                {
                    extTargets_ = {TalkTarget{type, id, ""}};
                }
            }
            else if (action == "release" || action == "stop")
            {
                extPressed_ = false;
                if (json::fieldBool(p, "tapToLock", false))
                {
                    extLatched_ = true;
                }
                if (action == "stop")
                {
                    extLatched_ = false;
                }
                if (!extLatched_)
                {
                    extTargets_.clear();
                }
            }
            else if (action == "lock-toggle" || action == "lock")
            {
                extLatched_ = action == "lock" ? true : !extLatched_;
            }
            else if (action == "unlock")
            {
                extLatched_ = false;
            }
            else
            {
                ok = false;
            }
        }
        evaluateTalk();
        std::string session;
        {
            std::lock_guard const lock(mu_);
            session = sessionId_;
        }
        ctx_.api->commandResult(session, commandId, ok, ok ? "" : "unsupported");
    }
    else if (event.event == "api-target-audio-command")
    {
        // As TalkToMe's bridge client: volume-up/-down (step 0.01–1, default 0.1, range 0–1) or
        // mute-toggle for a user, conference or feed target; the result carries the new state.
        auto const commandId = json::fieldString(p, "commandId");
        std::string session;
        std::optional<TargetVolume> state;
        bool feed = false;
        std::size_t sourceCount = 0;
        {
            std::lock_guard const lock(mu_);
            session = sessionId_;
            feed = config_.kind == "feed";
            sourceCount = sources_.size();
            if (!feed)
            {
                state = volume_.command(json::fieldString(p, "action"), json::fieldString(p, "targetType"), json::fieldInt(p, "targetId", 0),
                    json::fieldDouble(p, "step", 0.1));
                if (state)
                {
                    applyGainsLocked();
                }
            }
        }
        if (feed)
        {
            ctx_.api->commandResult(session, commandId, false, "feed-bridge-port");
        }
        else if (!state)
        {
            ctx_.api->commandResult(session, commandId, false, "unsupported-action");
        }
        else
        {
            picojson::object extra;
            extra["volume"] = picojson::value(state->volume);
            extra["muted"] = picojson::value(state->muted);
            ctx_.api->commandResult(session, commandId, true, "", extra);
        }
        log::info("target_audio", {{"port", config_.id}, {"action", json::fieldString(p, "action")},
                                      {"target", json::fieldString(p, "targetType") + " " + std::to_string(json::fieldInt(p, "targetId", 0))},
                                      {"volume", state ? std::to_string(state->volume) : "-"}, {"muted", state && state->muted ? "true" : "false"},
                                      {"sources", std::to_string(sourceCount)}});
    }
    else if (event.event == "session-kicked")
    {
        std::lock_guard const lock(mu_);
        sessionLost_ = true;
        lostReason_ = "kicked";
    }
    else if (event.event == "panel-command" || event.event == "panel-state-request")
    {
        // TalkToMe's remote panel for the bridge user: new panel settings (member levels, listen
        // exclusions, stopped feeds) and target volumes are applied; talk commands are handled
        // above; device and production changes are not possible on a bridge.
        auto const kind = json::fieldString(p, "kind");
        bool ok = true;
        std::string reason;
        std::string session;
        picojson::object extra;
        {
            std::lock_guard const lock(mu_);
            session = sessionId_;
            if (event.event == "panel-command")
            {
                if (auto const settings = json::field(p, "panelSettings"))
                {
                    volume_.setPanelSettings(*settings);
                }
                if (kind == "target-audio")
                {
                    auto const audio = json::field(p, "audio");
                    auto const type = audio ? json::fieldString(*audio, "targetType") : std::string();
                    if (!audio || targetKey(type, json::fieldInt(*audio, "targetId", 0)).empty())
                    {
                        ok = false;
                        reason = "Invalid audio target";
                    }
                    else
                    {
                        volume_.set(type, json::fieldInt(*audio, "targetId", 0), json::fieldDouble(*audio, "volume", 0.9), json::fieldBool(*audio, "muted", false));
                    }
                }
                else if (kind == "production" || kind == "order")
                {
                    ok = false;
                    reason = "not available on a bridge port";
                }
                applyGainsLocked();
            }
            extra["report"] = picojson::value(panelReportLocked());
        }
        ctx_.api->commandResult(session, json::fieldString(p, "commandId"), ok, reason, extra);
    }
}

void Port::applyGainsLocked()
{
    for (auto const& [producerId, source] : sources_)
    {
        media_->setConsumerGain(producerId, volume_.gainFor(source.appType, source.appId, source.speakerUserId));
    }
}

picojson::object Port::panelReportLocked() const
{
    auto const panel = volume_.panelSettings();
    picojson::object report;
    report["revision"] = picojson::value(static_cast<double>(json::fieldInt(panel, "revision", 0)));
    auto const storage = json::field(panel, "storage");
    report["storage"] = storage ? *storage : picojson::value(picojson::object{});
    report["audioStates"] = volume_.audioStates();
    picojson::array targets;
    for (auto const& t : talking_ ? config_.targets : std::vector<TalkTarget>{})
    {
        picojson::object o;
        o["type"] = picojson::value(t.type);
        o["id"] = picojson::value(static_cast<double>(t.id));
        targets.emplace_back(o);
    }
    picojson::object runtime;
    runtime["devices"] = picojson::value(picojson::array{});
    runtime["outputSupported"] = picojson::value(false);
    runtime["talking"] = picojson::value(talking_);
    runtime["targets"] = picojson::value(targets);
    runtime["lockedTargets"] = picojson::value(locked_ ? targets : picojson::array{});
    report["runtime"] = picojson::value(runtime);
    return report;
}

void Port::ensureConsumer(ProducerInfo const& producer)
{
    std::string session;
    {
        std::lock_guard const lock(mu_);
        if (config_.kind != "user" || sessionId_.empty() || producer.producerId.empty() || consumerByProducer_.count(producer.producerId) != 0 ||
            failedProducers_.count(producer.producerId) != 0 || producer.producerId == producerId_)
        {
            return;
        }
        session = sessionId_;
    }
    auto const consumer = ctx_.api->createConsumer(session, producer.producerId);
    if (!consumer.ok())
    {
        if (consumer.status == 400 || consumer.status == 409)
        {
            // A video producer or one we cannot consume: do not ask again in this session.
            std::lock_guard const lock(mu_);
            failedProducers_.insert(producer.producerId);
            return;
        }
        check(consumer.status, "consumer", consumer.error);
        return;
    }
    auto media = std::make_unique<ConsumerMedia>();
    media->consumerId = consumer.value->id;
    media->producerId = producer.producerId;
    media->speakerUserId = producer.speakerUserId;
    media->speakerName = producer.speakerName;
    media->via = (producer.appType == "conference" || producer.appType == "feed") && producer.appId > 0
                     ? producer.appType + " " + std::to_string(producer.appId)
                     : "user " + std::to_string(producer.speakerUserId);
    media->serverIp = consumer.value->ip;
    media->serverPort = consumer.value->port;
    media->localSsrc = randomSsrc();
    media->ssrc = consumer.value->ssrc;
    media->pool = ctx_.pool;
    if (!ctx_.pool->acquire(media->socket))
    {
        log::error("rtp_port_pool_exhausted", {{"port", config_.id}, {"pool", std::to_string(ctx_.pool->size())}});
        media->pool = nullptr;
        ctx_.api->deleteConsumer(session, consumer.value->id);
        return;
    }
    media->localPort = media->socket.localPort();
    auto const own = ctx_.ownUserIds ? ctx_.ownUserIds() : std::set<int>{};
    media->ownBridgePort = own.count(producer.speakerUserId) != 0;
    // The RTP handshake (comedia): three receiver reports 15 ms apart from the receive port, so
    // the server learns where to send (§3). The engine then repeats one every second.
    auto const rr = buildRtcpReceiverReport(media->localSsrc);
    for (int i = 0; i < 3; ++i)
    {
        media->socket.sendTo(media->serverIp, media->serverPort, rr.data(), rr.size());
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    media->lastKeepaliveMs = monoNowMs();
    // The gain is set before the consumer resumes, so the first audio already has it.
    {
        std::lock_guard const lock(mu_);
        consumerByProducer_[producer.producerId] = consumer.value->id;
        sources_[producer.producerId] = producer;
        media_->setConsumerGain(producer.producerId, volume_.gainFor(producer.appType, producer.appId, producer.speakerUserId));
    }
    auto const consumerId = consumer.value->id;
    media_->addConsumer(std::move(media));
    auto const resumed = ctx_.api->resumeConsumer(session, consumerId);
    if (!resumed.ok())
    {
        log::warn("talktome_consumer_resume_failed", {{"port", config_.id}, {"consumer", consumerId}, {"status", std::to_string(resumed.status)}, {"error", resumed.error}});
        media_->removeConsumer(consumerId);
        ctx_.api->deleteConsumer(session, consumerId);
        std::lock_guard const lock(mu_);
        consumerByProducer_.erase(producer.producerId);
        if (resumed.status == 404)
        {
            sessionLost_ = true;
            lostReason_ = "not_found";
        }
        return;
    }
    log::info("talktome_consumer", {{"port", config_.id}, {"consumer", consumerId}, {"speaker", producer.speakerName}});
}

void Port::dropConsumerByProducer(std::string const& producerId)
{
    std::string consumer;
    std::string session;
    {
        std::lock_guard const lock(mu_);
        auto const it = consumerByProducer_.find(producerId);
        if (it == consumerByProducer_.end())
        {
            return;
        }
        consumer = it->second;
        session = sessionId_;
        consumerByProducer_.erase(it);
        sources_.erase(producerId);
    }
    media_->removeConsumer(consumer);
    ctx_.api->deleteConsumer(session, consumer);
}

// Compares the consumers with the server's active producers: adds missing ones, drops stale ones,
// re-applies the per-speaker gains (F10 reconcile).
void Port::reconcile()
{
    std::string session;
    {
        std::lock_guard const lock(mu_);
        if (config_.kind != "user" || sessionId_.empty())
        {
            return;
        }
        session = sessionId_;
    }
    auto const list = ctx_.api->activeProducers(session);
    if (!list.ok())
    {
        check(list.status, "active-producers", list.error);
        return;
    }
    std::set<std::string> active;
    for (auto const& p : *list.value)
    {
        active.insert(p.producerId);
        if (p.video)
        {
            addVideoProducer(p);
            continue;
        }
        ensureConsumer(p);
        std::lock_guard const lock(mu_);
        if (consumerByProducer_.count(p.producerId) != 0)
        {
            sources_[p.producerId] = p;
            media_->setConsumerGain(p.producerId, volume_.gainFor(p.appType, p.appId, p.speakerUserId));
        }
    }
    std::vector<std::string> stale;
    {
        std::lock_guard const lock(mu_);
        for (auto const& [producer, consumer] : consumerByProducer_)
        {
            if (active.count(producer) == 0)
            {
                stale.push_back(producer);
            }
        }
        for (auto const& producer : videoProducers_)
        {
            if (active.count(producer.producerId) == 0)
            {
                stale.push_back(producer.producerId);
            }
        }
    }
    for (auto const& producer : stale)
    {
        dropVideoProducer(producer);
        dropConsumerByProducer(producer);
    }
}

VideoReturn* Port::videoReturn() const
{
    std::lock_guard const lock(mu_);
    return config_.kind == "user" && ctx_.videoReturn ? ctx_.videoReturn(channelOfDevice(config_.outputDevice, "out")) : nullptr;
}

void Port::addVideoProducer(ProducerInfo const& producer)
{
    std::lock_guard const lock(mu_);
    if (producer.producerId.empty() || producer.appType != "feed")
    {
        return;
    }
    // Announced again: it can be allowed now.
    videoNextTryMs_.erase(producer.producerId);
    for (auto& known : videoProducers_)
    {
        if (known.producerId == producer.producerId)
        {
            known = producer;
            return;
        }
    }
    videoProducers_.push_back(producer);
}

void Port::dropVideoProducer(std::string const& producerId)
{
    std::lock_guard const lock(mu_);
    videoNextTryMs_.erase(producerId);
    std::erase_if(videoProducers_, [&](ProducerInfo const& p) { return p.producerId == producerId; });
}

// Feed video return (F13): keeps the channel's output on the first feed with video that the port gets, or
// on the feed of the settings, and the audio of the same feed in step with it.
void Port::evaluateVideoReturn()
{
    auto* const into = videoReturn();
    if (into == nullptr)
    {
        return;
    }
    std::string session;
    std::string id;
    std::string current;
    std::string currentConsumer;
    std::optional<ProducerInfo> next;
    std::string audioProducer;
    std::string state = "waiting";
    std::string reason = "no feed with video is assigned to this port and active";
    std::vector<std::pair<int, std::string>> feeds;
    bool currentWanted = false;
    {
        int const wantedFeed = ctx_.videoReturnFeed ? ctx_.videoReturnFeed(channelOfDevice(config().outputDevice, "out")) : 0;
        auto const now = monoNowMs();
        std::lock_guard const lock(mu_);
        if (sessionId_.empty())
        {
            return;
        }
        session = sessionId_;
        id = config_.id;
        current = videoProducerId_;
        currentConsumer = videoConsumerId_;
        for (auto const& p : videoProducers_)
        {
            if (std::none_of(feeds.begin(), feeds.end(), [&](auto const& f) { return f.first == p.appId; }))
            {
                feeds.emplace_back(p.appId, p.speakerName);
            }
            if (wantedFeed != 0 && p.appId != wantedFeed)
            {
                continue;
            }
            auto const retry = videoNextTryMs_.find(p.producerId);
            if (p.producerId == current)
            {
                currentWanted = true;
            }
            else if (retry != videoNextTryMs_.end() && now < retry->second)
            {
                state.clear(); // the note of the failed try stays
            }
            else if (!next)
            {
                next = p;
            }
        }
        if (!into->writing())
        {
            // Nobody gets a picture: take none, and do not let the sound wait for it.
            state = into->enabled() ? "error" : "off";
            reason = into->enabled() ? "the MXL flow is not there (yet)" : "the NMOS sender is switched off";
            currentWanted = false;
            next.reset();
        }
        else if (!videoReturnSupported_)
        {
            state = "unsupported";
            reason = "this TalkToMe does not give feed video to bridges: it is too old";
        }
        else if (!VideoReturn::available())
        {
            state = "error";
            reason = "built without FFmpeg";
            next.reset();
        }
        else if (wantedFeed != 0 && !next && !state.empty())
        {
            reason = "feed " + std::to_string(wantedFeed) + " has no video now, or is not assigned to this port";
        }
    }
    if (!into->claim(id))
    {
        return; // another port plays into this channel
    }
    into->setFeeds(id, feeds);
    if (!current.empty() && !currentWanted)
    {
        endVideoReturn(session);
        current.clear();
    }
    if (current.empty())
    {
        if (!next)
        {
            if (!state.empty())
            {
                into->note(id, state, reason);
            }
            return;
        }
        if (!consumeVideo(*into, session, *next))
        {
            return;
        }
    }
    // The audio of the same feed, best from the same client.
    std::shared_ptr<AvSync> sync;
    {
        std::lock_guard const lock(mu_);
        auto const video = std::find_if(videoProducers_.begin(), videoProducers_.end(), [&](ProducerInfo const& p) { return p.producerId == videoProducerId_; });
        for (auto const& [producerId, source] : sources_)
        {
            if (video != videoProducers_.end() && source.appType == "feed" && source.appId == video->appId && (audioProducer.empty() || source.peerId == video->peerId))
            {
                audioProducer = producerId;
            }
        }
        sync = audioProducer.empty() ? nullptr : into->sync();
    }
    media_->setSync(std::move(sync), audioProducer);
}

// Creates the consumer of a feed's video and hands it to the channel's output.
bool Port::consumeVideo(VideoReturn& into, std::string const& session, ProducerInfo const& producer)
{
    auto const portId = config().id;
    auto const failed = [&](std::string const& state, std::string const& reason, int retryMs) {
        into.note(portId, state, reason);
        log::warn("feed_video_return_failed", {{"port", portId}, {"feed", std::to_string(producer.appId)}, {"reason", reason}});
        std::lock_guard const lock(mu_);
        videoNextTryMs_[producer.producerId] = monoNowMs() + retryMs;
        return false;
    };
    auto const consumer = ctx_.api->createVideoConsumer(session, producer.producerId);
    if (!consumer.ok())
    {
        if (consumer.status == 403)
        {
            // Not an error of the session: TalkToMe announces the producer again when it is allowed.
            return failed("refused", "TalkToMe refuses the video: the feed is not assigned to the bridge user, or feed video is not allowed", kReconcileMs);
        }
        return failed("error", "consumer: " + consumer.error + " (HTTP " + std::to_string(consumer.status) + ")", kVideoRetryMs);
    }
    auto const& c = *consumer.value;
    auto source = std::make_unique<VideoReturnSource>();
    source->feedId = producer.appId;
    source->feedName = producer.speakerName;
    if (c.mimeType == "video/VP8")
    {
        source->codec = VideoCodec::Vp8;
    }
    else if (c.mimeType == "video/H264")
    {
        source->codec = VideoCodec::H264;
    }
    else
    {
        ctx_.api->deleteConsumer(session, c.id);
        return failed("error", "the feed sends " + c.mimeType + ", only VP8 and H.264 are supported", kReconcileMs);
    }
    source->payloadType = c.payloadType;
    source->ssrc = c.ssrc;
    source->rtxPayloadType = c.rtxPayloadType;
    source->rtxSsrc = c.rtxSsrc;
    source->orientationId = c.orientationId;
    source->serverIp = c.ip;
    source->serverPort = c.port;
    source->localSsrc = randomSsrc();
    if (!ctx_.pool->acquire(source->socket))
    {
        ctx_.api->deleteConsumer(session, c.id);
        return failed("error", "no free RTP port (RTP_PORT_MIN, RTP_PORT_MAX)", kVideoRetryMs);
    }
    source->pool = ctx_.pool;
    source->localPort = source->socket.localPort();
    // The RTP handshake, as for audio (see ensureConsumer); the receiver then repeats it every second.
    auto const rr = buildRtcpReceiverReport(source->localSsrc);
    for (int i = 0; i < 3; ++i)
    {
        source->socket.sendTo(source->serverIp, source->serverPort, rr.data(), rr.size());
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    into.connect(std::move(source));
    {
        std::lock_guard const lock(mu_);
        videoProducerId_ = producer.producerId;
        videoConsumerId_ = c.id;
    }
    auto const resumed = ctx_.api->resumeConsumer(session, c.id);
    if (!resumed.ok())
    {
        endVideoReturn(session);
        return failed("error", "consumer resume: " + resumed.error + " (HTTP " + std::to_string(resumed.status) + ")", kVideoRetryMs);
    }
    log::info("feed_video_return", {{"port", portId}, {"feed", std::to_string(producer.appId)}, {"name", producer.speakerName}, {"codec", c.mimeType}, {"consumer", c.id}});
    return true;
}

// Ends the consumer. Without a session (it is gone, or goes) the port also gives the channel back.
void Port::endVideoReturn(std::string const& session)
{
    auto* const into = videoReturn();
    if (into == nullptr)
    {
        return;
    }
    std::string consumer;
    std::string id;
    {
        std::lock_guard const lock(mu_);
        id = config_.id;
        videoProducerId_.clear();
        consumer = std::exchange(videoConsumerId_, {});
    }
    media_->setSync(nullptr, {});
    if (session.empty())
    {
        into->release(id);
        return;
    }
    if (!consumer.empty())
    {
        into->disconnect();
        ctx_.api->deleteConsumer(session, consumer);
        log::info("feed_video_return_ended", {{"port", id}, {"consumer", consumer}});
    }
}

// F11 for feed ports: with "pause", the feed's audio producer is paused while its MXL input is
// missing, and resumed when the input is back.
void Port::evaluateFeedPause()
{
    std::string session;
    std::string producer;
    bool pause = false;
    {
        std::lock_guard const lock(mu_);
        if (config_.kind != "feed" || sessionId_.empty() || producerId_.empty())
        {
            return;
        }
        int const inChannel = channelOfDevice(config_.inputDevice, "in");
        pause = inChannel > 0 && ctx_.pauseWithoutInput && ctx_.pauseWithoutInput(inChannel) && media_->stats.inputMissing.load();
        if (pause == feedPaused_)
        {
            return;
        }
        session = sessionId_;
        producer = producerId_;
    }
    auto const r = ctx_.api->producerAction(session, producer, !pause);
    if (!r.ok())
    {
        check(r.status, pause ? "producer pause" : "producer resume", r.error);
        return;
    }
    std::lock_guard const lock(mu_);
    feedPaused_ = pause;
    log::info(pause ? "feed_paused_no_input" : "feed_resumed", {{"port", config_.id}});
}

// The union of the talk sources decides; talk-on is confirmed step by step and rolled back on a
// failure (F7): open the talk path, resume the producer, set the talk state.
void Port::evaluateTalk()
{
    std::string session;
    std::string producer;
    std::vector<TalkTarget> targets;
    bool want = false;
    bool lock = false;
    bool current = false;
    {
        std::lock_guard const guard(mu_);
        if (config_.kind != "user" || sessionId_.empty() || producerId_.empty())
        {
            return;
        }
        auto const now = monoNowMs();
        if (config_.triggerMode == "audio-level")
        {
            double const level = media_->stats.inputDb.load();
            if (level >= config_.thresholdDb && !media_->stats.inputMissing.load())
            {
                voxActive_ = true;
                voxReleaseAtMs_ = now + kVoxReleaseMs;
            }
            else if (voxActive_ && now >= voxReleaseAtMs_)
            {
                voxActive_ = false;
            }
        }
        else
        {
            voxActive_ = false;
        }
        std::vector<std::string> sources;
        if (config_.triggerMode == "always-on")
        {
            sources.emplace_back("always_on");
        }
        if (voxActive_)
        {
            sources.emplace_back("vox");
        }
        if (extPressed_ || extLatched_)
        {
            sources.emplace_back("external");
        }
        if (rest_ != RestTalk::Off)
        {
            sources.emplace_back("rest");
        }
        // F11 "pause": while the MXL input is missing the port does not talk (producer paused).
        int const inChannel = channelOfDevice(config_.inputDevice, "in");
        bool const paused = inChannel > 0 && ctx_.pauseWithoutInput && ctx_.pauseWithoutInput(inChannel) && media_->stats.inputMissing.load();
        talkSources_ = paused ? std::string("paused_no_input") : join(sources);
        // The external command's own target while it talks, else the port's trigger targets.
        auto const& effective = ((extPressed_ || extLatched_) && !extTargets_.empty()) ? extTargets_ : config_.targets;
        want = !paused && !sources.empty() && !effective.empty();
        lock = want && (extLatched_ || rest_ == RestTalk::Latched);
        current = talking_;
        if (want == current && (!want || lock == locked_))
        {
            return;
        }
        session = sessionId_;
        producer = producerId_;
        targets = effective;
    }
    if (want)
    {
        {
            std::lock_guard const guard(mu_);
            open_ = true;
        }
        applyControl();
        if (!current)
        {
            auto const resumed = ctx_.api->producerAction(session, producer, true);
            if (!resumed.ok())
            {
                check(resumed.status, "producer resume", resumed.error);
                {
                    std::lock_guard const guard(mu_);
                    open_ = false;
                    error_ = "talk: resume failed";
                }
                applyControl();
                return;
            }
        }
        auto const state = ctx_.api->talkState(session, true, targets, lock);
        if (!state.ok())
        {
            check(state.status, "talk-state", state.error);
            if (!current)
            {
                ctx_.api->producerAction(session, producer, false);
            }
            {
                std::lock_guard const guard(mu_);
                open_ = false;
                error_ = "talk: talk-state failed";
            }
            applyControl();
            return;
        }
        std::lock_guard const guard(mu_);
        talking_ = true;
        locked_ = lock;
        log::info("talk_on", {{"port", config_.id}, {"sources", talkSources_}, {"locked", lock ? "true" : "false"}});
    }
    else
    {
        ctx_.api->talkState(session, false, {}, false);
        ctx_.api->producerAction(session, producer, false);
        {
            std::lock_guard const guard(mu_);
            talking_ = false;
            locked_ = false;
            open_ = false;
        }
        applyControl();
        log::info("talk_off", {{"port", config_.id}});
    }
}

PortStatus Port::status() const
{
    PortStatus s;
    {
        std::lock_guard const lock(mu_);
        s.id = config_.id;
        s.kind = config_.kind;
        s.label = config_.label;
        s.userId = config_.userId;
        s.feedId = config_.feedId;
        s.inChannel = channelOfDevice(config_.inputDevice, "in");
        s.outChannel = channelOfDevice(config_.outputDevice, "out");
        s.state = state_;
        s.error = error_;
        s.sessionId = sessionId_;
        s.talking = talking_ || config_.kind == "feed";
        s.locked = locked_;
        s.talkSources = talkSources_;
        s.triggerMode = config_.triggerMode;
        s.targets = config_.targets;
        s.addressedBy = addressedBy_;
        s.sessionsCreated = sessionsCreated_;
        s.videoChannel = videoChannel_;
        s.videoActive = videoActive_;
        if (video_)
        {
            s.video = video_->stats();
        }
    }
    s.consumers = media_->consumers();
    s.inputDb = media_->stats.inputDb.load();
    s.outputDb = media_->stats.outputDb.load();
    s.inputMissing = media_->stats.inputMissing.load();
    s.rtpSent = media_->stats.rtpSent.load();
    s.rtpReceived = media_->stats.rtpReceived.load();
    s.encoderErrors = media_->stats.encoderErrors.load() + s.video.encoderErrors;
    return s;
}

picojson::value Port::report() const
{
    auto const s = status();
    picojson::object o;
    o["state"] = picojson::value(s.state == "ready" ? std::string(s.talking ? "talking" : "ready") : s.state);
    if (!s.error.empty())
    {
        o["error"] = picojson::value(s.error);
    }
    picojson::object input;
    input["rmsDb"] = picojson::value(s.inputDb);
    input["peakDb"] = picojson::value(media_->stats.inputPeakDb.load());
    o["input"] = picojson::value(input);
    if (s.kind == "user")
    {
        picojson::object output;
        output["rmsDb"] = picojson::value(s.outputDb);
        output["peakDb"] = picojson::value(media_->stats.outputPeakDb.load());
        o["output"] = picojson::value(output);
    }
    return picojson::value(o);
}
} // namespace ttb
