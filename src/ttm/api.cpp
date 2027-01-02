#include "ttm/api.hpp"

#include "util/jsonutil.hpp"
#include "util/logging.hpp"
#include "util/net.hpp"
#include "util/sha1.hpp"

#include <cctype>
#include <cstdio>

namespace ttb
{
namespace
{
// The UDP sockets need an IPv4 literal; TalkToMe may announce its media address as a DNS name.
std::string mediaAddress(std::string const& announced)
{
    auto const ip = resolveIpv4(announced);
    if (ip.empty())
    {
        log::warn("talktome_media_address_unresolved", {{"address", announced}});
        return announced;
    }
    return ip;
}

std::string urlEncode(std::string const& text)
{
    std::string out;
    for (unsigned char c : text)
    {
        if (std::isalnum(c) != 0 || c == '-' || c == '_' || c == '.' || c == '~')
        {
            out.push_back(static_cast<char>(c));
        }
        else
        {
            char buf[4];
            std::snprintf(buf, sizeof(buf), "%%%02X", c);
            out += buf;
        }
    }
    return out;
}

template <typename T>
ApiResult<T> failed(HttpResult const& r)
{
    ApiResult<T> out;
    out.status = r.status;
    if (!r.error.empty())
    {
        out.error = r.error;
    }
    else
    {
        std::string err;
        auto const body = json::parse(r.body, &err);
        out.error = json::fieldString(body, "error", "HTTP " + std::to_string(r.status));
    }
    return out;
}

template <typename T>
ApiResult<T> success(HttpResult const& r, T value)
{
    ApiResult<T> out;
    out.status = r.status;
    out.value = std::move(value);
    return out;
}

picojson::value bodyOf(HttpResult const& r)
{
    std::string err;
    return json::parse(r.body, &err);
}

PortLevel parseLevel(picojson::value const& levels, std::string const& key)
{
    PortLevel out;
    if (auto const level = json::field(levels, key))
    {
        out.gainDb = json::fieldDouble(*level, "gainDb", 0);
        out.muted = json::fieldBool(*level, "muted", false);
    }
    return out;
}

TalkTarget parseTarget(picojson::value const& value)
{
    TalkTarget t;
    t.type = json::fieldString(value, "type");
    t.id = json::fieldInt(value, "id", 0);
    t.name = json::fieldString(value, "name");
    return t;
}

picojson::value targetsJson(std::vector<TalkTarget> const& targets)
{
    picojson::array list;
    for (auto const& t : targets)
    {
        picojson::object o;
        o["type"] = picojson::value(t.type);
        o["id"] = picojson::value(static_cast<double>(t.id));
        list.emplace_back(o);
    }
    return picojson::value(list);
}

std::uint32_t asU32(picojson::value const& value, std::string const& key)
{
    return static_cast<std::uint32_t>(json::fieldInt64(value, key, 0));
}
} // namespace

std::string TtmPort::sessionKey() const
{
    return kind + "|" + inputDevice + "|" + outputDevice;
}

int channelOfDevice(std::string const& deviceId, std::string const& direction)
{
    std::string const prefix = "mxl:";
    std::string const suffix = ":" + direction;
    if (deviceId.rfind(prefix, 0) != 0 || deviceId.size() <= prefix.size() + suffix.size()
        || deviceId.compare(deviceId.size() - suffix.size(), suffix.size(), suffix) != 0)
    {
        return 0;
    }
    auto const number = deviceId.substr(prefix.size(), deviceId.size() - prefix.size() - suffix.size());
    if (number.empty() || number.size() > 3 || number.find_first_not_of("0123456789") != std::string::npos)
    {
        return 0;
    }
    return std::stoi(number);
}

std::string videoSourceId(std::string const& bridgeId, int n)
{
    auto const digest = sha1(bridgeId + "/video/" + std::to_string(n));
    static char const hex[] = "0123456789abcdef";
    std::string out = "webcam:recv:";
    for (std::size_t i = 0; i < 8; ++i)
    {
        auto const b = static_cast<unsigned char>(digest[i]);
        out.push_back(hex[b >> 4]);
        out.push_back(hex[b & 15]);
    }
    return out;
}

TtmConfig parseTtmConfig(picojson::value const& value)
{
    TtmConfig c;
    c.revision = json::fieldString(value, "revision");
    if (auto const ports = json::field(value, "ports"); ports && ports->is<picojson::array>())
    {
        for (auto const& p : ports->get<picojson::array>())
        {
            TtmPort port;
            port.id = json::fieldString(p, "id");
            port.kind = json::fieldString(p, "kind");
            port.userId = json::fieldInt(p, "userId", 0);
            port.feedId = json::fieldInt(p, "feedId", 0);
            port.label = json::fieldString(p, "label");
            if (auto const in = json::field(p, "input"))
            {
                port.inputDevice = json::fieldString(*in, "deviceId");
                port.inputLeft = json::fieldInt(*in, "leftChannel", 1);
                port.inputRight = json::fieldInt(*in, "rightChannel", 2);
            }
            if (auto const out = json::field(p, "output"))
            {
                port.outputDevice = json::fieldString(*out, "deviceId");
                port.outputLeft = json::fieldInt(*out, "leftChannel", 1);
                port.outputRight = json::fieldInt(*out, "rightChannel", 2);
            }
            if (auto const trigger = json::field(p, "trigger"))
            {
                port.triggerMode = json::fieldString(*trigger, "mode", "external");
                port.thresholdDb = json::fieldDouble(*trigger, "thresholdDb", -45);
                if (auto const targets = json::field(*trigger, "targets"); targets && targets->is<picojson::array>())
                {
                    for (auto const& t : targets->get<picojson::array>())
                    {
                        port.targets.push_back(parseTarget(t));
                    }
                }
                else if (auto const target = json::field(*trigger, "target"))
                {
                    port.targets.push_back(parseTarget(*target));
                }
            }
            // TalkToMe sends the names separately (triggerTargets); the bridge shows them.
            if (auto const named = json::field(p, "triggerTargets"); named && named->is<picojson::array>())
            {
                for (auto& t : port.targets)
                {
                    for (auto const& n : named->get<picojson::array>())
                    {
                        if (json::fieldString(n, "type") == t.type && json::fieldInt(n, "id", 0) == t.id)
                        {
                            t.name = json::fieldString(n, "name");
                        }
                    }
                }
            }
            if (auto const levels = json::field(p, "audioLevels"))
            {
                port.inputLevel = parseLevel(*levels, "input");
                port.outputLevel = parseLevel(*levels, "output");
            }
            port.testToneHz = json::fieldInt(p, "testToneHz", 0);
            port.videoSource = json::fieldString(p, "videoSource");
            port.videoAllowed = json::fieldBool(p, "videoAllowed", false);
            if (json::fieldBool(p, "enabled", true) && !port.id.empty())
            {
                c.ports.push_back(port);
            }
        }
    }
    return c;
}

ProducerInfo parseProducer(picojson::value const& value)
{
    ProducerInfo p;
    p.producerId = json::fieldString(value, "producerId");
    p.peerId = json::fieldString(value, "peerId");
    p.speakerUserId = json::fieldInt(value, "speakerUserId", 0);
    p.speakerName = json::fieldString(value, "speakerName");
    p.speakerKind = json::fieldString(value, "speakerKind");
    p.retainOnly = json::fieldBool(value, "retainOnly", false);
    p.video = json::fieldString(value, "kind") == "video";
    if (auto const app = json::field(value, "appData"))
    {
        p.appType = json::fieldString(*app, "type");
        p.appId = json::fieldInt(*app, "id", 0);
    }
    return p;
}

ConsumerInfo parseConsumer(picojson::value const& value)
{
    ConsumerInfo c;
    c.id = json::fieldString(value, "id");
    c.producerId = json::fieldString(value, "producerId");
    if (auto const t = json::field(value, "transport"))
    {
        c.ip = mediaAddress(json::fieldString(*t, "ip"));
        c.port = json::fieldInt(*t, "port", 0);
    }
    if (auto const rtp = json::field(value, "rtpParameters"))
    {
        if (auto const codecs = json::field(*rtp, "codecs"); codecs && codecs->is<picojson::array>() && !codecs->get<picojson::array>().empty())
        {
            auto const& codec = codecs->get<picojson::array>().front();
            c.payloadType = json::fieldInt(codec, "payloadType", 0);
            c.channels = json::fieldInt(codec, "channels", 2);
            c.mimeType = json::fieldString(codec, "mimeType");
            for (auto const& other : codecs->get<picojson::array>())
            {
                auto const parameters = json::field(other, "parameters");
                if (json::fieldString(other, "mimeType") == "video/rtx" && parameters && json::fieldInt(*parameters, "apt", -1) == c.payloadType)
                {
                    c.rtxPayloadType = json::fieldInt(other, "payloadType", 0);
                }
            }
        }
        if (auto const enc = json::field(*rtp, "encodings"); enc && enc->is<picojson::array>() && !enc->get<picojson::array>().empty())
        {
            auto const& encoding = enc->get<picojson::array>().front();
            c.ssrc = asU32(encoding, "ssrc");
            if (auto const rtx = json::field(encoding, "rtx"))
            {
                c.rtxSsrc = asU32(*rtx, "ssrc");
            }
        }
        if (auto const extensions = json::field(*rtp, "headerExtensions"); extensions && extensions->is<picojson::array>())
        {
            for (auto const& extension : extensions->get<picojson::array>())
            {
                if (json::fieldString(extension, "uri") == "urn:3gpp:video-orientation")
                {
                    c.orientationId = json::fieldInt(extension, "id", 0);
                }
            }
        }
    }
    return c;
}

BridgeEvent parseEvent(std::string const& data)
{
    std::string err;
    auto const value = json::parse(data, &err);
    BridgeEvent e;
    e.id = json::fieldString(value, "id");
    e.event = json::fieldString(value, "event");
    if (auto const payload = json::field(value, "payload"))
    {
        e.payload = *payload;
    }
    return e;
}

std::vector<BridgeEvent> parseEvents(picojson::value const& value)
{
    std::vector<BridgeEvent> out;
    if (auto const events = json::field(value, "events"); events && events->is<picojson::array>())
    {
        for (auto const& item : events->get<picojson::array>())
        {
            BridgeEvent e;
            e.id = json::fieldString(item, "id");
            e.event = json::fieldString(item, "event");
            if (auto const payload = json::field(item, "payload"))
            {
                e.payload = *payload;
            }
            out.push_back(e);
        }
    }
    return out;
}

TtmApi::TtmApi(std::string baseUrl, std::string apiKey, HttpOptions options) : base_(std::move(baseUrl)), apiKey_(std::move(apiKey)), options_(std::move(options))
{
}

void TtmApi::setToken(std::string token)
{
    std::lock_guard const lock(mu_);
    token_ = std::move(token);
}

void TtmApi::setApiKey(std::string key)
{
    std::lock_guard const lock(mu_);
    apiKey_ = std::move(key);
}

bool TtmApi::hasApiKey() const
{
    std::lock_guard const lock(mu_);
    return !apiKey_.empty();
}

std::string TtmApi::token() const
{
    std::lock_guard const lock(mu_);
    return token_;
}

std::vector<std::string> TtmApi::authHeaders(bool useKey) const
{
    std::lock_guard const lock(mu_);
    auto const& secret = (useKey || token_.empty()) ? apiKey_ : token_;
    if (secret.empty())
    {
        return {};
    }
    return {"Authorization: Bearer " + secret, "x-api-key: " + secret};
}

HttpResult TtmApi::call(std::string const& method, std::string const& path, std::string const& body, bool useKey, bool keepTokenOn403)
{
    bool const usedToken = !useKey && !token().empty();
    auto result = httpRequest(options_, method, base_ + path, body, authHeaders(useKey));
    if ((result.status == 401 || (result.status == 403 && !keepTokenOn403)) && usedToken)
    {
        // The token is refused: forget it, the next announce uses the API key (F10).
        setToken({});
    }
    return result;
}

ApiResult<TtmApi::Announced> TtmApi::announce(std::string const& bridgeId, std::string const& name, std::string const& clientVersion,
    std::vector<InventoryChannel> const& channels)
{
    picojson::array devices;
    picojson::array videoSources;
    for (auto const& ch : channels)
    {
        auto const n = std::to_string(ch.number);
        auto const label = ch.label.empty() ? "MXL " + n : ch.label;
        for (std::string const direction : {"input", "output"})
        {
            picojson::object d;
            d["id"] = picojson::value("mxl:" + n + (direction == "input" ? ":in" : ":out"));
            d["name"] = picojson::value(label + (direction == "input" ? " (MXL to TalkToMe)" : " (TalkToMe to MXL)"));
            d["direction"] = picojson::value(direction);
            d["is_default"] = picojson::value(false);
            d["max_channels"] = picojson::value(2.0);
            d["supports_48k"] = picojson::value(true);
            picojson::object pair;
            pair["label"] = picojson::value(std::string("1/2"));
            pair["left_channel"] = picojson::value(1.0);
            pair["right_channel"] = picojson::value(2.0);
            d["channel_pairs"] = picojson::value(picojson::array{picojson::value(pair)});
            devices.emplace_back(d);
        }
        picojson::object v;
        v["id"] = picojson::value(ch.videoSourceId);
        v["name"] = picojson::value(label + " video (MXL)");
        videoSources.emplace_back(v);
    }
    picojson::object inventory;
    inventory["host"] = picojson::value(hostname());
    inventory["devices"] = picojson::value(devices);
    inventory["videoSources"] = picojson::value(videoSources);
    picojson::object body;
    body["bridgeId"] = picojson::value(bridgeId);
    body["name"] = picojson::value(name);
    body["platform"] = picojson::value(std::string("mxl-talktome-bridge"));
    body["clientVersion"] = picojson::value(clientVersion);
    body["inventory"] = picojson::value(inventory);
    // The token if we have one, else the key; a refused token falls back to the key once.
    auto r = call("POST", "/api/v1/bridge/announce", picojson::value(body).serialize());
    if ((r.status == 401 || r.status == 403) && hasApiKey())
    {
        r = call("POST", "/api/v1/bridge/announce", picojson::value(body).serialize(), true);
    }
    if (!r.ok())
    {
        return failed<Announced>(r);
    }
    auto const v = bodyOf(r);
    Announced a;
    a.token = json::fieldString(v, "bridgeToken");
    a.appVersion = json::fieldString(v, "appVersion");
    if (auto const cfg = json::field(v, "config"))
    {
        a.config = parseTtmConfig(*cfg);
    }
    if (!a.token.empty())
    {
        setToken(a.token);
    }
    return success(r, a);
}

ApiResult<TtmConfig> TtmApi::config(std::string const& bridgeId)
{
    auto const r = call("GET", "/api/v1/bridge/" + urlEncode(bridgeId) + "/config", "");
    return r.ok() ? success(r, parseTtmConfig(bodyOf(r))) : failed<TtmConfig>(r);
}

ApiResult<bool> TtmApi::status(std::string const& bridgeId, picojson::object const& ports)
{
    picojson::object body;
    body["ports"] = picojson::value(ports);
    auto const r = call("POST", "/api/v1/bridge/" + urlEncode(bridgeId) + "/status", picojson::value(body).serialize());
    return r.ok() ? success(r, true) : failed<bool>(r);
}

ApiResult<bool> TtmApi::disconnect(std::string const& bridgeId)
{
    auto const r = call("POST", "/api/v1/bridge/" + urlEncode(bridgeId) + "/disconnect", "{}");
    return r.ok() ? success(r, true) : failed<bool>(r);
}

ApiResult<std::string> TtmApi::health()
{
    auto const r = httpRequest(options_, "GET", base_ + "/api/v1/health", "", {});
    return r.ok() ? success(r, json::fieldString(bodyOf(r), "appVersion")) : failed<std::string>(r);
}

ApiResult<SessionInfo> TtmApi::createSession(std::string const& bridgeId, std::string const& portId, bool feedVideo)
{
    picojson::object body;
    body["bridgeId"] = picojson::value(bridgeId);
    body["portId"] = picojson::value(portId);
    if (feedVideo)
    {
        body["feedVideo"] = picojson::value(true);
    }
    auto const r = call("POST", "/api/v1/bridge/sessions", picojson::value(body).serialize());
    if (!r.ok())
    {
        return failed<SessionInfo>(r);
    }
    auto const v = bodyOf(r);
    SessionInfo info;
    info.id = json::fieldString(v, "sessionId");
    if (info.id.empty())
    {
        HttpResult bad = r;
        bad.status = 502;
        bad.error = "no sessionId in the answer";
        return failed<SessionInfo>(bad);
    }
    info.feedVideo = json::fieldBool(v, "feedVideo", false);
    if (auto const panel = json::field(v, "panelSettings"))
    {
        info.panelSettings = *panel;
    }
    if (auto const states = json::field(v, "targetAudioStates"); states && states->is<picojson::array>())
    {
        for (auto const& item : states->get<picojson::array>())
        {
            TargetAudio t;
            t.type = json::fieldString(item, "targetType");
            t.id = json::fieldInt(item, "targetId", 0);
            t.volume = json::fieldDouble(item, "volume", 1.0);
            t.muted = json::fieldBool(item, "muted", false);
            info.targetAudio.push_back(t);
        }
    }
    return success(r, info);
}

ApiResult<bool> TtmApi::deleteSession(std::string const& sessionId, std::string const& reason)
{
    picojson::object body;
    body["reason"] = picojson::value(reason);
    auto const r = call("DELETE", "/api/v1/bridge/sessions/" + urlEncode(sessionId), picojson::value(body).serialize());
    return r.ok() ? success(r, true) : failed<bool>(r);
}

ApiResult<bool> TtmApi::heartbeat(std::string const& sessionId, picojson::object const& body)
{
    auto const r = call("POST", "/api/v1/bridge/sessions/" + urlEncode(sessionId) + "/heartbeat", picojson::value(body).serialize());
    return r.ok() ? success(r, true) : failed<bool>(r);
}

ApiResult<std::vector<BridgeEvent>> TtmApi::pollEvents(std::string const& sessionId)
{
    auto const r = call("GET", "/api/v1/bridge/sessions/" + urlEncode(sessionId) + "/events", "");
    return r.ok() ? success(r, parseEvents(bodyOf(r))) : failed<std::vector<BridgeEvent>>(r);
}

HttpResult TtmApi::streamEvents(std::string const& sessionId, std::function<void(char const*, std::size_t)> const& onData, std::atomic<bool> const& stop,
    int firstByteTimeoutMs)
{
    auto result = httpStream(options_, base_ + "/api/v1/bridge/sessions/" + urlEncode(sessionId) + "/events/stream", authHeaders(false), onData, stop,
        firstByteTimeoutMs);
    if (result.status == 401 || result.status == 403)
    {
        setToken({});
    }
    return result;
}

ApiResult<std::vector<ProducerInfo>> TtmApi::activeProducers(std::string const& sessionId)
{
    auto const r = call("GET", "/api/v1/bridge/sessions/" + urlEncode(sessionId) + "/active-producers", "");
    if (!r.ok())
    {
        return failed<std::vector<ProducerInfo>>(r);
    }
    std::vector<ProducerInfo> out;
    if (auto const list = json::field(bodyOf(r), "producers"); list && list->is<picojson::array>())
    {
        for (auto const& p : list->get<picojson::array>())
        {
            out.push_back(parseProducer(p));
        }
    }
    return success(r, out);
}

ApiResult<SendTransport> TtmApi::plainSendTransport(std::string const& sessionId)
{
    auto const r = call("POST", "/api/v1/bridge/sessions/" + urlEncode(sessionId) + "/plain-send-transport", "{}");
    if (!r.ok())
    {
        return failed<SendTransport>(r);
    }
    auto const v = bodyOf(r);
    SendTransport t;
    t.ip = mediaAddress(json::fieldString(v, "ip"));
    t.port = json::fieldInt(v, "port", 0);
    t.payloadType = json::fieldInt(v, "payloadType", 100);
    t.ssrc = asU32(v, "ssrc");
    return success(r, t);
}

ApiResult<std::string> TtmApi::createProducer(std::string const& sessionId, int payloadType, std::uint32_t ssrc)
{
    picojson::object body;
    body["payloadType"] = picojson::value(static_cast<double>(payloadType));
    body["ssrc"] = picojson::value(static_cast<double>(ssrc));
    auto const r = call("POST", "/api/v1/bridge/sessions/" + urlEncode(sessionId) + "/producers", picojson::value(body).serialize());
    return r.ok() ? success(r, json::fieldString(bodyOf(r), "id")) : failed<std::string>(r);
}

ApiResult<bool> TtmApi::producerAction(std::string const& sessionId, std::string const& producerId, bool resume)
{
    auto const r = call("POST", "/api/v1/bridge/sessions/" + urlEncode(sessionId) + "/producers/" + urlEncode(producerId) + (resume ? "/resume" : "/pause"), "{}");
    return r.ok() ? success(r, true) : failed<bool>(r);
}

ApiResult<bool> TtmApi::talkState(std::string const& sessionId, bool talking, std::vector<TalkTarget> const& targets, bool locked)
{
    picojson::object body;
    body["talking"] = picojson::value(talking);
    body["targets"] = targetsJson(targets);
    body["lockActive"] = picojson::value(locked);
    auto const r = call("POST", "/api/v1/bridge/sessions/" + urlEncode(sessionId) + "/talk-state", picojson::value(body).serialize());
    return r.ok() ? success(r, true) : failed<bool>(r);
}

ApiResult<ConsumerInfo> TtmApi::createConsumer(std::string const& sessionId, std::string const& producerId)
{
    return consume(sessionId, producerId, false);
}

ApiResult<ConsumerInfo> TtmApi::createVideoConsumer(std::string const& sessionId, std::string const& producerId)
{
    return consume(sessionId, producerId, true);
}

ApiResult<ConsumerInfo> TtmApi::consume(std::string const& sessionId, std::string const& producerId, bool video)
{
    picojson::object body;
    body["producerId"] = picojson::value(producerId);
    body["rtpHandshake"] = picojson::value(true);
    auto const r = call("POST", "/api/v1/bridge/sessions/" + urlEncode(sessionId) + "/consumers", picojson::value(body).serialize(), false, video);
    return r.ok() ? success(r, parseConsumer(bodyOf(r))) : failed<ConsumerInfo>(r);
}

ApiResult<bool> TtmApi::resumeConsumer(std::string const& sessionId, std::string const& consumerId)
{
    auto const r = call("POST", "/api/v1/bridge/sessions/" + urlEncode(sessionId) + "/consumers/" + urlEncode(consumerId) + "/resume", "{}");
    return r.ok() ? success(r, true) : failed<bool>(r);
}

ApiResult<bool> TtmApi::deleteConsumer(std::string const& sessionId, std::string const& consumerId)
{
    auto const r = call("DELETE", "/api/v1/bridge/sessions/" + urlEncode(sessionId) + "/consumers/" + urlEncode(consumerId), "");
    return r.ok() ? success(r, true) : failed<bool>(r);
}

ApiResult<bool> TtmApi::commandResult(std::string const& sessionId, std::string const& commandId, bool ok, std::string const& reason,
    picojson::object const& extra)
{
    picojson::object body = extra;
    if (!commandId.empty())
    {
        body["commandId"] = picojson::value(commandId);
    }
    body["ok"] = picojson::value(ok);
    if (!reason.empty())
    {
        body["reason"] = picojson::value(reason);
    }
    auto const r = call("POST", "/api/v1/bridge/sessions/" + urlEncode(sessionId) + "/command-result", picojson::value(body).serialize());
    return r.ok() ? success(r, true) : failed<bool>(r);
}

ApiResult<SendTransport> TtmApi::videoSendTransport(std::string const& sessionId)
{
    auto const r = call("POST", "/api/v1/bridge/sessions/" + urlEncode(sessionId) + "/video-send-transport", "{}");
    if (!r.ok())
    {
        return failed<SendTransport>(r);
    }
    auto const v = bodyOf(r);
    SendTransport t;
    t.ip = mediaAddress(json::fieldString(v, "ip"));
    t.port = json::fieldInt(v, "port", 0);
    t.payloadType = json::fieldInt(v, "payloadType", 102);
    t.ssrc = asU32(v, "ssrc");
    return success(r, t);
}

ApiResult<std::string> TtmApi::createVideoProducer(std::string const& sessionId)
{
    auto const r = call("POST", "/api/v1/bridge/sessions/" + urlEncode(sessionId) + "/video-producer", "{}");
    return r.ok() ? success(r, json::fieldString(bodyOf(r), "id")) : failed<std::string>(r);
}

ApiResult<bool> TtmApi::resumeVideoProducer(std::string const& sessionId, std::string const& producerId)
{
    // Video producers start paused; the shared pause/resume route handles them too.
    return producerAction(sessionId, producerId, true);
}

ApiResult<bool> TtmApi::deleteVideo(std::string const& sessionId)
{
    auto const r = call("DELETE", "/api/v1/bridge/sessions/" + urlEncode(sessionId) + "/video", "");
    return r.ok() ? success(r, true) : failed<bool>(r);
}

ApiResult<bool> TtmApi::cutCamera(std::string const& user, std::string const& bus, int productionId)
{
    picojson::object body;
    body["user"] = picojson::value(user);
    body["bus"] = picojson::value(bus);
    if (productionId > 0)
    {
        body["productionId"] = picojson::value(static_cast<double>(productionId));
    }
    // The route needs no auth today; the key goes along so a future check still passes (F12).
    auto const r = call("POST", "/cut-camera", picojson::value(body).serialize(), true);
    return r.ok() ? success(r, true) : failed<bool>(r);
}

ApiResult<std::vector<NamedId>> TtmApi::productions()
{
    auto const r = call("GET", "/api/v1/companion/config", "", true);
    return r.ok() ? success(r, parseNamedIds(bodyOf(r), "productions")) : failed<std::vector<NamedId>>(r);
}

ApiResult<std::vector<NamedId>> TtmApi::users(int productionId)
{
    std::string const query = productionId > 0 ? "?productionId=" + std::to_string(productionId) : "";
    auto const r = call("GET", "/api/v1/companion/users" + query, "", true);
    return r.ok() ? success(r, parseNamedIds(bodyOf(r), "")) : failed<std::vector<NamedId>>(r);
}

std::vector<NamedId> parseNamedIds(picojson::value const& value, std::string const& key)
{
    std::vector<NamedId> out;
    auto const* list = &value;
    picojson::value inner;
    if (!key.empty())
    {
        auto const field = json::field(value, key);
        if (!field)
        {
            return out;
        }
        inner = *field;
        list = &inner;
    }
    if (!list->is<picojson::array>())
    {
        return out;
    }
    for (auto const& item : list->get<picojson::array>())
    {
        NamedId n;
        n.id = json::fieldInt(item, "id", 0);
        n.name = json::fieldString(item, "name");
        if (n.id > 0 && !n.name.empty())
        {
            out.push_back(n);
        }
    }
    return out;
}
} // namespace ttb
