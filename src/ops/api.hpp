#pragma once

#include "ops/httpserver.hpp"

#include <functional>
#include <string>

namespace ttb
{
class Bridge;
class NmosNode;
class SettingsStore;
struct EnvConfig;

// The HTTP routes on WEB_PORT (README "API"): probes, metrics, status, talk, settings, export and
// import, the write-only API key, and the web page.
class Api
{
public:
    Api(EnvConfig const& env, std::string environmentJson, Bridge& bridge, NmosNode& nmos, SettingsStore& store);
    HttpResponse handle(HttpRequest const& request);
    // The web UI page (the embedded Vue build); without one, / answers with a short note.
    void setIndex(std::string html) { index_ = std::move(html); }

private:
    HttpResponse settings(HttpRequest const& request);
    HttpResponse importConfig(HttpRequest const& request);

    EnvConfig const& env_;
    std::string environment_;
    Bridge& bridge_;
    NmosNode& nmos_;
    SettingsStore& store_;
    std::string index_;
};

// Applies a settings document (the "settings" object of GET /api/v1/settings or of an export) to
// `store`: labels, audio channel picks, no-input mode, exclude-own-ports and tally. Unknown keys
// are ignored; secrets are never read from it. Channels that are not in it stay as they are. An `import`
// may bring a channel name twice. Returns the HTTP status: 200, or with `error` 400 (invalid, or a name
// that another channel has) or 500 (cannot be saved); then nothing has changed.
int applySettingsDocument(SettingsStore& store, std::string const& body, int channels, bool import, std::string* error);
} // namespace ttb
