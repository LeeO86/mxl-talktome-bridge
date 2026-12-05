#include "bridge/volume.hpp"
#include "util/jsonutil.hpp"

#include <doctest/doctest.h>

using namespace ttb;

TEST_CASE("volume key: conference or feed of the producer, else the speaking user; default 0.9")
{
    VolumeBook book(7);
    CHECK(book.gainFor("talk", 0, 12) == doctest::Approx(0.9));
    book.set("conference", 3, 0.5, false);
    book.set("user", 12, 0.2, false);
    CHECK(book.gainFor("conference", 3, 12) == doctest::Approx(0.5)); // via the conference
    CHECK(book.gainFor("user", 7, 12) == doctest::Approx(0.2));       // direct user talk
    CHECK(book.gainFor("talk", 0, 12) == doctest::Approx(0.2));       // a bridge talker
    book.set("feed", 4, 1.5, true);
    CHECK(book.gainFor("feed", 4, 0) == 0.0F); // muted (and 1.5 clamped to 1)
}

TEST_CASE("commands: step clamped, range 0-1, mute toggle")
{
    VolumeBook book(7);
    auto s = book.command("volume-up", "conference", 3, 0.5);
    REQUIRE(s);
    CHECK(s->volume == doctest::Approx(1.0)); // 0.9 + 0.5 clamped
    s = book.command("volume-down", "conference", 3, 0);
    CHECK(s->volume == doctest::Approx(0.9)); // default step 0.1
    s = book.command("mute-toggle", "conference", 3, 0);
    CHECK(s->muted);
    CHECK(book.gainFor("conference", 3, 1) == 0.0F);
    CHECK_FALSE(book.command("volume-up", "guest", 3, 0.1));
    CHECK_FALSE(book.command("louder", "user", 3, 0.1));
}

TEST_CASE("remote panel: member level, listen exclusion, stopped feed")
{
    VolumeBook book(7);
    std::string err;
    book.setPanelSettings(json::parse(R"({"revision":3,"storage":{
        "conferenceMemberLevels:user:7":"{\"3\":{\"12\":0.5}}",
        "conferenceListenExclusions:user:7":"{\"3\":[13]}",
        "stoppedFeeds:user:7":"{\"feed-4\":true}"}})", &err));
    REQUIRE(err.empty());
    CHECK(book.gainFor("conference", 3, 12) == doctest::Approx(0.45)); // 0.9 × 0.5
    CHECK(book.gainFor("conference", 3, 13) == 0.0F);                  // excluded
    CHECK(book.gainFor("conference", 3, 14) == doctest::Approx(0.9));
    CHECK(book.gainFor("feed", 4, 0) == 0.0F);
    CHECK(book.gainFor("feed", 5, 0) == doctest::Approx(0.9));
}
