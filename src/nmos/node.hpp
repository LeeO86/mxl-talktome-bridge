#pragma once

#include "config/config.hpp"
#include "nmos/ids.hpp"

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace ttb
{
// The IS-04/IS-05 node (SPECIFICATION.md F3–F5, §6, §11.1): per virtual channel a talk audio
// receiver, a feed video receiver and the return audio sender, and with VIDEO_RETURN_CHANNELS a feed video
// return sender (F13), all MXL transport (BCP-007-03).
class NmosNode
{
public:
    struct Activation
    {
        int channel = 0;
        bool video = false;
        bool enable = false;
        std::string domainId;
        std::string flowId;
        std::string senderId;
    };
    using ChannelsFn = std::function<std::vector<ChannelSettings>()>;
    using ActivationFn = std::function<void(Activation const&)>;
    // IS-05 activated a return sender, of the audio or of the feed video; `client` is the address that sent
    // the request.
    using SenderFn = std::function<void(int channel, bool video, bool enable, std::string const& senderId, std::string const& client)>;

    NmosNode(EnvConfig const& env, NmosIds ids, std::string outputDomainId, ChannelsFn channels, ActivationFn onActivation, SenderFn onSender);
    ~NmosNode();

    // Starts the node thread. Throws when the NMOS ports cannot be bound (exit 75).
    void start();
    // Removes the resources and deregisters (SPECIFICATION.md §11.4).
    void stop();
    [[nodiscard]] bool running() const;
    // True when no registry is configured, or the Query API lists this node (asked once a second).
    [[nodiscard]] bool registered() const;
    // True once registered() was true: a registry that is lost later does not change it.
    [[nodiscard]] bool wasRegistered() const;
    [[nodiscard]] std::string summaryJson() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace ttb
