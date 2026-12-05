#pragma once

#include <picojson/picojson.h>

#include <map>
#include <optional>
#include <string>

namespace ttb
{
// The volume of one target (user, conference or feed) as TalkToMe keeps it per bridge user.
struct TargetVolume
{
    double volume = 0.9; // TalkToMe's bridge client default
    bool muted = false;
};

// Per-talker playout gain of one user port, as TalkToMe's own bridge client works it out
// (bridge-client/src/app.js: getManagedOutputAudioState, getManagedPanelOutputState):
// - a talker that reaches the port through a conference (its producer's appData is
//   {type: conference, id}) or a feed takes that conference's or feed's volume; any other talker
//   takes the volume of its user (speakerUserId);
// - no stored volume = 0.9; volumes stay within 0–1;
// - inside a conference, the remote panel's member level (0–1) scales a member, and a member on
//   the panel's listen exclusion list is muted; a feed the panel stopped is muted.
class VolumeBook
{
public:
    explicit VolumeBook(int portUserId = 0) : userId_(portUserId) {}

    void clear();
    // The remote panel settings of the bridge user ({revision, storage}); storage values are JSON
    // strings (conferenceMemberLevels:user:<id>, conferenceListenExclusions:user:<id>,
    // stoppedFeeds:user:<id>).
    void setPanelSettings(picojson::value const& settings);
    [[nodiscard]] picojson::value panelSettings() const { return panel_; }
    void set(std::string const& type, int id, double volume, bool muted);
    // volume-up / volume-down (step 0.01–1, default 0.1) / mute-toggle. Nothing for an unknown
    // target type or action; the new state otherwise.
    std::optional<TargetVolume> command(std::string const& action, std::string const& type, int id, double step);
    // The gain for a talker (0 = muted).
    [[nodiscard]] float gainFor(std::string const& appType, int appId, int speakerUserId) const;
    // TalkToMe's audioStates list for a panel report.
    [[nodiscard]] picojson::value audioStates() const;

private:
    [[nodiscard]] picojson::value storageJson(std::string const& key) const;

    int userId_;
    std::map<std::string, TargetVolume> states_; // "conference:3" → volume
    picojson::value panel_;
};

// "user:12" for a valid target type (user, conference, feed), else "".
std::string targetKey(std::string const& type, int id);
} // namespace ttb
