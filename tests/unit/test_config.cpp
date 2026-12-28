#include "config/config.hpp"
#include "config/store.hpp"

#include <doctest/doctest.h>

#include <fstream>
#include <iterator>

#include <sys/stat.h>
#include <unistd.h>

using namespace ttb;

TEST_CASE("env defaults and platform names")
{
    ConfigError err;
    auto const c = parseEnv({{"NMOS_HOST_ADDRESS", "10.1.2.3"}, {"TALKTOME_URL", "https://ttm.example:8443/"}}, err);
    CHECK(err.empty());
    CHECK(c.webPort == 8210);
    CHECK(c.nmosPort == 3310);
    CHECK(c.talktomeUrl == "https://ttm.example:8443");
    CHECK(c.eventsMode == EventsMode::Auto);
    CHECK(c.pollMs == 250);
    CHECK(c.configDir == "/config");
    CHECK(c.mxlDomainScanPath == "/Volumes/mxl");
    CHECK(c.shutdownTimeoutS == 10);
    CHECK(c.talktomeTlsVerify);
}

TEST_CASE("env errors are collected")
{
    ConfigError err;
    parseEnv({{"WEB_PORT", "x"}, {"TALKTOME_EVENTS", "push"}, {"NMOS_HOST_ADDRESS", "host.local"}, {"RTP_PORT_MIN", "42000"}, {"RTP_PORT_MAX", "41000"}}, err);
    CHECK(err.messages.size() == 4);
}

TEST_CASE("port clash between web and NMOS websocket")
{
    ConfigError err;
    parseEnv({{"NMOS_HOST_ADDRESS", "10.1.2.3"}, {"WEB_PORT", "3311"}}, err);
    CHECK_FALSE(err.empty());
}

TEST_CASE("API key file wins over the variable")
{
    ConfigError err;
    auto const c = parseEnv({{"NMOS_HOST_ADDRESS", "10.1.2.3"}, {"TALKTOME_API_KEY", "a"}, {"TALKTOME_API_KEY_FILE", "/nonexistent/key"}}, err);
    CHECK_FALSE(err.empty()); // the file is unreadable
    CHECK(c.talktomeApiKey.empty());
}

TEST_CASE("bridge.json round trip, no secrets")
{
    ConfigError err;
    auto s = parseSettings("", 3, err);
    CHECK(err.empty());
    REQUIRE(s.channels.size() == 3);
    s.bridgeId = "b1";
    s.channels[1].label = "IFB";
    s.channels[1].audioChannels = {3};
    s.channels[1].noInput = NoInputMode::Pause;
    s.tallyProductionId = 2;
    s.tally = {{4, "cam4"}, {1, "cam1"}};
    auto const text = settingsJson(s);
    CHECK(text.find("token") == std::string::npos);
    CHECK(text.find("api_key") == std::string::npos);
    auto const back = parseSettings(text, 3, err);
    CHECK(err.empty());
    CHECK(back.bridgeId == "b1");
    CHECK(back.channels[1].label == "IFB");
    CHECK(back.channels[1].audioChannels == std::vector<int>{3});
    CHECK(back.channels[1].noInput == NoInputMode::Pause);
    REQUIRE(back.tally.size() == 2);
    CHECK(back.tally[0].user == "cam4");
    CHECK(back.tallyProductionId == 2);
}

TEST_CASE("bridge.json validation")
{
    ConfigError err;
    parseSettings(R"({"channels":[{"number":1,"audio_channels":[1,2,3]}],"tally":{"mappings":[{"index":-1,"user":""}]}})", 2, err);
    CHECK(err.messages.size() == 2);
    ConfigError bad;
    parseSettings("not json", 2, bad);
    CHECK_FALSE(bad.empty());
}

TEST_CASE("channel count follows CHANNELS")
{
    ConfigError err;
    auto s = parseSettings(R"({"channels":[{"number":1,"label":"A"},{"number":5,"label":"E"}]})", 2, err);
    REQUIRE(s.channels.size() == 2);
    CHECK(s.channels[0].label == "A");
    CHECK(s.channels[1].number == 2);
    CHECK(s.channels[1].label.empty());
}

TEST_CASE("bridge.json: the sender ids of the connections are kept")
{
    BridgeSettings s;
    s.channels.emplace_back();
    s.channels[0].number = 1;
    s.channels[0].audioSenderId = "a-sender";
    s.channels[0].videoSenderId = "v-sender";
    ConfigError error;
    auto const back = parseSettings(settingsJson(s), 1, error);
    CHECK(error.empty());
    CHECK(back.channels.at(0).audioSenderId == "a-sender");
    CHECK(back.channels.at(0).videoSenderId == "v-sender");
}

TEST_CASE("settings store: a failed save keeps the good file, a start with a known id writes nothing")
{
    char dir[] = "/tmp/ttb-store-XXXXXX";
    REQUIRE(::mkdtemp(dir) != nullptr);
    auto const file = std::string(dir) + "/bridge.json";
    auto const blocked = file + ".tmp";
    auto text = [&] { std::ifstream in(file); return std::string(std::istreambuf_iterator<char>(in), {}); };
    std::string error;
    SettingsStore store(dir, 1);
    REQUIRE(store.load(&error));
    auto const good = text();
    REQUIRE(good.find(store.get().bridgeId) != std::string::npos);

    // A directory in the place of the temp file: no write can succeed.
    REQUIRE(::mkdir(blocked.c_str(), 0755) == 0);
    CHECK_FALSE(store.update([](BridgeSettings& s) { s.channels[0].label = "new"; }, &error));
    CHECK_FALSE(error.empty());
    CHECK(text() == good);
    SettingsStore again(dir, 1);
    CHECK(again.load(&error));
    CHECK(again.get().bridgeId == store.get().bridgeId);

    ::rmdir(blocked.c_str());
    ::unlink(file.c_str());
    ::rmdir(dir);
}
