#include "rtp/depacketizer.hpp"
#include "rtp/h264.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <cstdlib>
#include <random>

using namespace ttb;

namespace
{
using Bytes = std::vector<std::uint8_t>;

struct Sender
{
    std::uint16_t sequence = 65530; // the 16-bit wrap comes soon
    std::uint32_t timestamp = 0xFFFFF000U; // and the 32-bit one
    struct Packet
    {
        RtpHeader header;
        Bytes payload;
    };

    // One frame from its payloads; the last one gets the marker.
    std::vector<Packet> frame(std::vector<Bytes> const& payloads)
    {
        std::vector<Packet> out;
        for (std::size_t i = 0; i < payloads.size(); ++i)
        {
            RtpHeader h;
            h.sequence = sequence++;
            h.timestamp = timestamp;
            h.marker = i + 1 == payloads.size();
            out.push_back({h, payloads[i]});
        }
        timestamp += 3600;
        return out;
    }
};

Bytes pattern(std::size_t size, std::uint8_t first)
{
    Bytes out(size);
    for (std::size_t i = 0; i < size; ++i)
    {
        out[i] = static_cast<std::uint8_t>(first + i * 7);
    }
    return out;
}

// A VP8 frame: its first partition's tag (key frame bit) and start code, then `size` bytes.
Bytes vp8Frame(bool key, std::size_t size)
{
    auto out = pattern(size, 3);
    out[0] = static_cast<std::uint8_t>(key ? 0x10 : 0x11);
    if (key)
    {
        out[3] = 0x9d;
        out[4] = 0x01;
        out[5] = 0x2a;
    }
    return out;
}

// RFC 7741 with a 15-bit picture id, as browsers send it.
std::vector<Bytes> vp8Payloads(Bytes const& frame, std::size_t chunk, int pictureId = 300)
{
    std::vector<Bytes> out;
    for (std::size_t at = 0; at < frame.size(); at += chunk)
    {
        Bytes p{static_cast<std::uint8_t>(0x80 | (at == 0 ? 0x10 : 0)), 0x80, static_cast<std::uint8_t>(0x80 | (pictureId >> 8)), static_cast<std::uint8_t>(pictureId)};
        p.insert(p.end(), frame.begin() + static_cast<std::ptrdiff_t>(at), frame.begin() + static_cast<std::ptrdiff_t>(std::min(frame.size(), at + chunk)));
        out.push_back(p);
    }
    return out;
}

void push(VideoDepacketizer& d, Sender::Packet const& p, std::int64_t ms = 0, int rotation = -1)
{
    d.push(p.header, p.payload.data(), p.payload.size(), ms, rotation);
}

void push(VideoDepacketizer& d, std::vector<Sender::Packet> const& packets, std::int64_t ms = 0)
{
    for (auto const& p : packets)
    {
        push(d, p, ms);
    }
}

Bytes const kSps{0x67, 0x42, 0xe0, 0x1f, 0x8c, 0x8d, 0x40};
Bytes const kPps{0x68, 0xce, 0x3c, 0x80};

Bytes slice(bool idr, std::size_t size, bool first = true)
{
    auto out = pattern(size, 9);
    out[0] = idr ? 0x65 : 0x41;
    out[1] = first ? 0x88 : 0x44; // first_mb_in_slice 0 or 1
    return out;
}

Bytes annexB(std::vector<Bytes> const& nals)
{
    Bytes out;
    for (auto const& nal : nals)
    {
        out.insert(out.end(), {0, 0, 0, 1});
        out.insert(out.end(), nal.begin(), nal.end());
    }
    return out;
}
} // namespace

TEST_CASE("VP8: frames in fragments, both counters wrap")
{
    VideoDepacketizer d(VideoCodec::Vp8);
    Sender s;
    CHECK(d.needKeyFrame());
    std::int64_t last = 0;
    for (int i = 0; i < 20; ++i)
    {
        auto const frame = vp8Frame(i == 0, 3500);
        push(d, s.frame(vp8Payloads(frame, 1100)));
        auto const out = d.pop();
        REQUIRE(out);
        CHECK(out->data == frame);
        CHECK(out->key == (i == 0));
        CHECK((i == 0 || out->timestamp == last + 3600));
        last = out->timestamp;
    }
    CHECK_FALSE(d.pop());
    CHECK_FALSE(d.needKeyFrame());
    CHECK(last > 0xFFFFFFFFLL); // counted on over the wrap
    CHECK(d.timeOf(static_cast<std::uint32_t>(last - 90)) == last - 90);
    CHECK(d.stats().packets == 80);
    CHECK(d.stats().lost == 0);
}

TEST_CASE("VP8: every form of the payload descriptor")
{
    auto const frame = vp8Frame(true, 40);
    for (Bytes const& descriptor : {Bytes{0x10}, Bytes{0x90, 0x00}, Bytes{0x90, 0x80, 0x11}, Bytes{0x90, 0x80, 0x81, 0x11}, Bytes{0x90, 0x40, 0x05},
             Bytes{0x90, 0x20, 0x40}, Bytes{0x90, 0x10, 0x01}, Bytes{0x90, 0xF0, 0x91, 0x22, 0x05, 0x41}})
    {
        VideoDepacketizer d(VideoCodec::Vp8);
        Sender s;
        auto payload = descriptor;
        payload.insert(payload.end(), frame.begin(), frame.end());
        push(d, s.frame({payload}));
        auto const out = d.pop();
        REQUIRE(out);
        CHECK(out->data == frame);
        // Cut off inside the descriptor: refused, nothing else.
        for (std::size_t size = 1; size <= descriptor.size(); ++size)
        {
            VideoDepacketizer cut(VideoCodec::Vp8);
            push(cut, s.frame({Bytes(descriptor.begin(), descriptor.begin() + static_cast<std::ptrdiff_t>(size))}));
            CHECK_FALSE(cut.pop());
            CHECK(cut.stats().malformed == 1);
        }
    }
}

TEST_CASE("packets out of order and twice")
{
    VideoDepacketizer d(VideoCodec::Vp8);
    Sender s;
    push(d, s.frame(vp8Payloads(vp8Frame(true, 3000), 1000)));
    CHECK(d.pop());
    auto const one = vp8Frame(false, 3000);
    auto const two = vp8Frame(false, 2000);
    auto packets = s.frame(vp8Payloads(one, 1000));
    auto const more = s.frame(vp8Payloads(two, 1000));
    packets.insert(packets.end(), more.begin(), more.end());
    std::reverse(packets.begin(), packets.end());
    push(d, packets);
    push(d, packets); // all again
    CHECK(d.pop()->data == one);
    CHECK(d.pop()->data == two);
    CHECK_FALSE(d.pop());
    CHECK(d.stats().lost == 0);
    CHECK(d.stats().late == 5);
}

TEST_CASE("a lost packet: waited for, asked for, then a new key frame is needed")
{
    VideoDepacketizer d(VideoCodec::Vp8, 100);
    Sender s;
    push(d, s.frame(vp8Payloads(vp8Frame(true, 3000), 1000)));
    CHECK(d.pop());
    auto const broken = s.frame(vp8Payloads(vp8Frame(false, 3000), 1000));
    auto const after = s.frame(vp8Payloads(vp8Frame(false, 3000), 1000));
    push(d, broken[0], 1000);
    push(d, broken[2], 1000);
    push(d, after, 1010);
    CHECK(d.takeMissing(1010) == std::vector<std::uint16_t>{broken[1].header.sequence});
    CHECK(d.takeMissing(1020).empty()); // not again at once
    CHECK(d.takeMissing(1040).size() == 1);
    CHECK_FALSE(d.pop());

    SUBCASE("it comes in time")
    {
        push(d, broken[1], 1050);
        CHECK(d.pop());
        CHECK(d.pop());
        CHECK_FALSE(d.needKeyFrame());
        CHECK(d.stats().recovered == 1);
        CHECK(d.takeMissing(1100).empty());
    }
    SUBCASE("it does not come")
    {
        d.poll(1099);
        CHECK_FALSE(d.needKeyFrame());
        d.poll(1101);
        CHECK(d.needKeyFrame());
        CHECK_FALSE(d.pop()); // neither the broken frame nor the whole one after it
        CHECK(d.stats().lost == 1);
        CHECK(d.stats().dropped == 2);
        push(d, broken[1], 1102);
        CHECK(d.stats().late == 1);
        push(d, s.frame(vp8Payloads(vp8Frame(false, 500), 1000)), 1110);
        CHECK_FALSE(d.pop());
        push(d, s.frame(vp8Payloads(vp8Frame(true, 500), 1000)), 1120);
        CHECK(d.pop()->key);
        CHECK_FALSE(d.needKeyFrame());
    }
}

TEST_CASE("the waits for several gaps do not add up")
{
    VideoDepacketizer d(VideoCodec::Vp8, 100);
    Sender s;
    std::vector<std::pair<std::int64_t, std::uint16_t>> missing;
    std::uint64_t expected = 0;
    // 200 packets per second, every tenth one is lost for good: 20 gaps per second.
    for (std::int64_t ms = 0; ms < 5000; ms += 5)
    {
        auto const packet = s.frame(vp8Payloads(vp8Frame(ms % 500 == 0, 500), 1000))[0];
        if (ms / 5 % 10 == 7)
        {
            missing.emplace_back(ms + 5, packet.header.sequence); // the next packet shows the gap
        }
        else
        {
            push(d, packet, ms);
        }
        d.poll(ms);
        expected = static_cast<std::uint64_t>(std::count_if(missing.begin(), missing.end(), [&](auto const& m) { return ms - m.first >= 100; }));
        CHECK(d.stats().lost == expected);
        while (d.pop())
        {
        }
    }
    CHECK(expected > 90);
}

TEST_CASE("a gap waits from the time when it was first seen")
{
    VideoDepacketizer d(VideoCodec::Vp8, 100);
    Sender s;
    std::vector<Sender::Packet> p;
    for (int i = 0; i < 6; ++i)
    {
        p.push_back(s.frame(vp8Payloads(vp8Frame(i == 0, 500), 1000))[0]);
    }
    push(d, p[0], 0);
    push(d, p[5], 10); // 1 to 4 are missing since now
    push(d, p[3], 60); // comes late and does not make 1 and 2 wait longer, nor 4
    d.poll(109);
    CHECK(d.stats().lost == 0);
    d.poll(110);
    CHECK(d.stats().lost == 3);
}

TEST_CASE("a decoder that is too slow: the queue of whole frames has a limit")
{
    VideoDepacketizer d(VideoCodec::Vp8);
    Sender s;
    std::size_t most = 0;
    std::uint64_t taken = 0;
    // 50 frames come, 20 are taken, again and again. A key frame comes when it is asked for, 10 frames later.
    int asked = 0;
    for (int i = 0; i < 10'000; ++i)
    {
        asked = d.needKeyFrame() ? asked + 1 : 0;
        push(d, s.frame(vp8Payloads(vp8Frame(i == 0 || asked == 10, 2000), 1000)));
        most = std::max(most, d.ready());
        if (i % 50 < 20 && d.pop())
        {
            ++taken;
        }
    }
    CHECK(most <= 30);
    CHECK(taken > 2000); // it goes on
    CHECK(d.stats().overflows > 10);
    CHECK(d.stats().frames + d.stats().dropped >= 10'000);

    // Big frames: the memory counts, not only the number.
    VideoDepacketizer big(VideoCodec::Vp8);
    std::size_t bytes = 0;
    for (int i = 0; i < 20; ++i)
    {
        push(big, s.frame(vp8Payloads(vp8Frame(true, 3'000'000), 1000)));
    }
    while (auto const frame = big.pop())
    {
        bytes += frame->data.size();
    }
    CHECK(bytes <= 16U * 1024 * 1024);
    CHECK(bytes >= 3'000'000);
}

TEST_CASE("another numbering starts again without a wait")
{
    VideoDepacketizer d(VideoCodec::Vp8);
    Sender s;
    push(d, s.frame(vp8Payloads(vp8Frame(true, 500), 1000)));
    CHECK(d.pop());
    s.sequence = 20000;
    push(d, s.frame(vp8Payloads(vp8Frame(true, 500), 1000)));
    CHECK(d.pop());
}

TEST_CASE("padding packets count and carry nothing")
{
    VideoDepacketizer d(VideoCodec::Vp8);
    Sender s;
    push(d, s.frame(vp8Payloads(vp8Frame(true, 500), 1000)));
    auto padding = s.frame({Bytes{}});
    padding[0].header.marker = false;
    push(d, padding);
    push(d, s.frame(vp8Payloads(vp8Frame(false, 500), 1000)));
    CHECK(d.pop());
    CHECK(d.pop());
    CHECK(d.stats().malformed == 0);
}

TEST_CASE("the rotation stays until another one comes")
{
    VideoDepacketizer d(VideoCodec::Vp8);
    Sender s;
    push(d, s.frame(vp8Payloads(vp8Frame(true, 500), 1000))[0], 0, 90);
    push(d, s.frame(vp8Payloads(vp8Frame(false, 500), 1000)));
    push(d, s.frame(vp8Payloads(vp8Frame(false, 500), 1000))[0], 0, 0);
    CHECK(d.pop()->rotation == 90);
    CHECK(d.pop()->rotation == 90);
    CHECK(d.pop()->rotation == 0);
}

TEST_CASE("H.264: STAP-A, FU-A and single NAL units")
{
    VideoDepacketizer d(VideoCodec::H264);
    Sender s;
    Bytes stap{0x78};
    for (auto const& nal : {kSps, kPps})
    {
        stap.push_back(static_cast<std::uint8_t>(nal.size() >> 8));
        stap.push_back(static_cast<std::uint8_t>(nal.size()));
        stap.insert(stap.end(), nal.begin(), nal.end());
    }
    auto const idr = slice(true, 3000);
    std::vector<Bytes> payloads{stap};
    for (auto const& p : packetizeH264({idr}, 1200))
    {
        payloads.push_back(p);
    }
    push(d, s.frame(payloads));
    auto const key = d.pop();
    REQUIRE(key);
    CHECK(key->key);
    CHECK(key->data == annexB({kSps, kPps, idr}));
    // Two slices, no marker bit: the next timestamp ends the picture.
    auto const a = slice(false, 100);
    auto const b = slice(false, 100, false);
    auto unmarked = s.frame({a, b});
    unmarked[1].header.marker = false;
    push(d, unmarked);
    CHECK_FALSE(d.pop());
    push(d, s.frame({a}));
    CHECK(d.pop()->data == annexB({a, b}));
    CHECK(d.pop()->data == annexB({a}));
}

TEST_CASE("H.264: a key frame needs its parameter sets and its first slice")
{
    VideoDepacketizer d(VideoCodec::H264);
    Sender s;
    push(d, s.frame({slice(true, 100)}));
    CHECK_FALSE(d.pop());
    CHECK(d.needKeyFrame());
    // The sets in a unit of their own: the next key frame gets them.
    push(d, s.frame({kSps, kPps}));
    CHECK_FALSE(d.pop());
    push(d, s.frame({slice(true, 100, false)}));
    CHECK_FALSE(d.pop()); // begins in the middle of the picture
    push(d, s.frame({slice(true, 100)}));
    CHECK(d.pop()->data == annexB({kSps, kPps, slice(true, 100)}));
}

TEST_CASE("H.264: broken fragments and aggregates are refused")
{
    auto const fu = packetizeH264({slice(true, 3000)}, 1200);
    REQUIRE(fu.size() == 3);
    for (auto const& payloads : std::vector<std::vector<Bytes>>{
             {fu[1], fu[2]},                       // no start
             {fu[0], fu[1]},                       // no end
             {fu[0], fu[0], fu[2]},                // two starts
             {fu[0], slice(true, 50)},             // another unit in between
             {Bytes{0x7c, 0xC5, 1}},               // start and end in one
             {Bytes{0x7c, 0x85}},                  // no data
             {Bytes{0x78, 0, 5, 0x65, 0x88}},      // longer than the packet
             {Bytes{0x78, 0}},                     // cut off
             {Bytes{0x78, 0, 0}},                  // empty unit
             {Bytes{0x79, 0, 0, 0, 1, 0x65}},      // STAP-B is not in mode 1
             {Bytes{0x00, 1, 2}}})
    {
        VideoDepacketizer d(VideoCodec::H264);
        Sender s;
        push(d, s.frame({kSps, kPps, slice(true, 100)}));
        REQUIRE(d.pop());
        push(d, s.frame(payloads));
        CHECK_FALSE(d.pop());
        CHECK(d.stats().malformed >= 1);
        CHECK(d.needKeyFrame());
        push(d, s.frame({slice(true, 100)}));
        CHECK(d.pop());
    }
}

TEST_CASE("a decoder error drops everything up to the next key frame")
{
    VideoDepacketizer d(VideoCodec::Vp8);
    Sender s;
    push(d, s.frame(vp8Payloads(vp8Frame(true, 500), 1000)));
    push(d, s.frame(vp8Payloads(vp8Frame(false, 500), 1000)));
    CHECK(d.ready() == 2);
    d.requireKeyFrame();
    CHECK(d.ready() == 0);
    push(d, s.frame(vp8Payloads(vp8Frame(false, 500), 1000)));
    CHECK_FALSE(d.pop());
    push(d, s.frame(vp8Payloads(vp8Frame(true, 500), 1000)));
    CHECK(d.pop());
}

// Random, cut and changed packets through every parser that sees data from the network. It finds nothing
// by itself: run it in a build with TTB_SANITIZE=ON, TTB_FUZZ_ROUNDS times as long.
TEST_CASE("parsers with random input")
{
    char const* const rounds = std::getenv("TTB_FUZZ_ROUNDS");
    int const count = 20'000 * (rounds == nullptr ? 1 : std::max(1, std::atoi(rounds)));
    std::mt19937 rng(20261230);
    auto const below = [&](unsigned n) { return static_cast<unsigned>(rng() % n); };
    for (auto const codec : {VideoCodec::Vp8, VideoCodec::H264})
    {
        VideoDepacketizer d(codec, 20);
        Sender s;
        std::int64_t ms = 0;
        std::uint64_t frames = 0;
        for (int i = 0; i < count; ++i)
        {
            ms += below(8);
            bool const key = below(10) == 0;
            std::vector<Bytes> payloads;
            if (codec == VideoCodec::Vp8)
            {
                payloads = vp8Payloads(vp8Frame(key, 10 + below(3000)), 200 + below(1000));
            }
            else
            {
                payloads = key ? packetizeH264({kSps, kPps, slice(true, 2 + below(3000))}) : packetizeH264({slice(false, 2 + below(3000))});
            }
            auto packets = s.frame(payloads);
            for (auto& p : packets)
            {
                auto wire = buildRtp(p.header, p.payload.data(), p.payload.size());
                switch (below(40))
                {
                case 0:
                    wire.resize(below(static_cast<unsigned>(wire.size()) + 1));
                    break;
                case 1:
                    wire[below(static_cast<unsigned>(wire.size()))] = static_cast<std::uint8_t>(rng());
                    break;
                case 2:
                    for (auto& b : wire)
                    {
                        b = static_cast<std::uint8_t>(rng());
                    }
                    wire[0] = static_cast<std::uint8_t>(0x80 | (wire[0] & 0x3f));
                    break;
                case 3:
                    continue; // lost
                default:
                    break;
                }
                // A copy of the exact size: a read behind the end shows.
                Bytes const exact(wire.begin(), wire.end());
                rtpExtension(exact.data(), exact.size(), 1 + static_cast<int>(below(14)));
                parseSenderReport(exact.data(), exact.size(), rng());
                std::uint8_t const* payload = nullptr;
                std::size_t size = 0;
                if (auto const header = parseRtp(exact.data(), exact.size(), &payload, &size))
                {
                    Bytes const only(payload, payload + size);
                    d.push(*header, only.data(), only.size(), ms, static_cast<int>(below(4)) * 90);
                }
            }
            d.poll(ms);
            d.takeMissing(ms);
            while (auto const frame = d.pop())
            {
                ++frames;
                CHECK_FALSE(frame->data.empty());
            }
        }
        CHECK(frames > static_cast<std::uint64_t>(count) / 20); // it still works in between
    }
}

TEST_CASE("RTP header extensions")
{
    // One-byte form: id 3 with 3 bytes, padding, id 8 with 1 byte.
    Bytes p{0x90, 100, 0, 1, 0, 0, 0, 1, 0, 0, 0, 2, 0xBE, 0xDE, 0, 2, 0x32, 1, 2, 3, 0, 0x80, 0x02, 0, 0xAA};
    CHECK(rtpExtension(p.data(), p.size(), 8) == 2);
    CHECK(rtpExtension(p.data(), p.size(), 3) == 1);
    CHECK_FALSE(rtpExtension(p.data(), p.size(), 4));
    CHECK_FALSE(rtpExtension(p.data(), 20, 8));
    // Two-byte form.
    Bytes const q{0x90, 100, 0, 1, 0, 0, 0, 1, 0, 0, 0, 2, 0x10, 0x00, 0, 2, 5, 0, 8, 1, 3, 0, 0, 0};
    CHECK(rtpExtension(q.data(), q.size(), 8) == 3);
    CHECK_FALSE(rtpExtension(q.data(), q.size(), 5));
    p[0] = 0x80;
    CHECK_FALSE(rtpExtension(p.data(), p.size(), 8));
}

TEST_CASE("RTCP: sender report in, picture loss and NACK out")
{
    Bytes report(28 + 8, 0);
    report[0] = 0x80;
    report[1] = 200;
    report[3] = 6;
    report[7] = 9;      // SSRC 9
    report[11] = 10;    // 10 s
    report[12] = 0x80;  // and a half
    report[19] = 77;    // RTP time 77
    report[28] = 0x81;
    report[29] = 202;
    report[31] = 1;
    auto const sr = parseSenderReport(report.data(), report.size(), 9);
    REQUIRE(sr);
    CHECK(sr->ntpNs == 10'500'000'000);
    CHECK(sr->rtp == 77);
    CHECK_FALSE(parseSenderReport(report.data(), report.size(), 8));
    CHECK_FALSE(parseSenderReport(report.data(), 27, 9));

    auto const pli = buildRtcpPli(1, 2);
    CHECK(pli == Bytes{0x80, 201, 0, 1, 0, 0, 0, 1, 0x81, 206, 0, 2, 0, 0, 0, 1, 0, 0, 0, 2});
    auto const nack = buildRtcpNack(1, 2, {65535, 0, 16, 40});
    CHECK(Bytes(nack.begin() + 8, nack.end()) == Bytes{0x81, 205, 0, 5, 0, 0, 0, 1, 0, 0, 0, 2, 0xff, 0xff, 0, 1, 0, 16, 0, 0, 0, 40, 0, 0});
}
