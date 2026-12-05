#include "bridge/volume.hpp"

#include "util/jsonutil.hpp"

#include <algorithm>

namespace ttb
{
std::string targetKey(std::string const& type, int id)
{
    if (type != "user" && type != "conference" && type != "feed")
    {
        return {};
    }
    return type + ":" + std::to_string(id);
}

void VolumeBook::clear()
{
    states_.clear();
    panel_ = picojson::value();
}

void VolumeBook::setPanelSettings(picojson::value const& settings)
{
    if (json::isObject(settings))
    {
        panel_ = settings;
    }
}

void VolumeBook::set(std::string const& type, int id, double volume, bool muted)
{
    auto const key = targetKey(type, id);
    if (!key.empty())
    {
        states_[key] = {std::clamp(volume, 0.0, 1.0), muted};
    }
}

std::optional<TargetVolume> VolumeBook::command(std::string const& action, std::string const& type, int id, double step)
{
    auto const key = targetKey(type, id);
    if (key.empty())
    {
        return std::nullopt;
    }
    auto const it = states_.find(key);
    TargetVolume state = it == states_.end() ? TargetVolume{} : it->second;
    double const s = std::clamp(step > 0 ? step : 0.1, 0.01, 1.0);
    if (action == "volume-up" || action == "volume-down")
    {
        state.volume = std::clamp(state.volume + (action == "volume-up" ? s : -s), 0.0, 1.0);
    }
    else if (action == "mute-toggle")
    {
        state.muted = !state.muted;
    }
    else
    {
        return std::nullopt;
    }
    states_[key] = state;
    return state;
}

picojson::value VolumeBook::storageJson(std::string const& key) const
{
    auto const storage = json::field(panel_, "storage");
    if (!storage)
    {
        return {};
    }
    auto const text = json::fieldString(*storage, key + ":user:" + std::to_string(userId_));
    if (text.empty())
    {
        return {};
    }
    std::string err;
    auto const value = json::parse(text, &err);
    return err.empty() ? value : picojson::value();
}

float VolumeBook::gainFor(std::string const& appType, int appId, int speakerUserId) const
{
    std::string key;
    if ((appType == "conference" || appType == "feed") && appId > 0)
    {
        key = targetKey(appType, appId);
    }
    else if (speakerUserId > 0)
    {
        key = targetKey("user", speakerUserId);
    }
    auto const it = states_.find(key);
    TargetVolume const state = it == states_.end() ? TargetVolume{} : it->second;
    double level = 1.0;
    bool muted = state.muted;
    if (appType == "conference" && appId > 0 && speakerUserId > 0)
    {
        auto const conf = std::to_string(appId);
        auto const excluded = storageJson("conferenceListenExclusions");
        if (auto const list = json::field(excluded, conf); list && list->is<picojson::array>())
        {
            for (auto const& v : list->get<picojson::array>())
            {
                if (v.is<double>() && static_cast<int>(v.get<double>()) == speakerUserId)
                {
                    muted = true;
                }
            }
        }
        auto const levels = storageJson("conferenceMemberLevels");
        if (auto const members = json::field(levels, conf))
        {
            level = std::clamp(json::fieldDouble(*members, std::to_string(speakerUserId), 1.0), 0.0, 1.0);
        }
    }
    if (appType == "feed" && appId > 0)
    {
        muted = muted || json::fieldBool(storageJson("stoppedFeeds"), "feed-" + std::to_string(appId), false);
    }
    return muted ? 0.0F : static_cast<float>(state.volume * level);
}

picojson::value VolumeBook::audioStates() const
{
    picojson::array list;
    for (auto const& [key, state] : states_)
    {
        auto const colon = key.find(':');
        picojson::object o;
        o["targetType"] = picojson::value(key.substr(0, colon));
        o["targetId"] = picojson::value(static_cast<double>(std::stoi(key.substr(colon + 1))));
        o["volume"] = picojson::value(state.volume);
        o["muted"] = picojson::value(state.muted);
        list.emplace_back(o);
    }
    return picojson::value(list);
}
} // namespace ttb
