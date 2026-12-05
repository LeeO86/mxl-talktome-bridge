#include "tally/talktome_tally.hpp"

#include <doctest/doctest.h>

using namespace ttb;

namespace
{
TslMessage msg(std::vector<std::pair<int, int>> const& indexRh)
{
    TslMessage m;
    for (auto const& [index, rh] : indexRh)
    {
        TallyUpdate u;
        u.index = index;
        u.rh = rh;
        m.displays.push_back(u);
    }
    return m;
}
} // namespace

TEST_CASE("PGM wins in configured order, PRV skips the PGM user")
{
    std::vector<TallyMapping> const maps{{3, "cam3"}, {1, "cam1"}, {2, "cam1"}};
    std::map<int, IndexTally> state{{1, {true, false}}, {3, {true, false}}, {2, {false, true}}};
    auto const users = selectUsers(maps, state);
    CHECK(users.pgm == "cam3");
    CHECK(users.prv == "cam1");
    state[3] = {false, false};
    auto const next = selectUsers(maps, state);
    CHECK(next.pgm == "cam1");
    CHECK(next.prv.empty()); // index 2 is the same user as PGM
}

TEST_CASE("amber counts for both buses")
{
    TallyUpdate u;
    u.text = 3;
    auto const t = tallyOf(u);
    CHECK(t.pgm);
    CHECK(t.prv);
}

TEST_CASE("send only on change, resend after announce, clear with empty user")
{
    TalkToMeTally t;
    t.setMappings({{0, "cam1"}, {1, "cam2"}}, 7);
    auto first = t.pending(); // initial state: both buses cleared once
    REQUIRE(first.size() == 2);
    CHECK(first[0].user.empty());
    CHECK(first[0].productionId == 7);
    t.apply(msg({{0, 1}, {1, 2}}));
    auto changed = t.pending();
    REQUIRE(changed.size() == 2);
    CHECK(changed[0].bus == "pgm");
    CHECK(changed[0].user == "cam1");
    CHECK(changed[1].user == "cam2");
    t.apply(msg({{0, 1}, {1, 2}}));
    CHECK(t.pending().empty());
    t.resendAll();
    CHECK(t.pending().size() == 2);
    t.apply(msg({{0, 0}}));
    auto cleared = t.pending();
    REQUIRE(cleared.size() == 1);
    CHECK(cleared[0].bus == "pgm");
    CHECK(cleared[0].user.empty());
}

TEST_CASE("no mappings: TalkToMe tally is left alone")
{
    TalkToMeTally t;
    t.apply(msg({{0, 1}}));
    CHECK(t.pending().empty());
}

TEST_CASE("refusal reasons")
{
    CHECK(tallyRefusalReason(404, "User not found") == "unknown_user");
    CHECK(tallyRefusalReason(404, "Production not found") == "unknown_production");
    CHECK(tallyRefusalReason(400, "User is not a member of this production") == "not_in_production");
    CHECK(tallyRefusalReason(0, "timeout") == "unreachable");
    CHECK(tallyRefusalReason(500, "x") == "http_500");
}

TEST_CASE("a refused send is retried after 10 s, an unreachable one after 1 s")
{
    TalkToMeTally t;
    t.setMappings({{0, "cam1"}}, 0);
    t.apply(msg({{0, 1}}));
    auto sends = t.pending(1000);
    REQUIRE(sends.size() == 2);
    t.sent(sends[0], "unknown_user", 1000);
    t.sent(sends[1], "", 1000);
    CHECK(t.pending(5000).empty());
    auto again = t.pending(11000);
    REQUIRE(again.size() == 1);
    CHECK(again[0].user == "cam1");
    t.sent(again[0], "unreachable", 11000);
    CHECK(t.pending(11500).empty());
    CHECK(t.pending(12001).size() == 1);
}
