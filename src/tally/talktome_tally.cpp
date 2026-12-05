#include "tally/talktome_tally.hpp"

#include <algorithm>

namespace ttb
{
IndexTally tallyOf(TallyUpdate const& u)
{
    // TSL 5.0 tally values: 0 off, 1 red, 2 green, 3 amber.
    IndexTally t;
    for (int const v : {u.lh, u.rh, u.text})
    {
        t.pgm = t.pgm || v == 1 || v == 3;
        t.prv = t.prv || v == 2 || v == 3;
    }
    return t;
}

BusUsers selectUsers(std::vector<TallyMapping> const& mappings, std::map<int, IndexTally> const& state)
{
    BusUsers out;
    for (auto const& m : mappings)
    {
        auto const it = state.find(m.index);
        if (it != state.end() && it->second.pgm)
        {
            out.pgm = m.user;
            break;
        }
    }
    for (auto const& m : mappings)
    {
        auto const it = state.find(m.index);
        if (it != state.end() && it->second.prv && m.user != out.pgm)
        {
            out.prv = m.user;
            break;
        }
    }
    return out;
}

void TalkToMeTally::setMappings(std::vector<TallyMapping> mappings, int productionId)
{
    std::lock_guard const lock(mu_);
    bool const productionChanged = productionId != productionId_;
    mappings_ = std::move(mappings);
    productionId_ = productionId;
    auto const next = selectUsers(mappings_, state_);
    if (productionChanged)
    {
        dirtyPgm_ = dirtyPrv_ = true;
    }
    dirtyPgm_ = dirtyPgm_ || next.pgm != wanted_.pgm;
    dirtyPrv_ = dirtyPrv_ || next.prv != wanted_.prv;
    wanted_ = next;
}

void TalkToMeTally::apply(TslMessage const& message)
{
    std::lock_guard const lock(mu_);
    ++messages_;
    for (auto const& d : message.displays)
    {
        state_[d.index] = tallyOf(d);
    }
    auto const next = selectUsers(mappings_, state_);
    if (next.pgm != wanted_.pgm)
    {
        dirtyPgm_ = true;
        holdPgmUntil_ = 0;
    }
    if (next.prv != wanted_.prv)
    {
        dirtyPrv_ = true;
        holdPrvUntil_ = 0;
    }
    wanted_ = next;
}

void TalkToMeTally::resendAll()
{
    std::lock_guard const lock(mu_);
    dirtyPgm_ = dirtyPrv_ = true;
}

std::vector<TalkToMeTally::Send> TalkToMeTally::pending(std::int64_t nowMs)
{
    std::lock_guard const lock(mu_);
    std::vector<Send> out;
    if (mappings_.empty())
    {
        // No mapping: the bridge is not a tally source and leaves TalkToMe's tally alone.
        dirtyPgm_ = dirtyPrv_ = false;
        return out;
    }
    // PGM first: a user moving from PRV to PGM must leave PRV after it is on PGM, never be on both.
    if (dirtyPgm_ && nowMs >= holdPgmUntil_)
    {
        out.push_back({"pgm", wanted_.pgm, productionId_});
        dirtyPgm_ = false;
    }
    if (dirtyPrv_ && nowMs >= holdPrvUntil_)
    {
        out.push_back({"prv", wanted_.prv, productionId_});
        dirtyPrv_ = false;
    }
    return out;
}

void TalkToMeTally::sent(Send const& send, std::string const& reason, std::int64_t nowMs)
{
    std::lock_guard const lock(mu_);
    bool const pgm = send.bus == "pgm";
    if (reason.empty())
    {
        (pgm ? confirmed_.pgm : confirmed_.prv) = send.user;
        return;
    }
    ++refused_[reason];
    // Not delivered or refused: send again later (1 s when TalkToMe was unreachable, else 10 s),
    // unless a newer state is sent before.
    (pgm ? dirtyPgm_ : dirtyPrv_) = true;
    (pgm ? holdPgmUntil_ : holdPrvUntil_) = nowMs + (reason == "unreachable" ? 1000 : 10000);
}

TalkToMeTally::Snapshot TalkToMeTally::snapshot() const
{
    std::lock_guard const lock(mu_);
    return {wanted_, confirmed_, productionId_, mappings_, state_, refused_, messages_};
}

std::string tallyRefusalReason(int status, std::string const& error)
{
    if (status == 0)
    {
        return "unreachable";
    }
    if (status == 404)
    {
        return error.find("Production") != std::string::npos ? "unknown_production" : "unknown_user";
    }
    if (status == 400 && error.find("member") != std::string::npos)
    {
        return "not_in_production";
    }
    return "http_" + std::to_string(status);
}
} // namespace ttb
