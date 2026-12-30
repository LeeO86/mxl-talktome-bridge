#pragma once

#include "media/format.hpp"

#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace ttb
{
// How the bridge reads TalkToMe's per-session events (SPECIFICATION.md F10).
enum class EventsMode
{
    Auto,
    Sse,
    Poll,
};

// What a talk path does while its MXL input is missing (F11).
enum class NoInputMode
{
    Silence,
    Pause,
};

// Everything the process takes from the environment (SPECIFICATION.md §11.1, §11.2). Read once at
// start; a change needs a restart.
struct EnvConfig
{
    int webPort = 8210;
    int nmosPort = 3310;
    std::string nmosHostAddress;
    std::string nmosSeed;
    std::string nmosLabel;
    std::string nmosTags = "{}";
    std::string nmosRegistryAddress;
    int nmosRegistryPort = 0;
    std::string nmosQueryAddress;
    int nmosQueryPort = 0;
    bool nmosDnsSd = false;

    std::string mxlDomainScanPath = "/Volumes/mxl";
    std::string mxlOutputDomainDir;
    std::string mxlOutputDomainId;
    std::int64_t mxlHistoryNs = 200'000'000;
    bool mxlCleanupOnExit = false;
    int shutdownTimeoutS = 10;

    bool tslEnable = false;
    int tslUdpPort = 8930;
    int tslTcpPort = 8931;

    std::string configDir = "/config";
    std::string logLevel = "info";

    std::string talktomeUrl;
    // From TALKTOME_API_KEY_FILE when set (the file wins), else TALKTOME_API_KEY. Never logged.
    std::string talktomeApiKey;
    std::string talktomeCaFile;
    bool talktomeTlsVerify = true;
    EventsMode eventsMode = EventsMode::Auto;
    int pollMs = 250;
    int rtpPortMin = 41000;
    int rtpPortMax = 41999;
    std::string bridgeName;

    // Number of virtual channels (each: one input device, one output device, one video source).
    int channels = 4;
    int opusFrameMs = 20;
    int opusBitrate = 96000;
    // How far behind TAI now the talk path reads its MXL input (one 20 ms block plus a margin).
    int talkReadOffsetMs = 30;
    std::string videoEncoder = "auto";
    int videoBitrateKbps = 2400;
    // F13: the channels with a feed video return, and the fixed format of their flows.
    std::set<int> videoReturnChannels;
    VideoFormat videoReturnFormat;
};

// One virtual channel's settings, kept in bridge.json.
struct ChannelSettings
{
    int number = 1;
    std::string label;
    // 1-based channel indices of the receiver's MXL flow that feed TalkToMe: one (mono, sent on
    // both sides) or two (a stereo pair).
    std::vector<int> audioChannels{1, 2};
    NoInputMode noInput = NoInputMode::Silence;
    // IS-05 active state of the channel's receivers: MXL domain and flow ids ("" = not
    // connected) and the NMOS sender id ("" = not given).
    std::string audioDomainId;
    std::string audioFlowId;
    std::string audioSenderId;
    std::string videoDomainId;
    std::string videoFlowId;
    std::string videoSenderId;
    // IS-05 master_enable of the return sender: false = its flow is not written.
    bool returnEnabled = true;
    // The same for the feed video return sender (F13, only used with VIDEO_RETURN_CHANNELS).
    bool videoReturnEnabled = true;
    // The TalkToMe feed whose video the channel takes; 0 = the first one the port gets.
    int videoReturnFeedId = 0;
};

// One tally mapping: TSL index (0-based) → TalkToMe user login name (F12). Order = priority.
struct TallyMapping
{
    int index = 0;
    std::string user;
};

// The state the platform saves and restores (bridge.json). Never holds the token or the API key.
struct BridgeSettings
{
    std::string bridgeId;
    bool excludeOwnPorts = false;
    std::vector<ChannelSettings> channels;
    // 0 = TalkToMe's primary production.
    int tallyProductionId = 0;
    std::vector<TallyMapping> tally;
};

struct ConfigError
{
    std::vector<std::string> messages;
    [[nodiscard]] bool empty() const { return messages.empty(); }
    [[nodiscard]] std::string text() const;
};

using EnvLookup = std::map<std::string, std::string>;

// Reads the process environment into a map (the parser takes a map, so tests need no setenv).
EnvLookup processEnv();
// The formats of VIDEO_RETURN_FORMAT, for example 1080p50.
std::vector<VideoFormat> videoReturnFormats();
EnvConfig parseEnv(EnvLookup const& env, ConfigError& error);
char const* toName(EventsMode mode);
char const* toName(NoInputMode mode);

// GET /api/v1/environment: every setting of the README table with its value and origin ("env" or
// "default"); secrets show only whether they are set.
std::string environmentJson(EnvLookup const& env, EnvConfig const& config);

// bridge.json ↔ BridgeSettings. parseSettings fills defaults for missing keys and reports bad
// values in `error`; `channels` is the configured channel count.
BridgeSettings parseSettings(std::string const& json, int channels, ConfigError& error);
std::string settingsJson(BridgeSettings const& settings);
// Adds or drops channel entries so there are exactly `channels` (numbered 1..channels).
void normalizeChannels(BridgeSettings& settings, int channels);
// The label, "Channel N" when it is empty.
std::string channelName(ChannelSettings const& channel);
// Groups of channels with the same name: "1, 3: Commentary". Empty when all names are different.
std::vector<std::string> duplicateNames(BridgeSettings const& settings);
// Logs them.
void warnDuplicateNames(BridgeSettings const& settings);
// Why the labels in `after` cannot be taken over from the API, empty when they can: a new label is too
// long or, unless `duplicates` are allowed, is the name of another channel. Labels that stay as they
// were in `before` are never refused.
std::string labelError(BridgeSettings const& before, BridgeSettings const& after, bool duplicates = false);
} // namespace ttb
