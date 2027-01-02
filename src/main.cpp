#include "bridge/bridge.hpp"
#include "config/config.hpp"
#include "config/store.hpp"
#include "mxl/domain.hpp"
#include "nmos/ids.hpp"
#include "nmos/node.hpp"
#include "ops/api.hpp"
#include "ops/httpserver.hpp"
#include "tally/tsl.hpp"
#include "ttm/http.hpp"
#include "util/heartbeat.hpp"
#include "util/logging.hpp"
#include "util/net.hpp"
#include "version.hpp"

#include <atomic>
#include <chrono>
#include <csignal>
#include <algorithm>
#include <cstdio>
#include <future>
#include <iostream>
#include <memory>
#include <thread>

#include <pthread.h>

#if defined(TTB_HAS_UI)
#include "ops/webui_generated.hpp"
#endif

namespace
{
std::atomic<int> gSignal{0};

[[noreturn]] void quit(int code)
{
    std::cout.flush();
    std::cerr.flush();
    std::fflush(nullptr);
    std::_Exit(code);
}
} // namespace

int main()
{
    using namespace ttb;
    // Block the termination signals before any thread starts, so all threads inherit the mask and
    // one thread waits for them (libraries cannot swallow SIGTERM on a random thread).
    sigset_t signals;
    sigemptyset(&signals);
    sigaddset(&signals, SIGTERM);
    sigaddset(&signals, SIGINT);
    pthread_sigmask(SIG_BLOCK, &signals, nullptr);
    std::signal(SIGPIPE, SIG_IGN);
    std::thread([&signals] {
        int number = 0;
        if (sigwait(&signals, &number) == 0)
        {
            gSignal.store(number);
        }
    }).detach();

    ConfigError configError;
    auto const envLookup = processEnv();
    auto env = parseEnv(envLookup, configError);
    log::setLevel(env.logLevel);
    if (!configError.empty())
    {
        log::error("config_invalid", {{"error", configError.text()}});
        std::cerr << "mxl-talktome-bridge: invalid configuration: " << configError.text() << "\n";
        return 78;
    }
    httpGlobalInit();
    log::info("starting", {{"version", kVersion}, {"mxl", kMxlRef}, {"web_port", std::to_string(env.webPort)}, {"nmos_port", std::to_string(env.nmosPort)},
                              {"talktome", env.talktomeUrl}, {"events", toName(env.eventsMode)}, {"channels", std::to_string(env.channels)},
                              {"tls_verify", env.talktomeTlsVerify ? "true" : "false"}});
    if (!env.talktomeTlsVerify)
    {
        log::warn("talktome_tls_verify_off", {{"detail", "TALKTOME_TLS_VERIFY=false: the TalkToMe certificate is not checked"}});
    }

    if (auto const offset = taiOffsetSeconds(); offset != kTaiUtcOffsetS)
    {
        log::error("timing_untrusted", {{"tai_offset_s", std::to_string(offset)}, {"expected_s", std::to_string(kTaiUtcOffsetS)}});
    }

    SettingsStore store(env.configDir, env.channels);
    std::string error;
    if (!store.load(&error))
    {
        log::error("config_invalid", {{"error", error}});
        std::cerr << "mxl-talktome-bridge: " << error << "\n";
        return 78;
    }
    warnDuplicateNames(store.get());
    auto const ids = makeNmosIds(env.nmosSeed);
    if (env.mxlOutputDomainId.empty())
    {
        env.mxlOutputDomainId = ids.domain;
    }
    if (env.mxlOutputDomainDir.empty())
    {
        env.mxlOutputDomainDir = env.mxlDomainScanPath + "/" + env.mxlOutputDomainId;
    }

    // Ports first: 75 when one cannot be bound (§11.4).
    std::string bindError;
    if (!tcpBindAvailable(env.webPort, &bindError))
    {
        log::error("port_bind_failed", {{"name", "WEB_PORT"}, {"port", std::to_string(env.webPort)}, {"error", bindError}});
        return 75;
    }
    if (env.tslEnable && (!tcpBindAvailable(env.tslTcpPort, &bindError) || !udpBindAvailable("", env.tslUdpPort, &bindError)))
    {
        log::error("port_bind_failed", {{"name", "TSL"}, {"error", bindError}});
        return 75;
    }

    std::unique_ptr<MxlDomain> output;
    try
    {
        output = std::make_unique<MxlDomain>(env.mxlOutputDomainDir, env.mxlOutputDomainId, env.mxlHistoryNs, true);
        log::info("mxl_output_domain", {{"path", env.mxlOutputDomainDir}, {"id", env.mxlOutputDomainId}});
    }
    catch (std::exception const& ex)
    {
        // Another instance's domain (other id) is never overwritten.
        log::error("mxl_output_domain_failed", {{"path", env.mxlOutputDomainDir}, {"error", ex.what()}});
        std::cerr << "mxl-talktome-bridge: " << ex.what() << "\n";
        return 78;
    }

    Bridge bridge(env, store, output.get(), ids);
    NmosNode nmos(
        env, ids, env.mxlOutputDomainId, [&store] { return store.get().channels; },
        [&store, &bridge](NmosNode::Activation const& a) {
            std::string saveError;
            bool const saved = store.update([&](BridgeSettings& s) {
                for (auto& c : s.channels)
                {
                    if (c.number != a.channel)
                    {
                        continue;
                    }
                    auto& flow = a.video ? c.videoFlowId : c.audioFlowId;
                    auto& domain = a.video ? c.videoDomainId : c.audioDomainId;
                    flow = a.enable ? a.flowId : std::string();
                    domain = a.enable ? a.domainId : std::string();
                    (a.video ? c.videoSenderId : c.audioSenderId) = a.enable ? a.senderId : std::string();
                }
            }, &saveError);
            if (!saved)
            {
                log::error("connection_not_saved", {{"channel", std::to_string(a.channel)}, {"error", saveError}});
            }
            bridge.settingsChanged();
        },
        [&store, &bridge](int channel, bool video, bool enable, std::string const& senderId, std::string const& client) {
            // BCP-007-03: false stops the writing of the flow, true starts it. Kept in bridge.json.
            bool changed = false;
            std::string saveError;
            bool const saved = store.update([&](BridgeSettings& s) {
                for (auto& c : s.channels)
                {
                    if (c.number == channel)
                    {
                        auto& enabled = video ? c.videoReturnEnabled : c.returnEnabled;
                        changed = enabled != enable;
                        enabled = enable;
                    }
                }
            }, &saveError);
            if (!saved)
            {
                log::error("connection_not_saved", {{"channel", std::to_string(channel)}, {"error", saveError}});
            }
            if (changed)
            {
                log::info(enable ? "sender_enabled" : "sender_disabled", {{"sender", senderId}, {"channel", std::to_string(channel)}, {"client", client}});
                bridge.settingsChanged();
            }
        });
    for (auto const& c : store.get().channels)
    {
        if (!c.returnEnabled)
        {
            log::warn("sender_disabled", {{"sender", ids.returnSender(c.number)}, {"channel", std::to_string(c.number)}, {"reason", "switched off by NMOS before the restart"}});
        }
        if (!c.videoReturnEnabled && env.videoReturnChannels.count(c.number) != 0)
        {
            log::warn("sender_disabled", {{"sender", ids.videoReturnSender(c.number)}, {"channel", std::to_string(c.number)}, {"reason", "switched off by NMOS before the restart"}});
        }
    }
    try
    {
        nmos.start();
    }
    catch (std::exception const& ex)
    {
        log::error("nmos_start_failed", {{"port", std::to_string(env.nmosPort)}, {"error", ex.what()}});
        return 75;
    }

    TslListener tsl;
    if (env.tslEnable && !tsl.start(env.tslUdpPort, env.tslTcpPort, [&bridge](TslMessage const& m) { bridge.onTsl(m); }))
    {
        log::error("port_bind_failed", {{"name", "TSL"}, {"udp", std::to_string(env.tslUdpPort)}, {"tcp", std::to_string(env.tslTcpPort)}});
        nmos.stop();
        return 75;
    }

    Api api(env, environmentJson(envLookup, env), bridge, nmos, store);
#if defined(TTB_HAS_UI)
    api.setIndex(std::string(webui::indexHtml()));
#endif
    HttpServer server;
    server.setHandler([&api](HttpRequest const& request) {
        if (gSignal.load() != 0 && request.method != "GET")
        {
            return HttpResponse{503, "application/json", "{\"error\":\"the bridge is stopping\"}", {}};
        }
        return api.handle(request);
    });
    if (!server.start(env.webPort))
    {
        log::error("port_bind_failed", {{"name", "WEB_PORT"}, {"port", std::to_string(env.webPort)}});
        nmos.stop();
        return 75;
    }
    bridge.start();
    log::info("ready_to_serve", {{"web_port", std::to_string(env.webPort)}, {"bridge_id", store.get().bridgeId}});

    // The web UI's live view: the status on the WebSocket /api/v1/events, four times a second.
    std::atomic<bool> pushing{true};
    std::thread push([&] {
        while (pushing.load())
        {
            server.broadcast(bridge.statusJson());
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
        }
    });
    std::string stalled;
    while (gSignal.load() == 0)
    {
        if (auto const now = Heartbeat::stalled(); now != stalled)
        {
            stalled = now;
            if (stalled.empty())
            {
                log::info("media_thread_moves_again");
            }
            else
            {
                log::error("media_thread_stalled", {{"thread", stalled}});
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    int const signal = gSignal.load();
    log::info("stopping", {{"signal", std::to_string(signal)}});
    // A watchdog: whatever hangs, the process is gone within SHUTDOWN_TIMEOUT_S.
    std::thread([timeout = env.shutdownTimeoutS, signal] {
        std::this_thread::sleep_for(std::chrono::seconds(timeout));
        log::warn("shutdown_timeout", {{"seconds", std::to_string(timeout)}});
        quit(signal == SIGTERM ? 143 : 128 + signal);
    }).detach();
    pushing.store(false);
    push.join();

    // §11.4 order: 1. media off and MXL released, 2. NMOS DELETE, 3. own output domain removed,
    // 4. exit 143. TalkToMe is told at the same time: when it does not answer, the rest is done
    // anyway and the watchdog ends the wait.
    // A media thread that hangs does not keep the node in the registry: the DELETE waits for step 1 at
    // most 3 s. The own domain then stays, because that thread can still use it.
    tsl.stop();
    std::promise<bool> mediaOff;
    auto mediaDone = mediaOff.get_future();
    std::thread disconnect([&bridge, &mediaOff] {
        mediaOff.set_value(bridge.stopMedia());
        bridge.stop();
    });
    bool const released = mediaDone.wait_for(std::chrono::milliseconds(std::min(3000, env.shutdownTimeoutS * 500))) == std::future_status::ready && mediaDone.get();
    if (!released)
    {
        log::error("media_stop_timeout");
    }
    nmos.stop();
    if (released)
    {
        output.reset();
    }
    if (released && env.mxlCleanupOnExit)
    {
        bool const removed = removeOwnDomain(env.mxlOutputDomainDir, env.mxlOutputDomainId);
        log::info("mxl_output_domain_removed", {{"path", env.mxlOutputDomainDir}, {"removed", removed ? "true" : "false"}});
    }
    disconnect.join();
    server.stop();
    httpGlobalCleanup();
    log::info("stopped");
    quit(signal == SIGTERM ? 143 : (signal == 0 ? 0 : 128 + signal));
}
