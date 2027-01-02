#include "ops/api.hpp"

#include "bridge/bridge.hpp"
#include "config/store.hpp"
#include "nmos/node.hpp"
#include "util/heartbeat.hpp"
#include "util/jsonutil.hpp"
#include "util/logging.hpp"
#include "util/net.hpp"
#include "version.hpp"

#include <algorithm>
#include <cstdlib>
#include <set>

namespace ttb
{
namespace
{
HttpResponse jsonResponse(int status, std::string body)
{
    HttpResponse r;
    r.status = status;
    r.body = std::move(body);
    return r;
}

HttpResponse error(int status, std::string const& message)
{
    picojson::object o;
    o["error"] = picojson::value(message);
    return jsonResponse(status, picojson::value(o).serialize());
}

HttpResponse text(int status, std::string body, std::string type = "text/plain; charset=utf-8")
{
    HttpResponse r;
    r.status = status;
    r.contentType = std::move(type);
    r.body = std::move(body);
    return r;
}

picojson::value settingsValue(BridgeSettings const& s)
{
    std::string err;
    auto v = json::parse(settingsJson(s), &err);
    // The bridge id is identity, not a setting: shown, never imported over another instance's.
    return v;
}
} // namespace

int applySettingsDocument(SettingsStore& store, std::string const& body, int channels, bool import, std::string* error)
{
    std::string err;
    auto const root = json::parse(body, &err);
    if (!err.empty() || !json::isObject(root))
    {
        *error = "body is not a JSON object";
        return 400;
    }
    // Validate by parsing into a fresh settings object (same rules as bridge.json).
    ConfigError cerr;
    auto const parsed = parseSettings(body, channels, cerr);
    if (!cerr.empty())
    {
        *error = cerr.text();
        return 400;
    }
    // parseSettings fills up the channels that are not in the body: those stay as they are.
    std::set<int> given;
    std::set<int> givenFeed; // a client that does not know the key does not change it
    if (auto const list = json::field(root, "channels"); list && list->is<picojson::array>())
    {
        for (auto const& item : list->get<picojson::array>())
        {
            given.insert(json::fieldInt(item, "number", 0));
            if (json::has(item, "video_return_feed_id"))
            {
                givenFeed.insert(json::fieldInt(item, "number", 0));
            }
        }
    }
    bool const hasTally = json::has(root, "tally");
    bool const hasExclude = json::has(root, "exclude_own_ports");
    bool refused = false;
    bool const saved = store.tryUpdate(
        [&](BridgeSettings& s) {
            auto const before = s;
            if (hasExclude)
            {
                s.excludeOwnPorts = parsed.excludeOwnPorts;
            }
            for (auto const& in : parsed.channels)
            {
                for (auto& c : s.channels)
                {
                    if (c.number == in.number && given.count(c.number) != 0)
                    {
                        // Labels and audio options; the IS-05 state comes from NMOS, not from here.
                        c.label = in.label;
                        c.audioChannels = in.audioChannels;
                        c.noInput = in.noInput;
                        c.videoReturnFeedId = givenFeed.count(c.number) != 0 ? in.videoReturnFeedId : c.videoReturnFeedId;
                    }
                }
            }
            if (hasTally)
            {
                s.tallyProductionId = parsed.tallyProductionId;
                s.tally = parsed.tally;
            }
            auto why = labelError(before, s, import);
            refused = !why.empty();
            return why;
        },
        error);
    return saved ? 200 : (refused ? 400 : 500);
}

Api::Api(EnvConfig const& env, std::string environmentJson, Bridge& bridge, NmosNode& nmos, SettingsStore& store)
    : env_(env), environment_(std::move(environmentJson)), bridge_(bridge), nmos_(nmos), store_(store)
{
}

HttpResponse Api::handle(HttpRequest const& r)
{
    auto const& path = r.path;
    if (path == "/livez")
    {
        // 503 when a media thread hangs: only a restart helps. Nothing external counts here.
        auto const stalled = Heartbeat::stalled();
        return stalled.empty() ? text(200, "ok\n") : text(503, "media thread not moving for 10 s: " + stalled + "\n");
    }
    if (path == "/readyz")
    {
        // Ready: the return flows exist and the node was registered once (§11.4). TalkToMe and a
        // registry that is lost later are only shown: they must not take the web UI away.
        bool const mxl = bridge_.flowsReady();
        bool const ready = mxl && nmos_.wasRegistered();
        picojson::object o;
        o["announced"] = picojson::value(bridge_.announced());
        o["talktome_reachable"] = picojson::value(bridge_.reachable());
        o["ports_ready"] = picojson::value(bridge_.portsReady());
        o["nmos_registered"] = picojson::value(nmos_.registered());
        o["mxl"] = picojson::value(mxl);
        o["timing_trusted"] = picojson::value(taiOffsetSeconds() == kTaiUtcOffsetS);
        if (!ready)
        {
            o["reason"] = picojson::value(std::string(mxl ? "the NMOS node is not registered yet" : "the MXL return flows do not exist yet"));
        }
        return jsonResponse(ready ? 200 : 503, picojson::value(o).serialize());
    }
    if (path == "/metrics")
    {
        auto body = bridge_.metricsText();
        body += "# TYPE mxl_talktome_bridge_build_info gauge\nmxl_talktome_bridge_build_info{version=\"" + std::string(kVersion) + "\"} 1\n";
        body += "# HELP mxl_talktome_bridge_nmos_registered 1 while the registry lists the node (or none is configured).\n"
                "# TYPE mxl_talktome_bridge_nmos_registered gauge\nmxl_talktome_bridge_nmos_registered " +
                std::string(nmos_.registered() ? "1" : "0") + "\n";
        body += "# HELP mxl_talktome_bridge_timing_trusted 1 when the host's TAI offset is right.\n"
                "# TYPE mxl_talktome_bridge_timing_trusted gauge\nmxl_talktome_bridge_timing_trusted " +
                std::string(taiOffsetSeconds() == kTaiUtcOffsetS ? "1" : "0") + "\n";
        return text(200, body, "text/plain; version=0.0.4; charset=utf-8");
    }
    if (path == "/" || path == "/index.html")
    {
        if (index_.empty())
        {
            return text(200, "mxl-talktome-bridge: built without the web UI. The API is under /api/v1/.\n");
        }
        return text(200, index_, "text/html; charset=utf-8");
    }
    if (path == "/api/v1/info" && r.method == "GET")
    {
        picojson::object o;
        o["name"] = picojson::value(std::string("mxl-talktome-bridge"));
        o["version"] = picojson::value(std::string(kVersion));
        o["tested_talktome"] = picojson::value(std::string("1.6.8-") + kTestedTalkToMe);
        o["mxl"] = picojson::value(std::string(kMxlRef).substr(0, 7));
        o["nmos_cpp"] = picojson::value(std::string(kNmosCppRef).substr(0, 7));
        o["label"] = picojson::value(env_.nmosLabel.empty() ? env_.bridgeName : env_.nmosLabel);
        o["channels"] = picojson::value(static_cast<double>(env_.channels));
        o["tsl_enabled"] = picojson::value(env_.tslEnable);
        o["api_key_from_env"] = picojson::value(!env_.talktomeApiKey.empty());
        return jsonResponse(200, picojson::value(o).serialize());
    }
    if (path == "/api/v1/environment" && r.method == "GET")
    {
        return jsonResponse(200, environment_);
    }
    if (path == "/api/v1/status" && r.method == "GET")
    {
        return jsonResponse(200, bridge_.statusJson());
    }
    if (path == "/api/v1/nmos" && r.method == "GET")
    {
        return jsonResponse(200, nmos_.summaryJson());
    }
    if (path.rfind("/api/v1/ports/", 0) == 0 && path.size() > 19 && path.compare(path.size() - 5, 5, "/talk") == 0 && r.method == "POST")
    {
        auto const key = path.substr(14, path.size() - 14 - 5);
        std::string err;
        auto const body = json::parse(r.body.empty() ? "{}" : r.body, &err);
        auto const action = json::fieldString(body, "action");
        RestTalk talk = RestTalk::Off;
        if (action == "on")
        {
            talk = RestTalk::On;
        }
        else if (action == "latch")
        {
            talk = RestTalk::Latched;
        }
        else if (action != "off")
        {
            return error(400, "action must be on, off or latch");
        }
        int const status = bridge_.talk(key, talk);
        if (status == 404)
        {
            return error(404, "no TalkToMe port " + key);
        }
        if (status == 409)
        {
            return error(409, "port " + key + " is a feed port (always talking)");
        }
        log::info("rest_talk", {{"port", key}, {"action", action}});
        return jsonResponse(200, "{\"ok\":true}");
    }
    if (path == "/api/v1/settings")
    {
        return settings(r);
    }
    if (path == "/api/v1/config/export" && r.method == "GET")
    {
        picojson::object o;
        o["kind"] = picojson::value(std::string("mxl-talktome-bridge"));
        o["version"] = picojson::value(std::string(kVersion));
        o["secrets_included"] = picojson::value(false);
        o["settings"] = settingsValue(store_.get());
        return jsonResponse(200, picojson::value(o).serialize(true));
    }
    if (path == "/api/v1/config/import" && r.method == "POST")
    {
        return importConfig(r);
    }
    if (path == "/api/v1/talktome/directory" && r.method == "GET")
    {
        // Live from TalkToMe on each call (no cache): ?production_id=N picks whose users to list.
        int productionId = 0;
        std::string const key = "production_id=";
        if (auto const at = r.query.find(key); at != std::string::npos)
        {
            productionId = std::atoi(r.query.c_str() + at + key.size());
        }
        return jsonResponse(200, bridge_.directoryJson(std::max(productionId, 0)));
    }
    if (path == "/api/v1/talktome/api-key" && (r.method == "PUT" || r.method == "POST"))
    {
        // Write-only (§6): never returned by any route.
        if (!env_.talktomeApiKey.empty())
        {
            return error(409, "the API key comes from TALKTOME_API_KEY or TALKTOME_API_KEY_FILE");
        }
        std::string err;
        auto const body = json::parse(r.body, &err);
        auto const key = json::fieldString(body, "api_key");
        if (!store_.setStoredApiKey(key))
        {
            return error(500, "cannot store the API key in CONFIG_DIR");
        }
        bridge_.setApiKey(key);
        log::info("talktome_api_key_set", {{"set", key.empty() ? "false" : "true"}});
        return jsonResponse(200, "{\"ok\":true}");
    }
    return error(404, "not found");
}

HttpResponse Api::settings(HttpRequest const& r)
{
    if (r.method == "GET")
    {
        return jsonResponse(200, settingsValue(store_.get()).serialize());
    }
    if (r.method != "PUT" && r.method != "PATCH")
    {
        return error(405, "use GET or PUT");
    }
    std::string err;
    if (int const status = applySettingsDocument(store_, r.body, env_.channels, false, &err); status != 200)
    {
        return error(status, err);
    }
    bridge_.settingsChanged();
    return jsonResponse(200, settingsValue(store_.get()).serialize());
}

HttpResponse Api::importConfig(HttpRequest const& r)
{
    std::string err;
    auto const root = json::parse(r.body, &err);
    auto const settings = json::field(root, "settings");
    if (!err.empty() || !settings || !json::isObject(*settings))
    {
        return error(400, "expected an export document with a settings object");
    }
    // A name twice is taken over, as at the start: the file can be the backup of such a configuration.
    if (int const status = applySettingsDocument(store_, settings->serialize(), env_.channels, true, &err); status != 200)
    {
        return error(status, err);
    }
    warnDuplicateNames(store_.get());
    bridge_.settingsChanged();
    log::info("config_imported");
    return jsonResponse(200, "{\"ok\":true}");
}
} // namespace ttb
