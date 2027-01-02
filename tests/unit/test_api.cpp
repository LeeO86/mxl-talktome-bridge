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

TEST_CASE("feed video: producer kind, codec, retransmissions and orientation")
{
    std::string err;
    auto const p = parseProducer(json::parse(R"({"peerId":"p","producerId":"v1","kind":"video","appData":{"type":"feed","id":3,"mediaKind":"video"},"speakerName":"Comm cam"})", &err));
    CHECK(p.video);
    CHECK(p.appType == "feed");
    CHECK(p.appId == 3);
    CHECK_FALSE(parseProducer(json::parse(R"({"producerId":"a1","kind":"audio"})", &err)).video);
    auto const c = parseConsumer(json::parse(R"({"id":"c1","producerId":"v1","kind":"video","rtpParameters":{
      "codecs":[{"mimeType":"video/VP8","payloadType":101,"clockRate":90000,"parameters":{},"rtcpFeedback":[{"type":"nack","parameter":""}]},
                {"mimeType":"video/rtx","payloadType":102,"clockRate":90000,"parameters":{"apt":101}}],
      "headerExtensions":[{"uri":"urn:ietf:params:rtp-hdrext:sdes:mid","id":1},{"uri":"urn:3gpp:video-orientation","id":8}],
      "encodings":[{"ssrc":4000000001,"rtx":{"ssrc":4000000002}}]},"transport":{"ip":"203.0.113.5","port":40124}})", &err));
    CHECK(err.empty());
    CHECK(c.mimeType == "video/VP8");
    CHECK(c.payloadType == 101);
    CHECK(c.ssrc == 4000000001U);
    CHECK(c.rtxPayloadType == 102);
    CHECK(c.rtxSsrc == 4000000002U);
    CHECK(c.orientationId == 8);
}

TEST_CASE("media address: IPv4 literal or DNS name")
{
    CHECK(resolveIpv4("203.0.113.5") == "203.0.113.5");
    CHECK(resolveIpv4("localhost") == "127.0.0.1");
    CHECK(resolveIpv4("") == "");
    CHECK(resolveIpv4("no-such-host.invalid") == "");
}

TEST_CASE("companion productions and users (id + name lists)")
{
    std::string err;
    auto const config = json::parse(R"({"version":1,"productions":[{"id":3,"name":"Show A"},{"id":0,"name":"bad"},{"id":7,"name":""},{"id":9,"name":"Show B"}]})", &err);
    auto const productions = parseNamedIds(config, "productions");
    REQUIRE(productions.size() == 2);
    CHECK(productions[0].id == 3);
    CHECK(productions[0].name == "Show A");
    CHECK(productions[1].name == "Show B");
    CHECK(parseNamedIds(json::parse(R"({"version":1,"productions":[]})", &err), "productions").empty());
    CHECK(parseNamedIds(json::parse(R"({"version":1})", &err), "productions").empty());
    auto const users = parseNamedIds(json::parse(R"([{"id":2,"name":"alpha","state":{}},{"id":3,"name":"bravo"}])", &err), "");
    REQUIRE(users.size() == 2);
    CHECK(users[1].name == "bravo");
}

TEST_CASE("JSON: deep nesting is refused, brackets in strings do not count")
{
    std::string err;
    CHECK(json::parse(std::string(100'000, '['), &err).is<picojson::null>());
    CHECK_FALSE(err.empty());
    json::parse(std::string(64, '[') + std::string(64, ']'), &err);
    CHECK(err.empty());
    json::parse(std::string(65, '[') + std::string(65, ']'), &err);
    CHECK_FALSE(err.empty());
    auto const text = json::parse("{\"a\":\"\\\"" + std::string(100, '[') + "\"}", &err);
    CHECK(err.empty());
    CHECK(json::fieldString(text, "a").size() == 101);
}
