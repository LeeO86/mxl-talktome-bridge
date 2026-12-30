#include "config/config.hpp"

#include "util/jsonutil.hpp"
#include "util/logging.hpp"
#include "util/net.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <fstream>
#include <sstream>
#include <tuple>

extern char** environ;

namespace ttb
{
namespace
{
std::string get(EnvLookup const& env, std::string const& key, std::string const& fallback = {})
{
    auto const it = env.find(key);
    return it == env.end() || it->second.empty() ? fallback : it->second;
}

std::string lower(std::string text)
{
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

std::string trim(std::string const& text)
{
    auto const b = text.find_first_not_of(" \t\r\n");
    if (b == std::string::npos)
    {
        return {};
    }
    auto const e = text.find_last_not_of(" \t\r\n");
    return text.substr(b, e - b + 1);
}

// An integer setting in [lo, hi]; a bad value is reported and the fallback kept.
int intVar(EnvLookup const& env, std::string const& key, int fallback, int lo, int hi, ConfigError& error)
{
    auto const text = get(env, key);
    if (text.empty())
    {
        return fallback;
    }
    try
    {
        std::size_t used = 0;
        long const value = std::stol(text, &used);
        if (used == text.size() && value >= lo && value <= hi)
        {
            return static_cast<int>(value);
        }
    }
    catch (...)
    {
    }
    error.messages.push_back(key + ": must be an integer from " + std::to_string(lo) + " to " + std::to_string(hi) + " (got \"" + text + "\")");
    return fallback;
}

bool boolVar(EnvLookup const& env, std::string const& key, bool fallback, ConfigError& error)
{
    auto const text = lower(get(env, key));
    if (text.empty())
    {
        return fallback;
    }
    if (text == "true" || text == "1" || text == "yes" || text == "on")
    {
        return true;
    }
    if (text == "false" || text == "0" || text == "no" || text == "off")
    {
        return false;
    }
    error.messages.push_back(key + ": must be true or false (got \"" + text + "\")");
    return fallback;
}

// MXL_HISTORY_DURATION: milliseconds, or a number with ms/s.
std::int64_t durationNs(EnvLookup const& env, std::string const& key, std::int64_t fallback, ConfigError& error)
{
    auto const text = lower(get(env, key));
    if (text.empty())
    {
        return fallback;
    }
    try
    {
        std::size_t used = 0;
        double const value = std::stod(text, &used);
        auto const unit = trim(text.substr(used));
        double scale = 1e6; // ms
        if (unit == "s")
        {
            scale = 1e9;
        }
        else if (!unit.empty() && unit != "ms")
        {
            throw std::invalid_argument(unit);
        }
        if (value > 0)
        {
            return static_cast<std::int64_t>(value * scale);
        }
    }
    catch (...)
    {
    }
    error.messages.push_back(key + ": must be a positive duration in ms (or with an s suffix) (got \"" + text + "\")");
    return fallback;
}

// MXL_HISTORY_DURATION and its second name MXL_HISTORY_DURATION_NS (whole nanoseconds).
std::int64_t historyNs(EnvLookup const& env, std::int64_t fallback, ConfigError& error)
{
    auto const older = durationNs(env, "MXL_HISTORY_DURATION", fallback, error);
    auto const text = trim(get(env, "MXL_HISTORY_DURATION_NS"));
    if (text.empty())
    {
        return older;
    }
    std::int64_t value = 0;
    auto const [end, code] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (code != std::errc{} || end != text.data() + text.size() || value <= 0)
    {
        error.messages.push_back("MXL_HISTORY_DURATION_NS: must be a positive whole number of nanoseconds (got \"" + text + "\")");
        return older;
    }
    if (!get(env, "MXL_HISTORY_DURATION").empty() && value != older)
    {
        error.messages.push_back("MXL_HISTORY_DURATION_NS and MXL_HISTORY_DURATION are the same setting and differ");
    }
    return value;
}

// CONFIG_DIR and its second name STATE_DIR.
std::string stateDir(EnvLookup const& env, std::string const& fallback, ConfigError& error)
{
    auto const path = [&env](std::string const& key) {
        auto text = get(env, key);
        while (text.size() > 1 && text.back() == '/')
        {
            text.pop_back();
        }
        return text;
    };
    auto const older = path("CONFIG_DIR");
    auto const standard = path("STATE_DIR");
    if (!older.empty() && !standard.empty() && older != standard)
    {
        error.messages.push_back("STATE_DIR and CONFIG_DIR are the same setting and differ");
    }
    return !older.empty() ? older : (!standard.empty() ? standard : fallback);
}

// VIDEO_RETURN_CHANNELS: "all", "none", or numbers and ranges: "1,3-4".
std::set<int> channelList(EnvLookup const& env, std::string const& key, int channels, ConfigError& error)
{
    std::set<int> out;
    auto const text = lower(trim(get(env, key)));
    if (text.empty() || text == "none")
    {
        return out;
    }
    std::stringstream parts(text == "all" ? "1-" + std::to_string(channels) : text);
    for (std::string part; std::getline(parts, part, ',');)
    {
        part = trim(part);
        int first = 0;
        int last = 0;
        auto const* const end = part.data() + part.size();
        auto read = std::from_chars(part.data(), end, first);
        last = first;
        if (read.ec == std::errc{} && read.ptr != end && *read.ptr == '-')
        {
            read = std::from_chars(read.ptr + 1, end, last);
        }
        if (part.empty() || read.ec != std::errc{} || read.ptr != end || first < 1 || last < first || last > channels)
        {
            error.messages.push_back(key + ": must be all, none, or channel numbers from 1 to " + std::to_string(channels) + " like 1,3-4 (got \"" + get(env, key) + "\")");
            return {};
        }
        for (int n = first; n <= last; ++n)
        {
            out.insert(n);
        }
    }
    return out;
}

std::string readSecretFile(std::string const& path, ConfigError& error)
{
    std::ifstream in(path);
    if (!in)
    {
        error.messages.push_back("TALKTOME_API_KEY_FILE: cannot read " + path);
        return {};
    }
    std::stringstream buffer;
    buffer << in.rdbuf();
    return trim(buffer.str());
}
} // namespace

std::string ConfigError::text() const
{
    std::string out;
    for (auto const& message : messages)
    {
        out += (out.empty() ? "" : "; ") + message;
    }
    return out;
}

EnvLookup processEnv()
{
    EnvLookup env;
    for (char** p = environ; p != nullptr && *p != nullptr; ++p)
    {
        std::string const entry(*p);
        auto const eq = entry.find('=');
        if (eq != std::string::npos)
        {
            env[entry.substr(0, eq)] = entry.substr(eq + 1);
        }
    }
    return env;
}

char const* toName(EventsMode mode)
{
    switch (mode)
    {
    case EventsMode::Sse:
        return "sse";
    case EventsMode::Poll:
        return "poll";
    case EventsMode::Auto:
        break;
    }
    return "auto";
}

char const* toName(NoInputMode mode)
{
    return mode == NoInputMode::Pause ? "pause" : "silence";
}

std::vector<VideoFormat> videoReturnFormats()
{
    std::vector<VideoFormat> out;
    for (auto const& [width, height] : {std::pair{1280, 720}, std::pair{1920, 1080}})
    {
        for (auto const& rate : knownRates())
        {
            VideoFormat f;
            f.width = width;
            f.height = height;
            f.rate = rate;
            out.push_back(f);
        }
    }
    return out;
}

EnvConfig parseEnv(EnvLookup const& env, ConfigError& error)
{
    EnvConfig c;
    c.webPort = intVar(env, "WEB_PORT", c.webPort, 1, 65535, error);
    c.nmosPort = intVar(env, "NMOS_PORT", c.nmosPort, 1, 65534, error);
    c.nmosHostAddress = get(env, "NMOS_HOST_ADDRESS");
    if (!c.nmosHostAddress.empty() && !isAnnounceIpv4(c.nmosHostAddress))
    {
        error.messages.push_back("NMOS_HOST_ADDRESS: must be an IPv4 address that can be announced (got \"" + c.nmosHostAddress + "\")");
    }
    if (c.nmosHostAddress.empty())
    {
        c.nmosHostAddress = primaryIpv4();
    }
    c.nmosLabel = get(env, "NMOS_LABEL");
    c.nmosSeed = get(env, "NMOS_SEED", hostname() + "-talktome-bridge");
    c.nmosTags = get(env, "NMOS_TAGS", "{}");
    {
        std::string err;
        auto const tags = json::parse(c.nmosTags, &err);
        if (!err.empty() || !json::isObject(tags))
        {
            error.messages.push_back("NMOS_TAGS: must be a JSON object of tag name to string array");
        }
    }
    c.nmosRegistryAddress = get(env, "NMOS_REGISTRY_ADDRESS");
    c.nmosRegistryPort = intVar(env, "NMOS_REGISTRY_PORT", 0, 0, 65535, error);
    c.nmosQueryAddress = get(env, "NMOS_QUERY_ADDRESS", c.nmosRegistryAddress);
    c.nmosQueryPort = intVar(env, "NMOS_QUERY_PORT", c.nmosRegistryPort == 0 ? 0 : c.nmosRegistryPort + 1, 0, 65535, error);
    c.nmosDnsSd = boolVar(env, "NMOS_DNS_SD", false, error);

    c.mxlDomainScanPath = get(env, "MXL_DOMAIN_SCAN_PATH", c.mxlDomainScanPath);
    c.mxlOutputDomainId = get(env, "MXL_OUTPUT_DOMAIN_ID");
    c.mxlOutputDomainDir = get(env, "MXL_OUTPUT_DOMAIN_DIR");
    c.mxlHistoryNs = historyNs(env, c.mxlHistoryNs, error);
    c.mxlCleanupOnExit = boolVar(env, "MXL_CLEANUP_ON_EXIT", false, error);
    c.shutdownTimeoutS = intVar(env, "SHUTDOWN_TIMEOUT_S", c.shutdownTimeoutS, 1, 600, error);

    c.tslEnable = boolVar(env, "TSL_ENABLE", false, error);
    c.tslUdpPort = intVar(env, "TSL_UDP_PORT", c.tslUdpPort, 1, 65535, error);
    c.tslTcpPort = intVar(env, "TSL_TCP_PORT", c.tslTcpPort, 1, 65535, error);

    c.configDir = stateDir(env, c.configDir, error);
    if (auto const level = lower(trim(get(env, "LOG_LEVEL"))); !level.empty())
    {
        c.logLevel = level;
    }
    if (!log::isLevel(c.logLevel))
    {
        error.messages.push_back("LOG_LEVEL: must be error, warn, info or debug (got \"" + c.logLevel + "\")");
    }

    c.talktomeUrl = get(env, "TALKTOME_URL");
    while (!c.talktomeUrl.empty() && c.talktomeUrl.back() == '/')
    {
        c.talktomeUrl.pop_back();
    }
    if (!c.talktomeUrl.empty() && c.talktomeUrl.rfind("http://", 0) != 0 && c.talktomeUrl.rfind("https://", 0) != 0)
    {
        error.messages.push_back("TALKTOME_URL: must start with http:// or https://");
    }
    auto const keyFile = get(env, "TALKTOME_API_KEY_FILE");
    c.talktomeApiKey = keyFile.empty() ? trim(get(env, "TALKTOME_API_KEY")) : readSecretFile(keyFile, error);
    c.talktomeCaFile = get(env, "TALKTOME_CA_FILE");
    c.talktomeTlsVerify = boolVar(env, "TALKTOME_TLS_VERIFY", true, error);
    auto const events = lower(get(env, "TALKTOME_EVENTS", "auto"));
    if (events == "auto")
    {
        c.eventsMode = EventsMode::Auto;
    }
    else if (events == "sse")
    {
        c.eventsMode = EventsMode::Sse;
    }
    else if (events == "poll")
    {
        c.eventsMode = EventsMode::Poll;
    }
    else
    {
        error.messages.push_back("TALKTOME_EVENTS: must be auto, sse or poll (got \"" + events + "\")");
    }
    c.pollMs = intVar(env, "TALKTOME_POLL_MS", c.pollMs, 50, 5000, error);
    c.rtpPortMin = intVar(env, "RTP_PORT_MIN", c.rtpPortMin, 1024, 65535, error);
    c.rtpPortMax = intVar(env, "RTP_PORT_MAX", c.rtpPortMax, 1024, 65535, error);
    if (c.rtpPortMax < c.rtpPortMin)
    {
        error.messages.push_back("RTP_PORT_MAX: must not be below RTP_PORT_MIN");
    }
    c.bridgeName = get(env, "BRIDGE_NAME", c.nmosLabel.empty() ? "mxl-talktome-bridge" : c.nmosLabel);

    c.channels = intVar(env, "CHANNELS", c.channels, 1, 64, error);
    c.opusFrameMs = intVar(env, "OPUS_FRAME_MS", c.opusFrameMs, 10, 20, error);
    if (c.opusFrameMs != 10 && c.opusFrameMs != 20)
    {
        error.messages.push_back("OPUS_FRAME_MS: must be 10 or 20");
        c.opusFrameMs = 20;
    }
    c.opusBitrate = intVar(env, "OPUS_BITRATE", c.opusBitrate, 16000, 510000, error);
    c.talkReadOffsetMs = intVar(env, "TALK_READ_OFFSET_MS", c.talkReadOffsetMs, 10, 500, error);
    c.videoEncoder = lower(get(env, "VIDEO_ENCODER", c.videoEncoder));
    if (c.videoEncoder != "auto" && c.videoEncoder != "nvenc" && c.videoEncoder != "cpu")
    {
        error.messages.push_back("VIDEO_ENCODER: must be auto, nvenc or cpu");
    }
    c.videoBitrateKbps = intVar(env, "VIDEO_BITRATE_KBPS", c.videoBitrateKbps, 300, 8000, error);

    c.videoReturnChannels = channelList(env, "VIDEO_RETURN_CHANNELS", c.channels, error);
    auto const format = lower(trim(get(env, "VIDEO_RETURN_FORMAT", "1080p50")));
    std::string formats;
    bool knownFormat = false;
    for (auto const& f : videoReturnFormats())
    {
        formats += (formats.empty() ? "" : ", ") + f.label();
        if (f.label() == format)
        {
            c.videoReturnFormat = f;
            knownFormat = true;
        }
    }
    if (!knownFormat)
    {
        error.messages.push_back("VIDEO_RETURN_FORMAT: must be one of " + formats + " (got \"" + format + "\")");
    }

    // Unique ports: web, NMOS (+1 for its WebSocket), and TSL when on.
    std::map<int, std::string> tcp{{c.webPort, "WEB_PORT"}};
    auto addTcp = [&](int port, std::string const& name) {
        auto const [it, inserted] = tcp.emplace(port, name);
        if (!inserted)
        {
            error.messages.push_back(name + ": port " + std::to_string(port) + " is also " + it->second);
        }
    };
    addTcp(c.nmosPort, "NMOS_PORT");
    addTcp(c.nmosPort + 1, "NMOS_PORT + 1 (WebSocket)");
    if (c.tslEnable)
    {
        addTcp(c.tslTcpPort, "TSL_TCP_PORT");
        if (c.tslUdpPort >= c.rtpPortMin && c.tslUdpPort <= c.rtpPortMax)
        {
            error.messages.push_back("TSL_UDP_PORT: inside the RTP receive port pool");
        }
    }
    return c;
}

std::string environmentJson(EnvLookup const& env, EnvConfig const& c)
{
    auto const b = [](bool v) { return std::string(v ? "true" : "false"); };
    auto const i = [](long long v) { return std::to_string(v); };
    std::string videoReturns;
    for (int const n : c.videoReturnChannels)
    {
        videoReturns += (videoReturns.empty() ? "" : ",") + std::to_string(n);
    }
    // name, effective value, secret
    std::vector<std::tuple<std::string, std::string, bool>> const rows{
        {"WEB_PORT", i(c.webPort), false},
        {"NMOS_PORT", i(c.nmosPort), false},
        {"NMOS_HOST_ADDRESS", c.nmosHostAddress, false},
        {"NMOS_SEED", c.nmosSeed, false},
        {"NMOS_LABEL", c.nmosLabel, false},
        {"NMOS_TAGS", c.nmosTags, false},
        {"NMOS_REGISTRY_ADDRESS", c.nmosRegistryAddress, false},
        {"NMOS_REGISTRY_PORT", i(c.nmosRegistryPort), false},
        {"NMOS_QUERY_ADDRESS", c.nmosQueryAddress, false},
        {"NMOS_QUERY_PORT", i(c.nmosQueryPort), false},
        {"NMOS_DNS_SD", b(c.nmosDnsSd), false},
        {"MXL_DOMAIN_SCAN_PATH", c.mxlDomainScanPath, false},
        {"MXL_OUTPUT_DOMAIN_ID", c.mxlOutputDomainId, false},
        {"MXL_OUTPUT_DOMAIN_DIR", c.mxlOutputDomainDir, false},
        {"MXL_HISTORY_DURATION", i(c.mxlHistoryNs / 1'000'000) + " ms", false},
        {"MXL_CLEANUP_ON_EXIT", b(c.mxlCleanupOnExit), false},
        {"SHUTDOWN_TIMEOUT_S", i(c.shutdownTimeoutS), false},
        {"TSL_ENABLE", b(c.tslEnable), false},
        {"TSL_UDP_PORT", i(c.tslUdpPort), false},
        {"TSL_TCP_PORT", i(c.tslTcpPort), false},
        {"CONFIG_DIR", c.configDir, false},
        {"LOG_LEVEL", c.logLevel, false},
        {"TALKTOME_URL", c.talktomeUrl, false},
        {"TALKTOME_API_KEY", c.talktomeApiKey.empty() ? "" : "(set)", true},
        {"TALKTOME_API_KEY_FILE", get(env, "TALKTOME_API_KEY_FILE"), false},
        {"TALKTOME_CA_FILE", c.talktomeCaFile, false},
        {"TALKTOME_TLS_VERIFY", b(c.talktomeTlsVerify), false},
        {"HTTPS_PROXY", get(env, "HTTPS_PROXY", get(env, "https_proxy")), false},
        {"HTTP_PROXY", get(env, "HTTP_PROXY", get(env, "http_proxy")), false},
        {"NO_PROXY", get(env, "NO_PROXY", get(env, "no_proxy")), false},
        {"TALKTOME_EVENTS", toName(c.eventsMode), false},
        {"TALKTOME_POLL_MS", i(c.pollMs), false},
        {"RTP_PORT_MIN", i(c.rtpPortMin), false},
        {"RTP_PORT_MAX", i(c.rtpPortMax), false},
        {"BRIDGE_NAME", c.bridgeName, false},
        {"CHANNELS", i(c.channels), false},
        {"OPUS_FRAME_MS", i(c.opusFrameMs), false},
        {"OPUS_BITRATE", i(c.opusBitrate), false},
        {"TALK_READ_OFFSET_MS", i(c.talkReadOffsetMs), false},
        {"VIDEO_ENCODER", c.videoEncoder, false},
        {"VIDEO_BITRATE_KBPS", i(c.videoBitrateKbps), false},
        {"VIDEO_RETURN_CHANNELS", videoReturns.empty() ? "none" : videoReturns, false},
        {"VIDEO_RETURN_FORMAT", c.videoReturnFormat.label(), false},
    };
    // Settings that can also come from another variable.
    std::map<std::string, std::string> const otherName{
        {"TALKTOME_API_KEY", "TALKTOME_API_KEY_FILE"}, {"MXL_HISTORY_DURATION", "MXL_HISTORY_DURATION_NS"}, {"CONFIG_DIR", "STATE_DIR"}};
    picojson::array list;
    for (auto const& [name, value, secret] : rows)
    {
        picojson::object o;
        o["name"] = picojson::value(name);
        o["value"] = picojson::value(value);
        auto const other = otherName.find(name);
        bool const fromEnv = !get(env, name).empty() || (other != otherName.end() && !get(env, other->second).empty());
        o["origin"] = picojson::value(std::string(fromEnv ? "env" : "default"));
        o["secret"] = picojson::value(secret);
        list.emplace_back(o);
    }
    return picojson::value(list).serialize();
}

void normalizeChannels(BridgeSettings& settings, int channels)
{
    std::vector<ChannelSettings> out;
    for (int n = 1; n <= channels; ++n)
    {
        auto const it = std::find_if(settings.channels.begin(), settings.channels.end(), [n](ChannelSettings const& c) { return c.number == n; });
        ChannelSettings channel = it == settings.channels.end() ? ChannelSettings{} : *it;
        channel.number = n;
        out.push_back(channel);
    }
    settings.channels = std::move(out);
}

std::string channelName(ChannelSettings const& channel)
{
    auto const label = trim(channel.label);
    return label.empty() ? "Channel " + std::to_string(channel.number) : label;
}

std::vector<std::string> duplicateNames(BridgeSettings const& settings)
{
    std::map<std::string, std::vector<int>> byName;
    for (auto const& c : settings.channels)
    {
        byName[channelName(c)].push_back(c.number);
    }
    std::vector<std::string> out;
    for (auto const& [name, numbers] : byName)
    {
        if (numbers.size() < 2)
        {
            continue;
        }
        std::string list;
        for (int const n : numbers)
        {
            list += (list.empty() ? "" : ", ") + std::to_string(n);
        }
        out.push_back(list + ": " + name);
    }
    return out;
}

void warnDuplicateNames(BridgeSettings const& settings)
{
    for (auto const& names : duplicateNames(settings))
    {
        log::warn("channel_name_duplicate", {{"channels", names}, {"detail", "give each channel its own label: their NMOS labels and group hints are the same"}});
    }
}

std::string labelError(BridgeSettings const& before, BridgeSettings const& after, bool duplicates)
{
    constexpr std::size_t kMaxLabelBytes = 256;
    for (auto const& c : after.channels)
    {
        bool const unchanged = std::any_of(before.channels.begin(), before.channels.end(),
            [&c](ChannelSettings const& b) { return b.number == c.number && channelName(b) == channelName(c); });
        if (unchanged)
        {
            continue;
        }
        if (c.label.size() > kMaxLabelBytes)
        {
            return "channel " + std::to_string(c.number) + ": the label is longer than " + std::to_string(kMaxLabelBytes) + " bytes";
        }
        for (auto const& other : after.channels)
        {
            if (!duplicates && other.number != c.number && channelName(other) == channelName(c))
            {
                return "channel " + std::to_string(c.number) + ": channel " + std::to_string(other.number) + " already has the name \"" + channelName(c) + "\"";
            }
        }
    }
    return {};
}

BridgeSettings parseSettings(std::string const& text, int channels, ConfigError& error)
{
    BridgeSettings s;
    if (!text.empty())
    {
        std::string err;
        auto const root = json::parse(text, &err);
        if (!err.empty() || !json::isObject(root))
        {
            error.messages.push_back("bridge.json: not a JSON object" + (err.empty() ? std::string() : " (" + err + ")"));
        }
        else
        {
            s.bridgeId = json::fieldString(root, "bridge_id");
            s.excludeOwnPorts = json::fieldBool(root, "exclude_own_ports", false);
            if (auto const list = json::field(root, "channels"); list && list->is<picojson::array>())
            {
                for (auto const& item : list->get<picojson::array>())
                {
                    ChannelSettings c;
                    c.number = json::fieldInt(item, "number", 0);
                    c.label = json::fieldString(item, "label");
                    auto picks = json::fieldIntList(item, "audio_channels");
                    if (!picks.empty())
                    {
                        c.audioChannels = picks;
                    }
                    auto const mode = json::fieldString(item, "no_input", "silence");
                    c.noInput = mode == "pause" ? NoInputMode::Pause : NoInputMode::Silence;
                    c.audioDomainId = json::fieldString(item, "audio_domain_id");
                    c.audioFlowId = json::fieldString(item, "audio_flow_id");
                    c.videoDomainId = json::fieldString(item, "video_domain_id");
                    c.videoFlowId = json::fieldString(item, "video_flow_id");
                    c.audioSenderId = json::fieldString(item, "audio_sender_id");
                    c.videoSenderId = json::fieldString(item, "video_sender_id");
                    c.returnEnabled = json::fieldBool(item, "return_enabled", true);
                    c.videoReturnEnabled = json::fieldBool(item, "video_return_enabled", true);
                    c.videoReturnFeedId = json::fieldInt(item, "video_return_feed_id", 0);
                    if (c.number < 1)
                    {
                        error.messages.push_back("bridge.json: channels[].number must be 1 or more");
                        continue;
                    }
                    if (c.audioChannels.size() > 2 || std::any_of(c.audioChannels.begin(), c.audioChannels.end(), [](int v) { return v < 1 || v > 64; }))
                    {
                        error.messages.push_back("bridge.json: channel " + std::to_string(c.number) + " audio_channels must be one or two indices from 1 to 64");
                        c.audioChannels = {1, 2};
                    }
                    if (c.videoReturnFeedId < 0)
                    {
                        error.messages.push_back("bridge.json: channel " + std::to_string(c.number) + " video_return_feed_id must be 0 (the first feed) or a feed id");
                        c.videoReturnFeedId = 0;
                    }
                    if (mode != "pause" && mode != "silence")
                    {
                        error.messages.push_back("bridge.json: channel " + std::to_string(c.number) + " no_input must be silence or pause");
                    }
                    s.channels.push_back(c);
                }
            }
            if (auto const tally = json::field(root, "tally"); tally && json::isObject(*tally))
            {
                s.tallyProductionId = json::fieldInt(*tally, "production_id", 0);
                if (auto const maps = json::field(*tally, "mappings"); maps && maps->is<picojson::array>())
                {
                    for (auto const& item : maps->get<picojson::array>())
                    {
                        TallyMapping m;
                        m.index = json::fieldInt(item, "index", -1);
                        m.user = trim(json::fieldString(item, "user"));
                        if (m.index < 0 || m.index > 65534 || m.user.empty())
                        {
                            error.messages.push_back("bridge.json: tally mappings need an index from 0 to 65534 and a user login name");
                            continue;
                        }
                        s.tally.push_back(m);
                    }
                }
                if (s.tallyProductionId < 0)
                {
                    error.messages.push_back("bridge.json: tally.production_id must be 0 (primary) or a production id");
                    s.tallyProductionId = 0;
                }
            }
        }
    }
    normalizeChannels(s, channels);
    return s;
}

std::string settingsJson(BridgeSettings const& s)
{
    picojson::object root;
    root["bridge_id"] = picojson::value(s.bridgeId);
    root["exclude_own_ports"] = picojson::value(s.excludeOwnPorts);
    picojson::array channels;
    for (auto const& c : s.channels)
    {
        picojson::object o;
        o["number"] = picojson::value(static_cast<double>(c.number));
        o["label"] = picojson::value(c.label);
        o["audio_channels"] = json::intList(c.audioChannels);
        o["no_input"] = picojson::value(std::string(toName(c.noInput)));
        o["audio_domain_id"] = picojson::value(c.audioDomainId);
        o["audio_flow_id"] = picojson::value(c.audioFlowId);
        o["video_domain_id"] = picojson::value(c.videoDomainId);
        o["video_flow_id"] = picojson::value(c.videoFlowId);
        o["audio_sender_id"] = picojson::value(c.audioSenderId);
        o["video_sender_id"] = picojson::value(c.videoSenderId);
        o["return_enabled"] = picojson::value(c.returnEnabled);
        o["video_return_enabled"] = picojson::value(c.videoReturnEnabled);
        o["video_return_feed_id"] = picojson::value(static_cast<double>(c.videoReturnFeedId));
        channels.emplace_back(o);
    }
    root["channels"] = picojson::value(channels);
    picojson::object tally;
    tally["production_id"] = picojson::value(static_cast<double>(s.tallyProductionId));
    picojson::array maps;
    for (auto const& m : s.tally)
    {
        picojson::object o;
        o["index"] = picojson::value(static_cast<double>(m.index));
        o["user"] = picojson::value(m.user);
        maps.emplace_back(o);
    }
    tally["mappings"] = picojson::value(maps);
    root["tally"] = picojson::value(tally);
    return picojson::value(root).serialize(true);
}
} // namespace ttb
