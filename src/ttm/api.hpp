#pragma once

#include "ttm/http.hpp"

#include <picojson/picojson.h>

#include <atomic>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace ttb
{
// A talk target: a user or a conference (TalkToMe's {type, id}).
struct TalkTarget
{
    std::string type;
    int id = 0;
    std::string name;
    bool operator==(TalkTarget const& o) const { return type == o.type && id == o.id; }
};

struct PortLevel
{
    double gainDb = 0;
    bool muted = false;
};

// One port of GET /api/v1/bridge/:id/config, as TalkToMe builds it (buildBridgeRuntimeConfig).
struct TtmPort
{
    std::string id;   // "user-12" or "feed-3"
    std::string kind; // "user" or "feed"
    int userId = 0;
    int feedId = 0;
    std::string label;
    std::string inputDevice; // "mxl:<n>:in"
    int inputLeft = 1;
    int inputRight = 2;
    std::string outputDevice; // "mxl:<n>:out"; empty for feeds
    int outputLeft = 1;
    int outputRight = 2;
    std::string triggerMode; // "external", "audio-level", "always-on"
    std::vector<TalkTarget> targets;
    double thresholdDb = -45;
    PortLevel inputLevel;
    PortLevel outputLevel;
    int testToneHz = 0;
    std::string videoSource; // feed ports: the announced video source id, or ""
    bool videoAllowed = false;
    // The parts that need a new session when they change (devices, kind).
    [[nodiscard]] std::string sessionKey() const;
};

struct TtmConfig
{
    std::string revision;
    std::vector<TtmPort> ports;
};

struct SendTransport
{
    std::string ip;
    int port = 0;
    int payloadType = 100;
    std::uint32_t ssrc = 0;
};

struct ProducerInfo
{
    std::string producerId;
    std::string peerId;
    int speakerUserId = 0;
    std::string speakerName;
    std::string speakerKind;
    std::string appType; // appData.type: "talk", "conference", "user", "feed", …
    int appId = 0;       // appData.id (the conference, user or feed the talker talks into)
    bool retainOnly = false;
    bool video = false; // feed video (F13); servers before it send no kind: audio
};

struct ConsumerInfo
{
    std::string id;
    std::string producerId;
    std::string ip;
    int port = 0;
    int payloadType = 0;
    std::uint32_t ssrc = 0;
    int channels = 2;
    std::string mimeType; // "audio/opus", "video/VP8", "video/H264"
    // Video: packets that are sent again come with their own SSRC and payload type (RFC 4588), 0 = not.
    std::uint32_t rtxSsrc = 0;
    int rtxPayloadType = 0;
    int orientationId = 0; // the id of the video orientation header extension, 0 = not sent
};

struct BridgeEvent
{
    std::string id;
    std::string event;
    picojson::value payload;
};

// Per-target playout volume of the bridge user (TalkToMe's targetAudioStates).
struct TargetAudio
{
    std::string type;
    int id = 0;
    double volume = 1.0;
    bool muted = false;
};

struct SessionInfo
{
    std::string id;
    bool feedVideo = false; // the server gives this session the video of its feeds
    std::vector<TargetAudio> targetAudio;
    picojson::value panelSettings; // the bridge user's remote panel settings ({revision, storage})
};

struct InventoryChannel
{
    int number = 1;
    std::string label;
    std::string videoSourceId; // "webcam:recv:<16 hex>"
};

// The result of one call: `status` 0 = no answer; the parsed value on success.
template <typename T>
struct ApiResult
{
    int status = 0;
    std::string error;
    std::optional<T> value;
    [[nodiscard]] bool ok() const { return value.has_value(); }
};

struct NamedId
{
    int id = 0;
    std::string name;
};

// TalkToMe's Bridge API (SPECIFICATION.md §3). Thread-safe: ports call it from their own threads.
// Authentication: the per-bridge token once known, else the companion API key. A 401/403 with the
// token drops it, so the next announce uses the key again (F10).
class TtmApi
{
public:
    TtmApi(std::string baseUrl, std::string apiKey, HttpOptions options);

    void setToken(std::string token);
    [[nodiscard]] std::string token() const;
    void setApiKey(std::string key);
    [[nodiscard]] bool hasApiKey() const;
    [[nodiscard]] std::string const& baseUrl() const { return base_; }

    struct Announced
    {
        std::string token;
        std::string appVersion;
        TtmConfig config;
    };
    ApiResult<Announced> announce(std::string const& bridgeId, std::string const& name, std::string const& clientVersion,
        std::vector<InventoryChannel> const& channels);
    ApiResult<TtmConfig> config(std::string const& bridgeId);
    ApiResult<bool> status(std::string const& bridgeId, picojson::object const& ports);
    ApiResult<bool> disconnect(std::string const& bridgeId);
    // GET /api/v1/health: the server's appVersion ("" when it sends none).
    ApiResult<std::string> health();

    ApiResult<SessionInfo> createSession(std::string const& bridgeId, std::string const& portId, bool feedVideo = false);
    ApiResult<bool> deleteSession(std::string const& sessionId, std::string const& reason);
    ApiResult<bool> heartbeat(std::string const& sessionId, picojson::object const& body);
    ApiResult<std::vector<BridgeEvent>> pollEvents(std::string const& sessionId);
    // The event stream of a session; blocks until it ends (see httpStream).
    HttpResult streamEvents(std::string const& sessionId, std::function<void(char const*, std::size_t)> const& onData, std::atomic<bool> const& stop,
        int firstByteTimeoutMs);
    ApiResult<std::vector<ProducerInfo>> activeProducers(std::string const& sessionId);
    ApiResult<SendTransport> plainSendTransport(std::string const& sessionId);
    ApiResult<std::string> createProducer(std::string const& sessionId, int payloadType, std::uint32_t ssrc);
    ApiResult<bool> producerAction(std::string const& sessionId, std::string const& producerId, bool resume);
    ApiResult<bool> talkState(std::string const& sessionId, bool talking, std::vector<TalkTarget> const& targets, bool locked);
    ApiResult<ConsumerInfo> createConsumer(std::string const& sessionId, std::string const& producerId);
    // The same for feed video. A 403 says that the bridge user may not see it, not that the token is wrong.
    ApiResult<ConsumerInfo> createVideoConsumer(std::string const& sessionId, std::string const& producerId);
    ApiResult<bool> resumeConsumer(std::string const& sessionId, std::string const& consumerId);
    ApiResult<bool> deleteConsumer(std::string const& sessionId, std::string const& consumerId);
    // `extra` adds fields to the result (volume, muted, report).
    ApiResult<bool> commandResult(std::string const& sessionId, std::string const& commandId, bool ok, std::string const& reason,
        picojson::object const& extra = {});
    ApiResult<SendTransport> videoSendTransport(std::string const& sessionId);
    ApiResult<std::string> createVideoProducer(std::string const& sessionId);
    ApiResult<bool> deleteVideo(std::string const& sessionId);
    ApiResult<bool> resumeVideoProducer(std::string const& sessionId, std::string const& producerId);

    // POST /cut-camera (F12). `user` "" clears the bus. The returned status tells refused calls
    // apart (404 unknown user or production, 400 user not in the production).
    ApiResult<bool> cutCamera(std::string const& user, std::string const& bus, int productionId);

    // TalkToMe's companion API (needs the companion API key; the bridge token is not enough).
    // Productions: empty when TalkToMe runs a single production. Users: the login names TalkToMe
    // accepts for tally, only the members of `productionId` (0 = TalkToMe's choice, the primary).
    ApiResult<std::vector<NamedId>> productions();
    ApiResult<std::vector<NamedId>> users(int productionId);

private:
    HttpResult call(std::string const& method, std::string const& path, std::string const& body, bool useKey = false, bool keepTokenOn403 = false);
    ApiResult<ConsumerInfo> consume(std::string const& sessionId, std::string const& producerId, bool video);
    std::vector<std::string> authHeaders(bool useKey) const;

    std::string base_;
    std::string apiKey_;
    HttpOptions options_;
    mutable std::mutex mu_;
    std::string token_;
};

// Parsing helpers (exposed for tests).
// [{id, name}, …] from an array, or from the array under `key` of an object.
std::vector<NamedId> parseNamedIds(picojson::value const& value, std::string const& key);
TtmConfig parseTtmConfig(picojson::value const& value);
ProducerInfo parseProducer(picojson::value const& value);
ConsumerInfo parseConsumer(picojson::value const& value);
std::vector<BridgeEvent> parseEvents(picojson::value const& value);
BridgeEvent parseEvent(std::string const& data);
// "mxl:3:in" → 3; 0 when the id is not one of ours or `direction` does not match.
int channelOfDevice(std::string const& deviceId, std::string const& direction);
// The video source id announced for channel `n` of bridge `bridgeId`: TalkToMe accepts only
// ids like "webcam:recv:<16 hex>", so the 16 hex digits are a hash of both.
std::string videoSourceId(std::string const& bridgeId, int n);
} // namespace ttb
