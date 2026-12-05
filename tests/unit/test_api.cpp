#include "ttm/api.hpp"
#include "util/jsonutil.hpp"
#include "util/net.hpp"

#include <doctest/doctest.h>

using namespace ttb;

TEST_CASE("TalkToMe runtime config (buildBridgeRuntimeConfig shape)")
{
    std::string err;
    auto const v = json::parse(R"({"bridgeId":"b","revision":"abc","ports":[
      {"id":"user-12","kind":"user","userId":12,"feedId":null,"label":"Cam 1","audioLevels":{"input":{"gainDb":-6,"muted":false},"output":{"gainDb":3,"muted":true}},
       "testToneHz":400,"enabled":true,"input":{"deviceId":"mxl:2:in","leftChannel":1,"rightChannel":2},"output":{"deviceId":"mxl:3:out","leftChannel":2,"rightChannel":1},
       "trigger":{"mode":"audio-level","targets":[{"type":"conference","id":4},{"type":"user","id":7}],"target":{"type":"conference","id":4},"thresholdDb":-40},
       "triggerTargets":[{"type":"conference","id":4,"name":"crew"}]},
      {"id":"feed-3","kind":"feed","userId":null,"feedId":3,"label":"PGM","enabled":true,"input":{"deviceId":"mxl:1:in","leftChannel":1,"rightChannel":2},"output":null,
       "videoSource":"webcam:recv:0123456789abcdef","videoAllowed":true}]})", &err);
    REQUIRE(err.empty());
    auto const c = parseTtmConfig(v);
    CHECK(c.revision == "abc");
    REQUIRE(c.ports.size() == 2);
    auto const& u = c.ports[0];
    CHECK(u.userId == 12);
    CHECK(u.inputDevice == "mxl:2:in");
    CHECK(u.outputDevice == "mxl:3:out");
    CHECK(u.outputLeft == 2);
    CHECK(u.triggerMode == "audio-level");
    REQUIRE(u.targets.size() == 2);
    CHECK(u.targets[1] == TalkTarget{"user", 7, ""});
    CHECK(u.targets[0].name == "crew");
    CHECK(u.thresholdDb == -40);
    CHECK(u.inputLevel.gainDb == -6);
    CHECK(u.outputLevel.muted);
    CHECK(u.testToneHz == 400);
    auto const& f = c.ports[1];
    CHECK(f.kind == "feed");
    CHECK(f.feedId == 3);
    CHECK(f.outputDevice.empty());
    CHECK(f.videoAllowed);
    CHECK(f.sessionKey() != u.sessionKey());
}

TEST_CASE("device ids")
{
    CHECK(channelOfDevice("mxl:3:in", "in") == 3);
    CHECK(channelOfDevice("mxl:12:out", "out") == 12);
    CHECK(channelOfDevice("mxl:3:in", "out") == 0);
    CHECK(channelOfDevice("cpal:3:in", "in") == 0);
    CHECK(channelOfDevice("mxl::in", "in") == 0);
    auto const id = videoSourceId("bridge-a", 2);
    CHECK(id.rfind("webcam:recv:", 0) == 0);
    CHECK(id.size() == 12 + 16);
    CHECK(id != videoSourceId("bridge-a", 3));
    CHECK(id == videoSourceId("bridge-a", 2));
}

TEST_CASE("events, producers and consumers")
{
    auto const e = parseEvent(R"({"id":"ev-1","event":"new-producer","payload":{"peerId":"p","producerId":"pr1","appData":{"type":"talk"},"speakerUserId":5,"speakerName":"Anna"},"at":"x"})");
    CHECK(e.id == "ev-1");
    CHECK(e.event == "new-producer");
    auto const p = parseProducer(e.payload);
    CHECK(p.producerId == "pr1");
    CHECK(p.speakerUserId == 5);
    CHECK(p.appType == "talk");
    std::string err;
    auto const c = parseConsumer(json::parse(R"({"id":"c1","producerId":"pr1","kind":"audio","rtpParameters":{"codecs":[{"mimeType":"audio/opus","payloadType":100,"clockRate":48000,"channels":2}],"encodings":[{"ssrc":3000000000}]},"transport":{"ip":"203.0.113.5","port":40123,"protocol":"udp","rtcpMux":true,"comedia":true}})", &err));
    CHECK(c.id == "c1");
    CHECK(c.ip == "203.0.113.5");
    CHECK(c.port == 40123);
    CHECK(c.payloadType == 100);
    CHECK(c.ssrc == 3000000000U);
}

TEST_CASE("media address: IPv4 literal or DNS name")
{
    CHECK(resolveIpv4("203.0.113.5") == "203.0.113.5");
    CHECK(resolveIpv4("localhost") == "127.0.0.1");
    CHECK(resolveIpv4("") == "");
    CHECK(resolveIpv4("no-such-host.invalid") == "");
}
