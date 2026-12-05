#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <thread>
#include <vector>

namespace ttb
{
// One TSL 5.0 display message. Tally values: 0 off, 1 red, 2 green, 3 amber.
struct TallyUpdate
{
    int screen = 0;
    int index = 0;
    int rh = 0;
    int text = 0;
    int lh = 0;
    int brightness = 0;
    std::string textValue; // UTF-8
};

struct TslMessage
{
    std::vector<TallyUpdate> displays;
    std::string error;
};

// Splits a byte stream into TSL packets: DLE/STX starts a packet, DLE DLE is one 0xFE byte, and a
// packet ends at DLE/ETX, at the next DLE/STX, or when it holds PBC + 2 bytes.
class TslFramer
{
public:
    std::vector<std::vector<std::uint8_t>> feed(std::uint8_t const* data, std::size_t size);

private:
    std::vector<std::uint8_t> buffer_;
    bool inPacket_ = false;
    bool dle_ = false;
};

// The packets of one UDP datagram: the bare packet, or the packets of a DLE/STX wrapped datagram.
std::vector<std::vector<std::uint8_t>> tslDatagram(std::uint8_t const* data, std::size_t size);
TslMessage parseTsl5(std::uint8_t const* body, std::size_t size);

// TSL UMD 5.0 on TSL_UDP_PORT and TSL_TCP_PORT (DLE/STX framing).
class TslListener
{
public:
    ~TslListener();

    using Handler = std::function<void(TslMessage const&)>;
    // Binds both ports and starts the receive thread; every parsed packet goes to `handler` (on
    // the receive thread). False when a port cannot be bound.
    bool start(int udpPort, int tcpPort, Handler handler);
    void stop();

private:
    void run();

    Handler handler_;
    int udp_ = -1;
    int tcp_ = -1;
    std::atomic<bool> running_{false};
    std::thread thread_;
};
} // namespace ttb
