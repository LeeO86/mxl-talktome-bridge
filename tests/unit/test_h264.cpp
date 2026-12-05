#include "rtp/h264.hpp"

#include <doctest/doctest.h>

using namespace ttb;

TEST_CASE("Annex B split with 3- and 4-byte start codes")
{
    std::vector<std::uint8_t> const s{0, 0, 0, 1, 0x67, 1, 2, 0, 0, 1, 0x68, 3, 0, 0, 0, 1, 0x65, 4, 5, 6};
    auto const nals = splitAnnexB(s.data(), s.size());
    REQUIRE(nals.size() == 3);
    CHECK(nals[0] == std::vector<std::uint8_t>{0x67, 1, 2});
    CHECK(nals[1] == std::vector<std::uint8_t>{0x68, 3});
    CHECK(nals[2] == std::vector<std::uint8_t>{0x65, 4, 5, 6});
}

TEST_CASE("FU-A fragmentation keeps every byte and marks start and end")
{
    std::vector<std::uint8_t> nal(3000);
    nal[0] = 0x65; // IDR, NRI 3
    for (std::size_t i = 1; i < nal.size(); ++i)
    {
        nal[i] = static_cast<std::uint8_t>(i);
    }
    auto const packets = packetizeH264({{0x67, 1}, nal}, 1200);
    REQUIRE(packets.size() == 4); // SPS alone + 3 fragments
    CHECK(packets[0] == std::vector<std::uint8_t>{0x67, 1});
    CHECK(packets[1][0] == (0x60 | 28));
    CHECK(packets[1][1] == (0x80 | 5));
    CHECK(packets[2][1] == 5);
    CHECK(packets[3][1] == (0x40 | 5));
    std::vector<std::uint8_t> rebuilt{static_cast<std::uint8_t>((packets[1][0] & 0xE0) | (packets[1][1] & 0x1F))};
    for (std::size_t i = 1; i < packets.size(); ++i)
    {
        rebuilt.insert(rebuilt.end(), packets[i].begin() + 2, packets[i].end());
    }
    CHECK(rebuilt == nal);
    for (auto const& p : packets)
    {
        CHECK(p.size() <= 1200);
    }
}
