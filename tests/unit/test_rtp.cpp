#include "rtp/rtp.hpp"

#include <doctest/doctest.h>

using namespace ttb;

TEST_CASE("RTP build and parse")
{
    std::uint8_t const payload[] = {1, 2, 3};
    RtpHeader h;
    h.payloadType = 100;
    h.sequence = 65535;
    h.timestamp = 0xFFFFFF00;
    h.ssrc = 11111123;
    auto const packet = buildRtp(h, payload, sizeof(payload));
    REQUIRE(packet.size() == 15);
    std::uint8_t const* p = nullptr;
    std::size_t n = 0;
    auto const back = parseRtp(packet.data(), packet.size(), &p, &n);
    REQUIRE(back);
    CHECK(back->payloadType == 100);
    CHECK(back->sequence == 65535);
    CHECK(back->timestamp == 0xFFFFFF00);
    CHECK(back->ssrc == 11111123);
    CHECK(n == 3);
    CHECK(p[2] == 3);
}

TEST_CASE("RTCP is told apart and not parsed as RTP")
{
    auto const rr = buildRtcpReceiverReport(42);
    CHECK(rr.size() == 8);
    CHECK(isRtcp(rr.data(), rr.size()));
    std::uint8_t const* p = nullptr;
    std::size_t n = 0;
    CHECK_FALSE(parseRtp(rr.data(), rr.size(), &p, &n));
}

TEST_CASE("port pool hands out distinct ports and takes them back")
{
    PortPool pool(47100, 47102);
    UdpSocket a;
    UdpSocket b;
    REQUIRE(pool.acquire(a));
    REQUIRE(pool.acquire(b));
    CHECK(a.localPort() != b.localPort());
    CHECK(pool.inUse() == 2);
    pool.release(a.localPort());
    CHECK(pool.inUse() == 1);
}

TEST_CASE("UDP loopback")
{
    UdpSocket rx;
    UdpSocket tx;
    REQUIRE(rx.bind(0));
    REQUIRE(tx.bind(0));
    std::uint8_t const data[] = {9, 8, 7};
    REQUIRE(tx.sendTo("127.0.0.1", rx.localPort(), data, sizeof(data)));
    std::uint8_t buf[16];
    long n = -1;
    for (int i = 0; i < 1000 && n < 0; ++i)
    {
        n = rx.receive(buf, sizeof(buf));
    }
    CHECK(n == 3);
}
