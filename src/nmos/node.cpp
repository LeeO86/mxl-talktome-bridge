#include "nmos/node.hpp"

#include "util/jsonutil.hpp"
#include "util/logging.hpp"
#include "util/net.hpp"

#include <atomic>
#include <algorithm>
#include <chrono>
#include <map>
#include <mutex>
#include <thread>

#ifndef TTB_WITH_NMOS
#define TTB_WITH_NMOS 0
#endif

#if TTB_WITH_NMOS
#include <fstream>
#include <iostream>
#include <limits>

#include "cpprest/host_utils.h"
#include "nmos/capabilities.h"
#include "nmos/channels.h"
#include "nmos/clock_name.h"
#include "nmos/colorspace.h"
#include "nmos/connection_api.h"
#include "nmos/connection_resources.h"
#include "nmos/format.h"
#include "nmos/group_hint.h"
#include "nmos/interlace_mode.h"
#include "nmos/log_gate.h"
#include "nmos/media_type.h"
#include "nmos/model.h"
#include "nmos/mxl.h"
#include "nmos/node_interfaces.h"
#include "nmos/node_resource.h"
#include "nmos/node_resources.h"
#include "nmos/node_server.h"
#include "nmos/resources.h"
#include "nmos/server.h"
#include "nmos/settings.h"
#include "nmos/transfer_characteristic.h"
#include "nmos/transport.h"
#include "sdp/json.h"
#include "slog/all_in_one.h"
#endif

namespace ttb
{
struct NmosNode::Impl
{
    EnvConfig env;
    NmosIds ids;
    std::string outputDomainId;
    ChannelsFn channels;
    ActivationFn onActivation;
    SenderFn onSender;
    std::atomic<bool> running{false};
    std::atomic<bool> stopRequested{false};
    std::atomic<bool> registered{false};
    std::atomic<bool> wasRegistered{false};
    std::thread registryPoll;
    std::mutex mu;
    std::string error;
#if TTB_WITH_NMOS
    std::thread thread;
    // Who sent the last PATCH per return sender ("" = all of them, the bulk request), with a running number.
    std::mutex clientsMu;
    std::map<std::string, std::pair<std::uint64_t, std::string>> clients;
    std::uint64_t requests = 0;

    void rememberClient(std::string const& path, std::string const& address)
    {
        bool const bulk = path.find("/bulk/senders") != std::string::npos;
        for (auto const& c : channels())
        {
            for (auto const& id : {ids.returnSender(c.number), ids.videoReturnSender(c.number)})
            {
                if (bulk || path.find("/single/senders/" + id) != std::string::npos)
                {
                    std::lock_guard const lock(clientsMu);
                    clients[bulk ? "" : id] = {++requests, address};
                    return;
                }
            }
        }
    }
    std::string clientOf(std::string const& senderId)
    {
        std::lock_guard const lock(clientsMu);
        return std::max(clients[""], clients[senderId]).second;
    }
#endif
};

NmosNode::NmosNode(EnvConfig const& env, NmosIds ids, std::string outputDomainId, ChannelsFn channels, ActivationFn onActivation, SenderFn onSender)
    : impl_(std::make_unique<Impl>())
{
    impl_->env = env;
    impl_->ids = std::move(ids);
    impl_->outputDomainId = std::move(outputDomainId);
    impl_->channels = std::move(channels);
    impl_->onActivation = std::move(onActivation);
    impl_->onSender = std::move(onSender);
}

NmosNode::~NmosNode()
{
    stop();
}

bool NmosNode::running() const
{
    return impl_->running.load();
}

bool NmosNode::registered() const
{
    return impl_->env.nmosRegistryAddress.empty() || impl_->registered.load();
}

bool NmosNode::wasRegistered() const
{
    return impl_->env.nmosRegistryAddress.empty() || impl_->wasRegistered.load();
}

std::string NmosNode::summaryJson() const
{
    auto const& env = impl_->env;
    auto const& ids = impl_->ids;
    picojson::object o;
    o["built"] = picojson::value(TTB_WITH_NMOS != 0);
    o["running"] = picojson::value(impl_->running.load());
    o["node_id"] = picojson::value(ids.node);
    o["device_id"] = picojson::value(ids.device);
    o["domain_id"] = picojson::value(impl_->outputDomainId);
    o["registry"] = picojson::value(env.nmosRegistryAddress);
    o["registry_port"] = picojson::value(static_cast<double>(env.nmosRegistryPort));
    o["port"] = picojson::value(static_cast<double>(env.nmosPort));
    o["host_address"] = picojson::value(env.nmosHostAddress);
    picojson::array resources;
    for (auto const& c : impl_->channels())
    {
        auto add = [&](std::string const& kind, std::string const& id, std::string const& what) {
            picojson::object r;
            r["kind"] = picojson::value(kind);
            r["id"] = picojson::value(id);
            r["channel"] = picojson::value(static_cast<double>(c.number));
            r["what"] = picojson::value(what);
            resources.emplace_back(r);
        };
        add("receiver", ids.audioReceiver(c.number), "talk audio");
        add("receiver", ids.videoReceiver(c.number), "feed video");
        add("sender", ids.returnSender(c.number), "return audio");
        resources.back().get<picojson::object>()["enabled"] = picojson::value(c.returnEnabled);
        add("flow", ids.returnFlow(c.number), "return audio flow");
        if (env.videoReturnChannels.count(c.number) != 0)
        {
            add("sender", ids.videoReturnSender(c.number), "feed video return");
            resources.back().get<picojson::object>()["enabled"] = picojson::value(c.videoReturnEnabled);
            add("flow", ids.videoReturnFlow(c.number, env.videoReturnFormat), "feed video return flow");
        }
    }
    o["resources"] = picojson::value(resources);
    {
        std::lock_guard const lock(impl_->mu);
        o["error"] = picojson::value(impl_->error);
    }
    return picojson::value(o).serialize();
}

#if !TTB_WITH_NMOS
void NmosNode::start()
{
    log::warn("nmos_not_linked", {{"detail", "built without nmos-cpp; the IS-04/IS-05 node is inactive"}});
}

void NmosNode::stop() {}
#else
namespace
{
utility::string_t us(std::string const& text)
{
    return utility::conversions::to_string_t(text);
}

std::string su(utility::string_t const& text)
{
    return utility::conversions::to_utf8string(text);
}

void tagGroup(nmos::resource& resource, std::string const& group, std::string const& role)
{
    if (!resource.data.has_field(nmos::fields::tags))
    {
        resource.data[U("tags")] = web::json::value::object();
    }
    web::json::push_back(resource.data[U("tags")][U("urn:x-nmos:tag:grouphint/v1.0")], nmos::make_group_hint({us(group), us(role)}));
}

void applyPlatformTags(nmos::resource& resource, std::string const& tagsJson)
{
    std::string error;
    auto const parsed = json::parse(tagsJson, &error);
    if (!error.empty() || !parsed.is<picojson::object>())
    {
        return;
    }
    if (!resource.data.has_field(nmos::fields::tags))
    {
        resource.data[U("tags")] = web::json::value::object();
    }
    for (auto const& item : parsed.get<picojson::object>())
    {
        if (!item.second.is<picojson::array>())
        {
            continue;
        }
        web::json::value values = web::json::value::array();
        for (auto const& entry : item.second.get<picojson::array>())
        {
            if (entry.is<std::string>())
            {
                web::json::push_back(values, web::json::value::string(us(entry.get<std::string>())));
            }
        }
        resource.data[U("tags")][us(item.first)] = values;
    }
}

std::string channelLabel(ChannelSettings const& c)
{
    return channelName(c);
}
} // namespace

void NmosNode::start()
{
    // nmos-cpp swallows listener errors (fe30384 server.cpp open_listeners): check the ports first.
    for (int const port : {impl_->env.nmosPort, impl_->env.nmosPort + 1})
    {
        std::string bindError;
        if (!tcpBindAvailable(port, &bindError))
        {
            throw std::runtime_error("port " + std::to_string(port) + " cannot be bound: " + bindError);
        }
    }
    impl_->stopRequested.store(false);
    if (!impl_->env.nmosRegistryAddress.empty())
    {
        impl_->registryPoll = std::thread([this] {
            auto const path = "/x-nmos/query/v1.3/nodes/" + impl_->ids.node;
            while (!impl_->stopRequested.load())
            {
                bool const up = httpGetStatus(impl_->env.nmosQueryAddress, impl_->env.nmosQueryPort, path, 800) == 200;
                if (up != impl_->registered.exchange(up))
                {
                    log::info("nmos_registered", {{"registered", up ? "true" : "false"}});
                }
                if (up)
                {
                    impl_->wasRegistered.store(true);
                }
                for (int i = 0; i < 10 && !impl_->stopRequested.load(); ++i)
                {
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                }
            }
        });
    }
    impl_->thread = std::thread([this] {
        nmos::experimental::log_model logModel;
        std::ostream errorLog(std::cerr.rdbuf());
        std::filebuf discarded;
        std::ostream accessLog(&discarded);
        nmos::experimental::log_gate gate(errorLog, accessLog, logModel);
        auto const& env = impl_->env;
        auto const& ids = impl_->ids;
        try
        {
            nmos::node_model nodeModel;
            web::json::value settings = web::json::value::object();
            auto const nodeLabel = env.nmosLabel.empty() ? env.bridgeName : env.nmosLabel;
            settings[U("http_port")] = env.nmosPort;
            settings[U("label")] = web::json::value::string(us(nodeLabel));
            settings[U("description")] = web::json::value::string(U("mxl-talktome-bridge"));
            settings[U("seed_id")] = web::json::value::string(us(ids.node));
            settings[U("service_name_prefix")] = web::json::value::string(U("mxl-talktome-bridge"));
            settings[U("logging_level")] = 20;
            settings[U("control_protocol_ws_port")] = -1;
            // MXL senders and receivers need IS-04 v1.3 and IS-05 v1.2 (urn:x-nmos:transport:mxl exists
            // only from IS-05 v1.2), so only those are served and advertised: a controller that picks
            // the highest sr-ctrl version of the device cannot pick one that fails.
            // VERIFIED: sony/nmos-cpp@fe30384 Development/nmos/connection_api.cpp:84-92 (mxl from v1.2),
            // node_resources.cpp:48-66 (one sr-ctrl control per IS-05 version in is05_versions).
            settings[U("is04_versions")] = web::json::value_of({web::json::value::string(U("v1.3"))});
            settings[U("is05_versions")] = web::json::value_of({web::json::value::string(U("v1.2"))});
            settings[U("registration_request_max")] = 2;
            settings[U("registration_heartbeat_max")] = 2;
            settings[U("host_address")] = web::json::value::string(us(env.nmosHostAddress));
            auto hosts = web::json::value::array();
            hosts[0] = web::json::value::string(us(env.nmosHostAddress));
            settings[U("host_addresses")] = hosts;
            if (!env.nmosDnsSd)
            {
                // DNS-SD fully off: no browsing, no mDNS announcements.
                settings[U("pri")] = std::numeric_limits<int>::max();
                settings[U("highest_pri")] = std::numeric_limits<int>::max();
                settings[U("authorization_highest_pri")] = std::numeric_limits<int>::max();
            }
            if (!env.nmosRegistryAddress.empty())
            {
                settings[U("registry_address")] = web::json::value::string(us(env.nmosRegistryAddress));
                settings[U("registration_port")] = env.nmosRegistryPort;
                settings[U("query_port")] = env.nmosQueryPort;
            }
            nodeModel.settings = settings;
            nmos::insert_node_default_settings(nodeModel.settings);
            logModel.settings = nodeModel.settings;
            logModel.level = nmos::fields::logging_level(logModel.settings);

            auto implementation =
                nmos::experimental::node_implementation()
                    // Not an authorization: the only handler that sees the request, so the client's address.
                    .on_validate_authorization([this](nmos::experimental::scope const& scope) -> web::http::experimental::listener::route_handler {
                        if (scope != nmos::experimental::scopes::connection)
                        {
                            return {};
                        }
                        return [this](web::http::http_request request, web::http::http_response, utility::string_t const&, web::http::experimental::listener::route_parameters const&) {
                            if (request.method() == web::http::methods::PATCH || request.method() == web::http::methods::POST)
                            {
                                impl_->rememberClient(su(request.request_uri().path()), su(request.remote_address()));
                            }
                            return pplx::task_from_result(true);
                        };
                    })
                    .on_parse_transport_file([](nmos::resource const&, nmos::resource const&, utility::string_t const&, utility::string_t const&,
                                                 slog::base_gate&) -> web::json::value { throw std::runtime_error("MXL does not use a transport file"); })
                    .on_resolve_auto([this](nmos::resource const&, nmos::resource const& connection, web::json::value& params) {
                        if (!params.is_array() || params.size() == 0)
                        {
                            return;
                        }
                        auto& leg = params.at(0);
                        // A sender has one domain and one flow: null means these, like "auto" (BCP-007-03).
                        if (connection.type == nmos::types::sender)
                        {
                            for (auto const* key : {U("mxl_domain_id"), U("mxl_flow_id")})
                            {
                                if (leg.at(key).is_null())
                                {
                                    leg[key] = web::json::value::string(U("auto"));
                                }
                            }
                        }
                        nmos::details::resolve_auto(leg, U("mxl_domain_id"), [this] { return web::json::value::string(us(impl_->outputDomainId)); });
                        // A sender has one flow, named by its constraints; a receiver has none to choose.
                        nmos::details::resolve_auto(leg, U("mxl_flow_id"), [&] {
                            return connection.type == nmos::types::sender ? connection.data.at(U("constraints")).at(0).at(U("mxl_flow_id")).at(U("enum")).at(0)
                                                                          : web::json::value::null();
                        });
                    })
                    .on_set_transportfile([](nmos::resource const&, nmos::resource const&, web::json::value& transportFile) { transportFile = web::json::value::null(); })
                    .on_connection_activated([this](nmos::resource const&, nmos::resource const& connection) {
                        if (!connection.data.has_field(U("active")))
                        {
                            return;
                        }
                        auto const id = su(connection.id);
                        auto const& active = connection.data.at(U("active"));
                        Activation a;
                        a.enable = active.has_field(U("master_enable")) && active.at(U("master_enable")).is_boolean() && active.at(U("master_enable")).as_bool();
                        if (active.has_field(U("sender_id")) && active.at(U("sender_id")).is_string())
                        {
                            a.senderId = su(active.at(U("sender_id")).as_string());
                        }
                        if (active.has_field(U("transport_params")) && active.at(U("transport_params")).is_array() && active.at(U("transport_params")).size() > 0)
                        {
                            auto const& params = active.at(U("transport_params")).at(0);
                            if (params.has_field(U("mxl_domain_id")) && params.at(U("mxl_domain_id")).is_string())
                            {
                                a.domainId = su(params.at(U("mxl_domain_id")).as_string());
                            }
                            if (params.has_field(U("mxl_flow_id")) && params.at(U("mxl_flow_id")).is_string())
                            {
                                a.flowId = su(params.at(U("mxl_flow_id")).as_string());
                            }
                        }
                        for (auto const& c : impl_->channels())
                        {
                            if (id == impl_->ids.returnSender(c.number))
                            {
                                impl_->onSender(c.number, false, a.enable, id, impl_->clientOf(id));
                                break;
                            }
                            if (id == impl_->ids.videoReturnSender(c.number))
                            {
                                impl_->onSender(c.number, true, a.enable, id, impl_->clientOf(id));
                                break;
                            }
                            if (id == impl_->ids.audioReceiver(c.number) || id == impl_->ids.videoReceiver(c.number))
                            {
                                a.channel = c.number;
                                a.video = id == impl_->ids.videoReceiver(c.number);
                                impl_->onActivation(a);
                                break;
                            }
                        }
                        log::info("nmos_activation", {{"id", id}, {"domain", a.domainId}, {"flow", a.flowId}, {"enable", a.enable ? "true" : "false"}});
                    });

            auto server = nmos::experimental::make_node_server(nodeModel, implementation, logModel, gate);
            server.thread_functions.push_back([this, &nodeModel] {
                auto lock = nodeModel.write_lock();
                auto const& env = impl_->env;
                auto const& ids = impl_->ids;
                auto const clocks = web::json::value_of({nmos::make_internal_clock(nmos::clock_names::clk0)});
                auto const interfaces = nmos::experimental::node_interfaces(nmos::get_host_interfaces(nodeModel.settings));
                auto const nodeLabel = env.nmosLabel.empty() ? env.bridgeName : env.nmosLabel;
                auto node = nmos::make_node(us(ids.node), clocks, nmos::make_node_interfaces(interfaces), nodeModel.settings);
                node.data[U("label")] = web::json::value::string(us(nodeLabel));
                node.data[U("description")] = web::json::value::string(U("MXL TalkToMe bridge"));
                applyPlatformTags(node, env.nmosTags);
                nmos::insert_resource(nodeModel.node_resources, std::move(node));
                auto device = nmos::make_device(us(ids.device), us(ids.node), {}, {}, nodeModel.settings);
                device.data[U("label")] = web::json::value::string(us(nodeLabel));
                device.data[U("description")] = web::json::value::string(U("MXL TalkToMe bridge"));
                applyPlatformTags(device, env.nmosTags);
                nmos::insert_resource(nodeModel.node_resources, std::move(device));

                auto ensure = [&](nmos::resources& resources, nmos::resource&& resource) {
                    auto const existing = nmos::find_resource(resources, resource.id);
                    if (existing == resources.end())
                    {
                        nmos::insert_resource(resources, std::move(resource));
                    }
                    else if (resource.data.has_field(U("label")) && existing->data.at(U("label")) != resource.data.at(U("label")))
                    {
                        // The channel has a new label (the group hint uses it too).
                        nmos::modify_resource(resources, resource.id, [&](nmos::resource& r) {
                            r.data[U("label")] = resource.data.at(U("label"));
                            r.data[U("tags")] = resource.data.at(U("tags"));
                            r.data[U("version")] = web::json::value::string(nmos::make_version());
                        });
                    }
                };
                // IS-04 side of the persisted activation: only used when the receiver is inserted.
                auto subscribe = [](nmos::resource& receiver, std::string const& flowId, std::string const& senderId) {
                    receiver.data[U("subscription")][U("active")] = web::json::value::boolean(!flowId.empty());
                    if (!flowId.empty() && !senderId.empty())
                    {
                        receiver.data[U("subscription")][U("sender_id")] = web::json::value::string(us(senderId));
                    }
                };
                std::vector<nmos::id> senderIds;
                auto addSender = [&](std::string const& id, std::string const& flowId, std::string const& name, std::string const& group, std::string const& role, bool enabled) {
                    auto sender = nmos::make_sender(us(id), us(flowId), nmos::transports::mxl, us(ids.device), utility::string_t{}, std::vector<utility::string_t>{},
                        nodeModel.settings);
                    sender.data[U("label")] = web::json::value::string(us(name));
                    // Follows master_enable only (IS-04: "enabled and configured to send data"), not the signal.
                    sender.data[U("subscription")][U("active")] = web::json::value::boolean(enabled);
                    tagGroup(sender, group, role);
                    ensure(nodeModel.node_resources, std::move(sender));
                    auto connection = nmos::make_connection_mxl_sender(us(id), us(impl_->outputDomainId), us(flowId));
                    connection.data[U("active")][U("master_enable")] = web::json::value::boolean(enabled);
                    connection.data[U("active")][U("transport_params")][0][U("mxl_domain_id")] = web::json::value::string(us(impl_->outputDomainId));
                    connection.data[U("active")][U("transport_params")][0][U("mxl_flow_id")] = web::json::value::string(us(flowId));
                    connection.data[U("staged")] = connection.data[U("active")];
                    ensure(nodeModel.connection_resources, std::move(connection));
                    senderIds.push_back(us(id));
                };
                auto sync = [&] {
                    senderIds.clear();
                    std::vector<nmos::id> receiverIds;
                    for (auto const& c : impl_->channels())
                    {
                        auto const label = channelLabel(c);
                        // Return audio: what the port(s) on this channel hear in TalkToMe.
                        std::vector<nmos::channel> audioChannels{{U("L"), nmos::channel_symbols::L}, {U("R"), nmos::channel_symbols::R}};
                        auto source = nmos::make_audio_source(us(ids.returnSource(c.number)), us(ids.device), nmos::rational{48000, 1}, audioChannels, nodeModel.settings);
                        source.data[U("label")] = web::json::value::string(us(label + " TalkToMe return"));
                        tagGroup(source, label, "Return");
                        ensure(nodeModel.node_resources, std::move(source));
                        auto flow = nmos::make_raw_audio_flow(us(ids.returnFlow(c.number)), us(ids.returnSource(c.number)), us(ids.device), nmos::rational{48000, 1},
                            nmos::media_types::audio_float32, 32, nodeModel.settings);
                        flow.data[U("label")] = web::json::value::string(us(label + " TalkToMe return"));
                        flow.data[U("channel_count")] = 2;
                        tagGroup(flow, label, "Return");
                        ensure(nodeModel.node_resources, std::move(flow));
                        addSender(ids.returnSender(c.number), ids.returnFlow(c.number), label + " TalkToMe return", label, "Return", c.returnEnabled);
                        if (env.videoReturnChannels.count(c.number) != 0)
                        {
                            // Feed video return (F13): the video of a feed that the port hears.
                            auto const& format = env.videoReturnFormat;
                            auto const flowId = ids.videoReturnFlow(c.number, format);
                            auto const name = label + " TalkToMe feed video return";
                            nmos::rational const rate{format.rate.num, format.rate.den};
                            auto videoSource = nmos::make_video_source(us(ids.videoReturnSource(c.number)), us(ids.device), rate, nodeModel.settings);
                            videoSource.data[U("label")] = web::json::value::string(us(name));
                            tagGroup(videoSource, label, "Feed video return");
                            ensure(nodeModel.node_resources, std::move(videoSource));
                            auto videoFlow = nmos::make_coded_video_flow(us(flowId), us(ids.videoReturnSource(c.number)), us(ids.device), rate, format.width, format.height,
                                nmos::interlace_modes::progressive, nmos::colorspaces::BT709, nmos::transfer_characteristics::SDR, sdp::samplings::YCbCr_4_2_2, 10,
                                nmos::media_types::video_v210, nodeModel.settings);
                            videoFlow.data[U("label")] = web::json::value::string(us(name));
                            tagGroup(videoFlow, label, "Feed video return");
                            ensure(nodeModel.node_resources, std::move(videoFlow));
                            addSender(ids.videoReturnSender(c.number), flowId, name, label, "Feed video return", c.videoReturnEnabled);
                        }

                        // Talk audio (MXL → TalkToMe) and feed video receivers.
                        auto audio = nmos::make_receiver(us(ids.audioReceiver(c.number)), us(ids.device), nmos::transports::mxl, {}, nmos::formats::audio,
                            {nmos::media_types::audio_float32}, nodeModel.settings);
                        audio.data[U("label")] = web::json::value::string(us(label + " to TalkToMe (audio)"));
                        tagGroup(audio, label, "Talk");
                        subscribe(audio, c.audioFlowId, c.audioSenderId);
                        ensure(nodeModel.node_resources, std::move(audio));
                        auto video = nmos::make_receiver(us(ids.videoReceiver(c.number)), us(ids.device), nmos::transports::mxl, {}, nmos::formats::video,
                            {nmos::media_types::video_v210}, nodeModel.settings);
                        video.data[U("label")] = web::json::value::string(us(label + " to TalkToMe (feed video)"));
                        tagGroup(video, label, "Feed video");
                        subscribe(video, c.videoFlowId, c.videoSenderId);
                        ensure(nodeModel.node_resources, std::move(video));
                        for (bool const isVideo : {false, true})
                        {
                            auto const receiverId = isVideo ? ids.videoReceiver(c.number) : ids.audioReceiver(c.number);
                            auto connection = nmos::make_connection_mxl_receiver(us(receiverId), {});
                            // The persisted activation (bridge.json) is the active state after a restart.
                            auto const& flowId = isVideo ? c.videoFlowId : c.audioFlowId;
                            auto const& domainId = isVideo ? c.videoDomainId : c.audioDomainId;
                            connection.data[U("active")][U("master_enable")] = web::json::value::boolean(!flowId.empty());
                            if (!flowId.empty())
                            {
                                auto const& senderId = isVideo ? c.videoSenderId : c.audioSenderId;
                                connection.data[U("active")][U("sender_id")] = senderId.empty() ? web::json::value::null() : web::json::value::string(us(senderId));
                                connection.data[U("active")][U("transport_params")][0][U("mxl_flow_id")] = web::json::value::string(us(flowId));
                                if (!domainId.empty())
                                {
                                    connection.data[U("active")][U("transport_params")][0][U("mxl_domain_id")] = web::json::value::string(us(domainId));
                                }
                                connection.data[U("staged")] = connection.data[U("active")];
                            }
                            ensure(nodeModel.connection_resources, std::move(connection));
                            receiverIds.push_back(us(receiverId));
                        }
                    }
                    auto senders = web::json::value::array();
                    auto receivers = web::json::value::array();
                    for (auto const& id : senderIds)
                    {
                        web::json::push_back(senders, web::json::value::string(id));
                    }
                    for (auto const& id : receiverIds)
                    {
                        web::json::push_back(receivers, web::json::value::string(id));
                    }
                    // Touch the device only when its lists change, with a new version: the registry
                    // rejects an update whose version is not newer.
                    auto const deviceIt = nmos::find_resource(nodeModel.node_resources, us(ids.device));
                    if (deviceIt != nodeModel.node_resources.end() && (deviceIt->data.at(U("senders")) != senders || deviceIt->data.at(U("receivers")) != receivers))
                    {
                        nmos::modify_resource(nodeModel.node_resources, us(ids.device), [&](nmos::resource& resource) {
                            resource.data[U("senders")] = senders;
                            resource.data[U("receivers")] = receivers;
                            resource.data[U("version")] = web::json::value::string(nmos::make_version());
                        });
                    }
                };
                sync();
                nodeModel.notify();
                impl_->running.store(true);
                while (!nodeModel.shutdown && !impl_->stopRequested.load())
                {
                    nodeModel.wait_for(lock, bst::chrono::milliseconds(500), [&] { return nodeModel.shutdown || impl_->stopRequested.load(); });
                    if (nodeModel.shutdown || impl_->stopRequested.load())
                    {
                        break;
                    }
                    sync();
                    nodeModel.notify();
                }
            });
            nmos::server_guard guard(server);
            while (!impl_->running.load() && !impl_->stopRequested.load())
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
            while (!impl_->stopRequested.load())
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
            // NMOS DELETE (SPECIFICATION.md §11.4): the node resource; the registry drops the rest.
            if (!env.nmosRegistryAddress.empty())
            {
                auto const path = "/x-nmos/registration/v1.3/resource/nodes/" + ids.node;
                auto const status = httpDelete(env.nmosRegistryAddress, env.nmosRegistryPort, path, 2000);
                log::info("nmos_deregister", {{"status", std::to_string(status)}});
            }
            {
                auto lock = nodeModel.write_lock();
                nodeModel.shutdown = true;
                nodeModel.notify();
            }
            impl_->running.store(false);
        }
        catch (std::exception const& ex)
        {
            {
                std::lock_guard const lock(impl_->mu);
                impl_->error = ex.what();
            }
            impl_->running.store(false);
            log::error("nmos_node_failed", {{"error", ex.what()}});
        }
    });
    for (int i = 0; i < 100 && !impl_->running.load(); ++i)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        std::lock_guard const lock(impl_->mu);
        if (!impl_->error.empty())
        {
            throw std::runtime_error(impl_->error);
        }
    }
}

void NmosNode::stop()
{
    impl_->stopRequested.store(true);
    if (impl_->thread.joinable())
    {
        impl_->thread.join();
    }
    if (impl_->registryPoll.joinable())
    {
        impl_->registryPoll.join();
    }
}
#endif
} // namespace ttb
