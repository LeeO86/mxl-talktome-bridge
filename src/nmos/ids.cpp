#include "nmos/ids.hpp"

#include "util/uuid.hpp"

namespace ttb
{
namespace
{
std::string child(std::string const& node, std::string const& name)
{
    return uuidV5(kUuidNamespaceUrl, node + "/" + name);
}
} // namespace

std::string NmosIds::audioReceiver(int n) const
{
    return child(node, "ch/" + std::to_string(n) + "/talk/audio/receiver");
}

std::string NmosIds::videoReceiver(int n) const
{
    return child(node, "ch/" + std::to_string(n) + "/feed/video/receiver");
}

std::string NmosIds::returnSource(int n) const
{
    return child(node, "ch/" + std::to_string(n) + "/return/source");
}

std::string NmosIds::returnFlow(int n) const
{
    return child(node, "ch/" + std::to_string(n) + "/return/flow/2");
}

std::string NmosIds::returnSender(int n) const
{
    return child(node, "ch/" + std::to_string(n) + "/return/sender");
}

std::string NmosIds::videoReturnSource(int n) const
{
    return child(node, "ch/" + std::to_string(n) + "/video-return/source");
}

std::string NmosIds::videoReturnFlow(int n, VideoFormat const& format) const
{
    return child(node, "ch/" + std::to_string(n) + "/video-return/flow/" + format.signature());
}

std::string NmosIds::videoReturnSender(int n) const
{
    return child(node, "ch/" + std::to_string(n) + "/video-return/sender");
}

NmosIds makeNmosIds(std::string const& seed)
{
    NmosIds ids;
    ids.node = uuidV5(kUuidNamespaceUrl, "mxl-talktome-bridge/" + seed + "/node");
    ids.device = uuidV5(kUuidNamespaceUrl, "mxl-talktome-bridge/" + seed + "/device");
    ids.domain = uuidV5(kUuidNamespaceUrl, seed + "/domain");
    return ids;
}
} // namespace ttb
