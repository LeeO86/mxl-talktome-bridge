#include "config/store.hpp"

#include "util/uuid.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <fstream>
#include <random>
#include <sstream>

namespace ttb
{
namespace
{
bool readFile(std::string const& path, std::string* text)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
    {
        return false;
    }
    std::stringstream buffer;
    buffer << in.rdbuf();
    *text = buffer.str();
    return true;
}

std::string trim(std::string text)
{
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' '))
    {
        text.pop_back();
    }
    return text;
}

std::string randomUuid()
{
    std::random_device rd;
    std::string seed;
    for (int i = 0; i < 4; ++i)
    {
        seed += std::to_string(rd());
    }
    return uuidV5(kUuidNamespaceUrl, "mxl-talktome-bridge/" + seed);
}
} // namespace

bool writeFileAtomic(std::string const& path, std::string const& text, unsigned mode, std::string* error)
{
    auto const tmp = path + ".tmp";
    int const fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode);
    if (fd < 0)
    {
        if (error != nullptr)
        {
            *error = "cannot write " + tmp + ": " + std::strerror(errno);
        }
        return false;
    }
    ::fchmod(fd, mode);
    std::size_t done = 0;
    while (done < text.size())
    {
        auto const n = ::write(fd, text.data() + done, text.size() - done);
        if (n <= 0)
        {
            ::close(fd);
            ::unlink(tmp.c_str());
            if (error != nullptr)
            {
                *error = "cannot write " + tmp + ": " + std::strerror(errno);
            }
            return false;
        }
        done += static_cast<std::size_t>(n);
    }
    // A full or broken volume can show up only here: then the old file stays.
    bool const synced = ::fsync(fd) == 0;
    int const syncError = errno;
    bool const closed = ::close(fd) == 0;
    if (!synced || !closed)
    {
        if (error != nullptr)
        {
            *error = "cannot write " + tmp + ": " + std::strerror(synced ? errno : syncError);
        }
        ::unlink(tmp.c_str());
        return false;
    }
    if (::rename(tmp.c_str(), path.c_str()) != 0)
    {
        ::unlink(tmp.c_str());
        if (error != nullptr)
        {
            *error = "cannot rename " + tmp + ": " + std::strerror(errno);
        }
        return false;
    }
    return true;
}

SettingsStore::SettingsStore(std::string dir, int channels) : dir_(std::move(dir)), channels_(channels)
{
}

bool SettingsStore::load(std::string* error)
{
    ::mkdir(dir_.c_str(), 0755);
    std::string text;
    if (!readFile(dir_ + "/bridge.json", &text) && ::access((dir_ + "/bridge.json").c_str(), F_OK) == 0)
    {
        *error = "cannot read " + dir_ + "/bridge.json";
        return false;
    }
    ConfigError err;
    auto settings = parseSettings(text, channels_, err);
    if (!err.empty())
    {
        *error = err.text();
        return false;
    }
    bool const newId = settings.bridgeId.empty();
    if (newId)
    {
        // A stable bridge id (F1): made once, kept in bridge.json.
        settings.bridgeId = randomUuid();
    }
    std::string token;
    readFile(dir_ + "/bridge-token", &token);
    {
        std::lock_guard const lock(mu_);
        settings_ = settings;
        token_ = trim(token);
    }
    // Only a new bridge id has to be written; a full volume does not stop a start with good state.
    return !newId || save(settings, error);
}

BridgeSettings SettingsStore::get() const
{
    std::lock_guard const lock(mu_);
    return settings_;
}

bool SettingsStore::update(std::function<void(BridgeSettings&)> const& change, std::string* error)
{
    // One update at a time up to the rename, so the last change is also the one in the file.
    std::lock_guard const saving(saveMu_);
    BridgeSettings copy;
    {
        std::lock_guard const lock(mu_);
        change(settings_);
        normalizeChannels(settings_, channels_);
        copy = settings_;
    }
    return save(copy, error);
}

bool SettingsStore::tryUpdate(std::function<std::string(BridgeSettings&)> const& change, std::string* error)
{
    std::lock_guard const saving(saveMu_);
    auto copy = get();
    *error = change(copy);
    normalizeChannels(copy, channels_);
    if (!error->empty() || !save(copy, error))
    {
        return false;
    }
    std::lock_guard const lock(mu_);
    settings_ = copy;
    return true;
}

bool SettingsStore::save(BridgeSettings const& settings, std::string* error) const
{
    return writeFileAtomic(dir_ + "/bridge.json", settingsJson(settings) + "\n", 0644, error);
}

std::string SettingsStore::token() const
{
    std::lock_guard const lock(mu_);
    return token_;
}

void SettingsStore::setToken(std::string const& token)
{
    {
        std::lock_guard const lock(mu_);
        if (token == token_)
        {
            return;
        }
        token_ = token;
    }
    if (token.empty())
    {
        ::unlink((dir_ + "/bridge-token").c_str());
        return;
    }
    writeFileAtomic(dir_ + "/bridge-token", token + "\n", 0600, nullptr);
}

std::string SettingsStore::storedApiKey() const
{
    std::string key;
    readFile(dir_ + "/talktome-api-key", &key);
    return trim(key);
}

bool SettingsStore::setStoredApiKey(std::string const& key)
{
    if (key.empty())
    {
        return ::unlink((dir_ + "/talktome-api-key").c_str()) == 0 || errno == ENOENT;
    }
    return writeFileAtomic(dir_ + "/talktome-api-key", key + "\n", 0600, nullptr);
}
} // namespace ttb
