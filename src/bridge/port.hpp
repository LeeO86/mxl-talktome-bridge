#pragma once

#include "bridge/media.hpp"
#include "bridge/volume.hpp"
#include "config/config.hpp"
#include "rtp/rtp.hpp"
#include "ttm/api.hpp"
#include "ttm/sse.hpp"
#include "video/feed.hpp"
#include "video/return.hpp"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace ttb
{
// What all ports share; owned by the Bridge.
struct BridgeContext
{
    TtmApi* api = nullptr;
    EnvConfig env;
    PortPool* pool = nullptr;
    MediaEngine* engine = nullptr;
    std::function<std::string()> bridgeId;
    // The event mode in force (auto may have fallen back to poll).
    std::function<EventsMode()> eventsMode;
    // TalkToMe refused our credentials: re-announce.
    std::function<void()> authLost;
    // An event stream ended: `reason` "first_byte_timeout", "closed" or the transport error.
    std::function<void(std::string const&)> sseDropped;
    // The TalkToMe users of this bridge's other ports (for the F6 option).
    std::function<std::set<int>()> ownUserIds;
    // A session was created again after a loss (metrics, `reason`).
    std::function<void(std::string const&)> sessionRecreated;
    // The virtual channel whose announced video source id is `id` (0 = none of ours), and that
    // channel's IS-05 video connection {domain id, flow id}.
    std::function<int(std::string const&)> channelOfVideoSource;
    std::function<std::pair<std::string, std::string>(int)> videoFlow;
    // F13: the feed video return of channel n (null: not in VIDEO_RETURN_CHANNELS), and the feed chosen in
    // the settings (0 = the first one).
    std::function<VideoReturn*(int)> videoReturn;
    std::function<int(int)> videoReturnFeed;
    // F11: true when channel n is set to pause the producer while its MXL input is missing.
    std::function<bool(int)> pauseWithoutInput;
    // The bridge is stopping: no feed video starts any more.
    std::atomic<bool> stopping{false};
};

enum class RestTalk
{
    Off,
    On,
    Latched,
};

struct PortStatus
{
    std::string id;
    std::string kind;
    std::string label;
    int userId = 0;
    int feedId = 0;
    int inChannel = 0;
    int outChannel = 0;
    std::string state; // idle, connecting, ready, error
    std::string error;
    std::string sessionId;
    bool talking = false;
    bool locked = false;
    std::string talkSources; // e.g. "rest,vox"
    std::string triggerMode;
    std::vector<TalkTarget> targets;
    std::vector<std::string> addressedBy; // who talks to this port now ("user 12", "conference 3")
    std::vector<ConsumerSnapshot> consumers;
    double inputDb = -120;
    double outputDb = -120;
    bool inputMissing = true;
    std::uint64_t rtpSent = 0;
    std::uint64_t rtpReceived = 0;
    std::uint64_t encoderErrors = 0;
    std::uint64_t sessionsCreated = 0;
    int videoChannel = 0;
    bool videoActive = false;
    FeedVideoStats video;
};

// One TalkToMe port: its session, event stream, talk state and consumers (SPECIFICATION.md F2–F10),
// on its own thread. The media side lives in MediaPort; this class only drives the control plane.
class Port
{
public:
    Port(BridgeContext& context, TtmPort config);
    ~Port();
    Port(Port const&) = delete;
    Port& operator=(Port const&) = delete;

    void start();
    // Stops the thread; with `closeSession` the session is deleted in TalkToMe first.
    void stop(bool closeSession);
    // The feed video that runs, or null. For the shutdown, which stops it before the port.
    [[nodiscard]] std::shared_ptr<FeedVideo> video() const;
    // New levels, tone, trigger or targets for the same port and devices.
    void update(TtmPort const& config);
    // The bridge's own talk call (F7). False for a feed port.
    bool restTalk(RestTalk action);
    // Drop the session (the bridge re-announced or the event mode changed).
    void resetSession(std::string const& reason);
    [[nodiscard]] PortStatus status() const;
    [[nodiscard]] bool hasSession() const;
    [[nodiscard]] TtmPort config() const;
    // The port's entry for POST /api/v1/bridge/:id/status.
    [[nodiscard]] picojson::value report() const;

private:
    void run();
    bool setup();
    void teardown(bool deleteSession, std::string const& reason);
    void sseLoop(std::string sessionId, std::uint64_t generation);
    void handleEvent(BridgeEvent const& event);
    void ensureConsumer(ProducerInfo const& producer);
    // Feed video return (F13): takes note of a producer or its end, then evaluateVideoReturn() connects,
    // changes or ends the consumer.
    void addVideoProducer(ProducerInfo const& producer);
    void dropVideoProducer(std::string const& producerId);
    void evaluateVideoReturn();
    bool consumeVideo(VideoReturn& into, std::string const& session, ProducerInfo const& producer);
    void endVideoReturn(std::string const& session);
    [[nodiscard]] VideoReturn* videoReturn() const;
    void dropConsumerByProducer(std::string const& producerId);
    void reconcile();
    void evaluateTalk();
    void evaluateFeedPause();
    void restartVideo(std::string const& session);
    // Re-applies every consumer's gain from volume_ (after a volume or panel change). mu_ held.
    void applyGainsLocked();
    // TalkToMe's remote panel report for a command result. mu_ held.
    picojson::object panelReportLocked() const;
    void applyControl();
    bool check(int status, std::string const& what, std::string const& error);
    void waitFor(int ms);

    BridgeContext& ctx_;
    mutable std::mutex mu_;
    std::condition_variable cv_;
    TtmPort config_;
    std::shared_ptr<MediaPort> media_;
    std::atomic<bool> running_{false};
    std::thread thread_;
    std::thread sse_;
    std::atomic<bool> sseStop_{false};

    // Control state (mu_).
    std::string sessionId_;
    std::uint64_t generation_ = 0;
    bool sessionLost_ = false;
    std::string lostReason_;
    std::string state_ = "idle";
    std::string error_;
    std::string producerId_;
    SendTransport send_;
    bool sendReady_ = false;
    std::deque<BridgeEvent> events_;
    std::deque<std::string> seenIds_;
    std::set<std::string> seenSet_;
    std::map<std::string, std::string> consumerByProducer_; // producer → consumer
    std::set<std::string> failedProducers_;
    // Per-talker volumes as TalkToMe's bridge client applies them (conference/feed/user, panel).
    VolumeBook volume_;
    std::map<std::string, ProducerInfo> sources_; // producer → who talks through it
    std::vector<std::string> addressedBy_;
    bool talking_ = false; // the server has us talking (resume + talk-state done)
    bool locked_ = false;
    bool open_ = false;
    RestTalk rest_ = RestTalk::Off;
    bool extPressed_ = false;
    bool extLatched_ = false;
    // The target of TalkToMe's external talk command, when it names one (else the trigger targets).
    std::vector<TalkTarget> extTargets_;
    bool voxActive_ = false;
    bool feedPaused_ = false; // a feed's producer paused for F11
    std::int64_t voxReleaseAtMs_ = 0;
    std::string talkSources_;
    std::uint64_t sessionsCreated_ = 0;
    int backoffMs_ = 1000;
    // Feed ports: the video sender (F5) and the channel it reads.
    std::shared_ptr<FeedVideo> video_;
    int videoChannel_ = 0;
    bool videoActive_ = false;
    bool videoDirty_ = false; // video source or "Allow Feed-Video" changed during the session
    void startVideo(std::string const& session, TtmPort const& config);
    // User ports: the video of the feeds they hear (F13).
    bool videoReturnSupported_ = false;            // the server's answer
    std::vector<ProducerInfo> videoProducers_;     // in the order in which they came
    std::map<std::string, std::int64_t> videoNextTryMs_; // producers that could not be consumed
    std::string videoProducerId_; // the consumed one, "" = none
    std::string videoConsumerId_;
};
} // namespace ttb
