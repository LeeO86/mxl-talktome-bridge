#pragma once

#include "config/config.hpp"
#include "tally/tsl.hpp"

#include <cstdint>
#include <limits>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace ttb
{
// The TSL state of one index: on PGM (red, or amber) and/or on PRV (green, or amber), from any of
// the message's LH, RH and text tallies.
struct IndexTally
{
    bool pgm = false;
    bool prv = false;
};

IndexTally tallyOf(TallyUpdate const& update);

// F12 selection: PGM = the first mapping (in configured order) whose index is on PGM; PRV = the
// first mapping on PRV whose user is not the PGM user. "" = nobody.
struct BusUsers
{
    std::string pgm;
    std::string prv;
    bool operator==(BusUsers const&) const = default;
};
BusUsers selectUsers(std::vector<TallyMapping> const& mappings, std::map<int, IndexTally> const& state);

// Keeps the TSL state, works out the PGM/PRV users, and tells the bridge what to send. Sending is
// done by the bridge thread (blocking HTTP); this class only decides.
class TalkToMeTally
{
public:
    void setMappings(std::vector<TallyMapping> mappings, int productionId);
    void apply(TslMessage const& message);
    // Marks both buses as unsent (after every announce or reconnect: TalkToMe keeps tally in memory).
    void resendAll();

    struct Send
    {
        std::string bus; // "pgm" or "prv"
        std::string user;
        int productionId = 0;
    };
    // What has to be sent now (changed or marked buses). A bus whose last send was refused is
    // held for 10 s, then sent again (the user may exist by then, e.g. after a TalkToMe restart).
    std::vector<Send> pending(std::int64_t nowMs = std::numeric_limits<std::int64_t>::max());
    // Records the result of a send; `reason` "" on success, else the refusal reason.
    void sent(Send const& send, std::string const& reason, std::int64_t nowMs = 0);

    struct Snapshot
    {
        BusUsers wanted;
        BusUsers confirmed;
        int productionId = 0;
        std::vector<TallyMapping> mappings;
        std::map<int, IndexTally> state;
        std::map<std::string, std::uint64_t> refused; // reason → count
        std::uint64_t messages = 0;
    };
    [[nodiscard]] Snapshot snapshot() const;

private:
    mutable std::mutex mu_;
    std::vector<TallyMapping> mappings_;
    int productionId_ = 0;
    std::map<int, IndexTally> state_;
    BusUsers wanted_;
    BusUsers confirmed_;
    bool dirtyPgm_ = true;
    bool dirtyPrv_ = true;
    std::int64_t holdPgmUntil_ = 0;
    std::int64_t holdPrvUntil_ = 0;
    std::map<std::string, std::uint64_t> refused_;
    std::uint64_t messages_ = 0;
};

// The refusal reason of a /cut-camera answer (F12 counts them): unknown_user, unknown_production,
// not_in_production, unreachable or http_<status>.
std::string tallyRefusalReason(int status, std::string const& error);
} // namespace ttb
