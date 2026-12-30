#pragma once

#include "media/format.hpp"

#include <string>

namespace ttb
{
// Every NMOS id is a UUIDv5 of NMOS_SEED (SPECIFICATION.md §11.1), so ids survive restarts and a
// TalkToMe reconnect (acceptance test 4). Per virtual channel n: the talk audio receiver, the feed
// video receiver, the return audio source, flow and sender, and the feed video return (F13).
struct NmosIds
{
    std::string node;
    std::string device;
    std::string domain; // the default output domain id
    [[nodiscard]] std::string audioReceiver(int n) const;
    [[nodiscard]] std::string videoReceiver(int n) const;
    [[nodiscard]] std::string returnSource(int n) const;
    [[nodiscard]] std::string returnFlow(int n) const;
    [[nodiscard]] std::string returnSender(int n) const;
    [[nodiscard]] std::string videoReturnSource(int n) const;
    // Another format is another flow: `format` is a part of the key.
    [[nodiscard]] std::string videoReturnFlow(int n, VideoFormat const& format) const;
    [[nodiscard]] std::string videoReturnSender(int n) const;
};

NmosIds makeNmosIds(std::string const& seed);
} // namespace ttb
